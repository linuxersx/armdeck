// SPDX-License-Identifier: GPL-2.0
/*
 * hci-reset-test - 通过原始 HCI socket 发送 HCI_Reset，等待 Command Complete。
 *
 * 用途：在 initramfs 里验证
 *   hci0 -> hci_vhci -> btstp-bridge -> /dev/stpbt -> MT6631
 * 这条链路是真的通（而不只是 /sys/class/bluetooth/hci0 存在）。
 *
 * 不依赖 BlueZ 库，直接用 AF_BLUETOOTH/HCI_CHANNEL_USER 原始套接字。
 * 退出码 0 表示收到 opcode 0x0c03 的 Command Complete 且 status=0。
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/types.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_HCI 1
#define HCI_CHANNEL_USER 1

struct sockaddr_hci_raw {
	sa_family_t hci_family;
	unsigned short hci_dev;
	unsigned short hci_channel;
};

int main(void)
{
	struct sockaddr_hci_raw addr;
	unsigned char cmd[4] = { 0x01, 0x03, 0x0c, 0x00 }; /* HCI_Reset */
	unsigned char ev[256];
	int fd, n;

	fd = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
	if (fd < 0) {
		fprintf(stderr, "RESET: socket: %s\n", strerror(errno));
		return 2;
	}

	memset(&addr, 0, sizeof(addr));
	addr.hci_family = AF_BLUETOOTH;
	addr.hci_dev = 0;          /* hci0 */
	addr.hci_channel = HCI_CHANNEL_USER;

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "RESET: bind hci0: %s\n", strerror(errno));
		close(fd);
		return 2;
	}

	if (write(fd, cmd, sizeof(cmd)) != (ssize_t)sizeof(cmd)) {
		fprintf(stderr, "RESET: write: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	for (;;) {
		fd_set rfds;
		struct timeval tv = { 5, 0 };

		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		n = select(fd + 1, &rfds, NULL, NULL, &tv);
		if (n <= 0) {
			fprintf(stderr, "RESET: timeout waiting for event\n");
			close(fd);
			return 1;
		}
		n = read(fd, ev, sizeof(ev));
		if (n < 7)
			continue;
		/* 04 0e <plen> <num_cmd> <opcode_lo> <opcode_hi> <status> */
		if (ev[0] == 0x04 && ev[1] == 0x0e &&
		    ev[4] == 0x03 && ev[5] == 0x0c) {
			printf("RESET: OK, status=0x%02x\n", ev[6]);
			close(fd);
			return ev[6] == 0 ? 0 : 1;
		}
	}
}
