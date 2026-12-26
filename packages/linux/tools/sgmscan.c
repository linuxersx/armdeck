// SPDX-License-Identifier: GPL-2.0
/* Scan all four SGM58031 single-ended channels on /dev/i2c-0 0x48. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define I2C_SLAVE 0x0703

static int xfer_reg16(int fd, uint8_t reg, uint8_t *data, int len,
		      int is_write)
{
	uint8_t buf[4];
	int ret;

	if (is_write) {
		buf[0] = reg;
		buf[1] = data[0];
		buf[2] = data[1];
		ret = write(fd, buf, 3);
		return ret == 3 ? 0 : -1;
	}
	if (write(fd, &reg, 1) != 1)
		return -1;
	ret = read(fd, buf, 2);
	if (ret != 2)
		return -1;
	data[0] = buf[0];
	data[1] = buf[1];
	return 0;
}

int main(int argc, char **argv)
{
	static const uint16_t cfg[4] = { 0xc3e2, 0xd3e2, 0xe3e2, 0xf3e2 };
	int cycles = argc > 1 ? atoi(argv[1]) : 50;
	int fd, i, c;

	fd = open("/dev/i2c-0", O_RDWR);
	if (fd < 0) { perror("i2c-0"); return 1; }
	if (ioctl(fd, I2C_SLAVE, 0x48) < 0) { perror("I2C_SLAVE"); return 2; }

	for (i = 0; i < cycles; i++) {
		printf("%03d", i);
		for (c = 0; c < 4; c++) {
			uint8_t d[2] = { cfg[c] >> 8, cfg[c] & 0xff };
			uint8_t v[2] = { 0 };
			int err = xfer_reg16(fd, 0x01, d, 2, 1);

			if (!err) {
				usleep(30000);
				err = xfer_reg16(fd, 0x00, v, 2, 0);
			}
			if (err)
				printf(" C%d=ERR", c);
			else
				printf(" C%d=%d", c, (int16_t)((v[0] << 8) | v[1]));
		}
		printf("\n");
		fflush(stdout);
		usleep(30000);
	}
	close(fd);
	return 0;
}
