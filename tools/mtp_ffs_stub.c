// SPDX-License-Identifier: GPL-2.0
/*
 * 最小的 FunctionFS MTP 描述符占位程序。
 *
 * 只用于验证 armdeck-usb-mtp 的「建实例 → 挂载 → link → 重绑 UDC」链路，
 * 不实现任何 MTP 协议。真正的 MTP 响应器由太极的 taiji-mtpd 提供。
 *
 * 用法（设备上，root）：
 *   mtp_ffs_stub /dev/usb-ffs/mtp
 *
 * 写完后 ep1..ep3 会出现，程序保持 ep0 打开并睡眠。
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FFS_MAGIC_V2 3
#define FFS_HAS_FS 1u
#define FFS_HAS_HS 2u
#define FFS_STRINGS_MAGIC 2u

struct descs_head_v2 {
	uint32_t magic;
	uint32_t length;
	uint32_t flags;
	uint32_t fs_count;
	uint32_t hs_count;
};

/* MTP (Still Image / PTP) 接口：1 个中断 IN + 2 个 bulk */
static const unsigned char fs_desc[] = {
	9, 0x04, 0x00, 0x00, 0x03, 0x06, 0x01, 0x01, 0x00,
	7, 0x05, 0x81, 0x03, 0x40, 0x00, 0x06,
	7, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00,
	7, 0x05, 0x83, 0x02, 0x40, 0x00, 0x00,
};

static const unsigned char hs_desc[] = {
	9, 0x04, 0x00, 0x00, 0x03, 0x06, 0x01, 0x01, 0x00,
	7, 0x05, 0x81, 0x03, 0x40, 0x00, 0x06,
	7, 0x05, 0x02, 0x02, 0x00, 0x02, 0x00,
	7, 0x05, 0x83, 0x02, 0x00, 0x02, 0x00,
};

int main(int argc, char **argv)
{
	const char *dir = "/dev/usb-ffs/mtp";
	int i;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--ffs") && i + 1 < argc)
			dir = argv[++i];
		else if (argv[i][0] != '-')
			dir = argv[i];
	}
	struct descs_head_v2 head;
	unsigned char buf[sizeof(head) + sizeof(fs_desc) + sizeof(hs_desc)];
	char path[256];
	size_t off = 0;
	int fd;

	head.magic = FFS_MAGIC_V2;
	head.length = sizeof(buf);
	head.flags = FFS_HAS_FS | FFS_HAS_HS;
	/* 描述符个数：1 个接口 + 3 个端点 */
	head.fs_count = 4;
	head.hs_count = 4;

	memcpy(buf + off, &head, sizeof(head));
	off += sizeof(head);
	memcpy(buf + off, fs_desc, sizeof(fs_desc));
	off += sizeof(fs_desc);
	memcpy(buf + off, hs_desc, sizeof(hs_desc));

	snprintf(path, sizeof(path), "%s/ep0", dir);
	fd = open(path, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", path, strerror(errno));
		return 1;
	}

	if (write(fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf)) {
		fprintf(stderr, "write descriptors: %s\n", strerror(errno));
		return 1;
	}

	/* 第二次写入 strings 头（没有字符串也要写），内核才会创建 ep 文件 */
	{
		uint32_t strings[4] = { FFS_STRINGS_MAGIC, 16, 0, 0 };

		if (write(fd, strings, sizeof(strings)) !=
		    (ssize_t)sizeof(strings)) {
			fprintf(stderr, "write strings: %s\n", strerror(errno));
			return 1;
		}
	}

	fprintf(stderr, "mtp_ffs_stub: descriptors written to %s\n", dir);
	for (;;)
		pause();
}
