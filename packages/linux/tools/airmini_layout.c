// SPDX-License-Identifier: GPL-2.0
/* Toggle Air Mini physical-Nintendo vs Xbox-position key mapping. */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BTN_A_CODE 0x130
#define BTN_B_CODE 0x131
#define BTN_X_CODE 0x133
#define BTN_Y_CODE 0x134

static int get_code(int fd, unsigned int idx, unsigned int *code)
{
	struct input_keymap_entry ke = {
		.flags = INPUT_KEYMAP_BY_INDEX,
		.index = idx,
	};

	if (ioctl(fd, EVIOCGKEYCODE_V2, &ke) < 0)
		return -1;
	*code = ke.keycode;
	return 0;
}

static int set_code(int fd, unsigned int idx, unsigned int code)
{
	struct input_keymap_entry ke = {
		.flags = INPUT_KEYMAP_BY_INDEX,
		.index = idx,
		.keycode = code,
		.len = 0,
	};

	return ioctl(fd, EVIOCSKEYCODE_V2, &ke);
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/input/event0";
	const char *mode;
	int fd, i;
	unsigned int idx[4] = { 12, 13, 14, 15 };
	unsigned int xbox[4] = { BTN_A_CODE, BTN_B_CODE, BTN_X_CODE, BTN_Y_CODE };
	unsigned int nintendo[4] = { BTN_B_CODE, BTN_A_CODE, BTN_Y_CODE, BTN_X_CODE };
	unsigned int *want;
	unsigned int c;

	if (argc >= 2)
		mode = argv[1];
	else
		mode = "xbox";
	if (argc >= 3)
		dev = argv[2];

	if (!strcmp(mode, "xbox"))
		want = xbox;
	else if (!strcmp(mode, "nintendo"))
		want = nintendo;
	else {
		fprintf(stderr, "usage: %s xbox|nintendo [event]\n", argv[0]);
		return 2;
	}

	fd = open(dev, O_RDWR);
	if (fd < 0) {
		perror(dev);
		return 1;
	}

	for (i = 0; i < 4; i++) {
		if (get_code(fd, idx[i], &c) < 0)
			printf("idx %u: GET failed: %s\n", idx[i], strerror(errno));
		else
			printf("idx %u: old=%#x -> new=%#x\n", idx[i], c, want[i]);
		if (set_code(fd, idx[i], want[i]) < 0)
			fprintf(stderr, "idx %u: SET failed: %s\n",
				idx[i], strerror(errno));
	}
	close(fd);
	return 0;
}
