// SPDX-License-Identifier: GPL-2.0
/*
 * btstp-bridge - 在 /dev/stpbt（MTK WMT/STP 上的蓝牙传输）与 /dev/vhci
 * （内核虚拟 HCI）之间转发 HCI 帧。
 *
 * 背景：MT6785 的蓝牙挂在 MT6631 的 BTIF 上，vendor 驱动 bt_drv_<plat>.ko
 * 只暴露 /dev/stpbt 字符设备（安卓的 libbt-vendor 直接用它）。主线的
 * conninfra 版 btif 驱动不在我们这棵内核树里，所以这里用内核自带的
 * hci_vhci 造一个标准 HCI 控制器，再由本程序把帧透传给 /dev/stpbt。
 *
 * 协议要点：
 *   - /dev/stpbt 写入的是原始 HCI 包（含 type 字节），驱动自己套 STP 封装；
 *   - /dev/vhci 每次 write 必须是一个完整 HCI 包，而 stp 读出来是字节流，
 *     所以芯片 -> 主机方向需要自己拆包。
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define BUF_SZ 8192

static unsigned char acc[2 * BUF_SZ];
static int drop_fd1b;
static size_t acc_len;

/* 返回一个完整 HCI 包的长度；数据不足返回 0 */
static size_t hci_pkt_len(const unsigned char *p, size_t n)
{
	if (n < 1)
		return 0;

	switch (p[0]) {
	case 0x01: /* HCI Command: type + opcode(2) + plen(1) */
		return n < 4 ? 0 : 4u + p[3];
	case 0x02: /* ACL: type + handle(2) + dlen(2) */
		return n < 5 ? 0 : 5u + (p[3] | (p[4] << 8));
	case 0x04: /* Event: type + code(1) + plen(1) */
		return n < 3 ? 0 : 3u + p[2];
	case 0x05: /* ISO: type + handle(2) + dlen(2) */
		return n < 5 ? 0 : 5u + (p[3] | (p[4] << 8));
	default:
		return 1; /* 无法识别，丢掉单字节 */
	}
}

int main(int argc, char **argv)
{
	const char *vhci_path = "/dev/vhci";
	const char *stp_path = "/dev/stpbt";
	const char *bdarg = NULL;
	unsigned char bd[6];
	int vhci, stp, i;
	struct pollfd fds[2];
	int argi = 1;

	/* 只解析 --bdaddr；其余位置参数保持 vhci/stp 的旧用法。 */
	if (argi + 1 < argc && !strcmp(argv[argi], "--bdaddr")) {
		bdarg = argv[argi + 1];
		argi += 2;
	}
	if (argi < argc)
		vhci_path = argv[argi++];
	if (argi < argc)
		stp_path = argv[argi++];

	/*
	 * 顺序很重要：先打开 /dev/stpbt 让 WMT 给 BT 上电，等 BT 任务真正
	 * 就绪（用 0xfd1b 探测）之后，再打开 /dev/vhci 创建 hci0。
	 *
	 * 如果先打开 vhci，内核会在 hci0 注册时立刻自动发 HCI_Reset；此时
	 * MTK 的 BT 任务还没起来，命令 3 秒超时（-110），固件随后会断言在
	 * hcit_mtk_uart.c，整个 connsys 进入 coredump。
	 */
	stp = open(stp_path, O_RDWR | O_NONBLOCK);
	if (stp < 0) {
		perror(stp_path);
		return 1;
	}

	/*
	 * 关掉 WMT 的省电模式（PSM）。默认开启时 connsys 会进入 BTIF
	 * deep idle。内核里 COMBO_IOCTL_BT_SET_PSM 直接把 arg 当值用，
	 * 0 = 关闭（当前内核是 stub，失败也不影响后续流程）。
	 */
	{
		unsigned long psm_cmd = 0x4001B001UL; /* _IOW(0xb0, 1, bool) */

		if (ioctl(stp, psm_cmd, 0) == 0)
			fprintf(stderr, "btstp-bridge: PSM disabled\n");
	}

	/*
	 * 用真正的 HCI_Reset 作为就绪探测：内核在 hci0 注册时会自动发
	 * 一条 Reset，如果我们先自己发一条并收到 Command Complete
	 * (04 0e 04 01 03 0c 00)，就说明固件已经能处理 HCI 命令。
	 * 这比 0xfd1b 可靠——厂商命令的回包时序不稳定，还会重复。
	 */
	{
		static const unsigned char reset_cmd[4] = { 0x01, 0x03, 0x0c, 0x00 };
		struct pollfd pfd = { stp, POLLIN, 0 };
		unsigned char ev[128];
		int ready = 0, attempt;

		/* 只发一条 Reset 探测，避免多条命令在固件队列里堆积，
		 * 导致内核随后发送的 HCI 命令收到 EBUSY/超时。 */
		{
			struct pollfd dpfd = { stp, POLLIN, 0 };
			ssize_t n = 0;

			if (write(stp, reset_cmd, sizeof(reset_cmd)) != sizeof(reset_cmd))
				perror("write stp (reset probe)");
			else if (poll(&pfd, 1, 30000) > 0)
				n = read(stp, ev, sizeof(ev));
			if (n >= 6 && ev[0] == 0x04 && ev[1] == 0x0e &&
			    ev[3] == 0x01 && ev[4] == 0x03 && ev[5] == 0x0c) {
				ready = 1;
				fprintf(stderr, "btstp-bridge: HCI ready (reset ok)\n");
			}
			while (poll(&dpfd, 1, 100) > 0) {
				if (read(stp, ev, sizeof(ev)) <= 0)
					break;
			}
		}
		if (!ready)
			fprintf(stderr, "btstp-bridge: HCI not ready after probes, continuing\n");
	}

	/*
	 * 设置本机 BD 地址。MTK 固件的默认地址是 00:00:46:76:63:01，
	 * NVRAM 里的真实地址是 08:38:69:0E:E2:C9。厂商命令 0xFC1A
	 * （GORMcmd_HCC_Set_Local_BD_Addr）参数为地址小端。
	 */
	{
		unsigned char set_bd[10] = { 0x01, 0x1a, 0xfc, 0x06, 0, 0, 0, 0, 0, 0 };
		struct pollfd pfd = { stp, POLLIN, 0 };
		unsigned char ev[128];
		ssize_t n = 0;
		int k;

		/* 默认值（Konkr NVRAM）；正常路径会由 init 从
		 * nvdata/APCFG/APRDEB/BT_Addr 读出并通过 --bdaddr 传入。 */
		static const unsigned char def_bd[6] = { 0x08, 0x38, 0x69, 0x0e, 0xe2, 0xc9 };
		const unsigned char *src = def_bd;

		if (bdarg && strlen(bdarg) >= 12) {
			unsigned int v[6];
			int got;

			if (sscanf(bdarg, "%2x:%2x:%2x:%2x:%2x:%2x",
				   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
				got = 1;
			else if (sscanf(bdarg, "%2x%2x%2x%2x%2x%2x",
					&v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
				got = 1;
			else
				got = 0;

			if (got) {
				for (k = 0; k < 6; k++)
					bd[k] = (unsigned char)v[k];
				src = bd;
			} else {
				fprintf(stderr, "btstp-bridge: bad --bdaddr '%s', using default\n",
					bdarg);
			}
		}

		for (k = 0; k < 6; k++)
			set_bd[4 + k] = src[5 - k];

		if (write(stp, set_bd, sizeof(set_bd)) != sizeof(set_bd))
			perror("write stp (set bd addr)");
		else if (poll(&pfd, 1, 2000) > 0)
			n = read(stp, ev, sizeof(ev));
		if (n >= 6 && ev[0] == 0x04 && ev[1] == 0x0e &&
		    ev[3] == 0x01 && ev[4] == 0x1a && ev[5] == 0xfc)
			fprintf(stderr, "btstp-bridge: BD address set (status %02x)\n", ev[6]);
		else
			fprintf(stderr, "btstp-bridge: set BD address no valid reply\n");
	}

	/*
	 * 等链路完全静默：探测回包必须全部收完，否则内核的 HCI_Reset
	 * 会和残留回包/固件处理排在一起，3 秒超时后又触发固件断言。
	 */
	{
		unsigned char tmp[64];
		struct pollfd dpfd = { stp, POLLIN, 0 };

		while (poll(&dpfd, 1, 2000) > 0) {
			if (read(stp, tmp, sizeof(tmp)) <= 0)
				break;
		}
	}

	/* 再给固件一点时间切到 HCI 命令处理，然后创建 hci0。 */
	usleep(300000);

	/* BT 任务已就绪，现在创建 hci0；内核的自动 HCI_Reset 才能成功。 */
	vhci = open(vhci_path, O_RDWR | O_NONBLOCK);
	if (vhci < 0) {
		perror(vhci_path);
		return 1;
	}

	fprintf(stderr, "btstp-bridge: %s <-> %s\n", stp_path, vhci_path);
	setvbuf(stderr, NULL, _IOLBF, 0);

	fds[0].fd = vhci;
	fds[0].events = POLLIN;
	fds[1].fd = stp;
	fds[1].events = POLLIN;

	for (;;) {
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			perror("poll");
			return 1;
		}

		/* 协议栈 -> 芯片 */
		if (fds[0].revents & POLLIN) {
			unsigned char buf[BUF_SZ];
			ssize_t n = read(vhci, buf, sizeof(buf));

			if (n > 0) {
				ssize_t off = 0;

				/*
				 * hci_vhci 在设备创建成功后会先发一个厂商通知
				 * [0xff][opcode][id_lo][id_hi]，它不是 HCI 命令，
				 * 绝不能转给 BT 芯片：MTK 固件收到非法包类型
				 * 0xff 会直接断言在 hcit_mtk_uart.c。
				 */
				if (buf[0] == 0xff) {
					fprintf(stderr,
						"btstp-bridge: vhci setup packet (ignored)\n");
					goto skip_cmd;
				}

				fprintf(stderr, "btstp-bridge: cmd %zd:", n);
				for (off = 0; off < n && off < 8; off++)
					fprintf(stderr, " %02x", buf[off]);
				fprintf(stderr, "\n");
				off = 0;
				while (off < n) {
					ssize_t w = write(stp, buf + off, n - off);

					if (w < 0) {
						if (errno == EAGAIN) {
							usleep(2000);
							continue;
						}
						perror("write stp");
						break;
					}
					off += w;
				}
			}
skip_cmd:
			;
		}

		/* 芯片 -> 协议栈 */
		if (fds[1].revents & POLLIN) {
			ssize_t n;

			if (acc_len >= sizeof(acc))
				acc_len = 0;
			n = read(stp, acc + acc_len, sizeof(acc) - acc_len);
			if (n > 0) {
				size_t off = 0;

				acc_len += n;
				for (;;) {
					size_t len = hci_pkt_len(acc + off, acc_len - off);

					if (!len || off + len > acc_len)
						break;
					fprintf(stderr, "btstp-bridge: evt %zu:", len);
					for (size_t q = 0; q < len && q < 8; q++)
						fprintf(stderr, " %02x", acc[off + q]);
					fprintf(stderr, "\n");
					if (drop_fd1b && len == 7 &&
					    acc[off] == 0x04 && acc[off + 1] == 0x0f &&
					    acc[off + 3] == 0x01 && acc[off + 4] == 0x1b &&
					    acc[off + 5] == 0xfd) {
						drop_fd1b = 0;
						off += len;
						continue;
					}
					if (write(vhci, acc + off, len) < 0 &&
					    errno != EAGAIN)
						perror("write vhci");
					off += len;
				}
				if (off) {
					memmove(acc, acc + off, acc_len - off);
					acc_len -= off;
				}
			}
		}

		for (i = 0; i < 2; i++) {
			if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				fprintf(stderr, "btstp-bridge: fd %d hung up\n", i);
				return 1;
			}
		}
	}
}
