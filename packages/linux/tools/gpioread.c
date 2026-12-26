// SPDX-License-Identifier: GPL-2.0
/* Monitor a raw GPIO line through /dev/gpiochip0, print only changes. */
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct gpiohandle_request req;
	struct gpiohandle_data data;
	struct timespec ts;
	int fd, line, last = -1, i;
	long interval_us = 10000;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <line> [interval_us]\n", argv[0]);
		return 1;
	}
	line = atoi(argv[1]);
	if (argc > 2)
		interval_us = atol(argv[2]);

	fd = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror("open gpiochip0");
		return 1;
	}

	memset(&req, 0, sizeof(req));
	req.lineoffsets[0] = line;
	req.flags = GPIOHANDLE_REQUEST_INPUT;
	req.lines = 1;
	snprintf(req.consumer_label, sizeof(req.consumer_label), "gpioread");
	if (ioctl(fd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
		perror("GPIO_GET_LINEHANDLE");
		return 2;
	}

	memset(&data, 0, sizeof(data));
	for (i = 0;; i++) {
		if (ioctl(req.fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) < 0) {
			perror("GET_LINE_VALUES");
			return 3;
		}
		if (data.values[0] != last) {
			clock_gettime(CLOCK_MONOTONIC, &ts);
			printf("%ld.%03ld gpio%d=%d\n", (long)ts.tv_sec,
			       ts.tv_nsec / 1000000, line, data.values[0]);
			fflush(stdout);
			last = data.values[0];
		}
		usleep(interval_us);
	}
}
