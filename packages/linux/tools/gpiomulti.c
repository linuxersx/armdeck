// SPDX-License-Identifier: GPL-2.0
/* Monitor a range of GPIO lines through /dev/gpiochip0. */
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

#define MAX_LINES 64

struct line {
	int fd;
	int offset;
	int last;
};

int main(int argc, char **argv)
{
	struct line lines[MAX_LINES];
	struct gpiohandle_request req;
	struct gpiohandle_data data;
	struct timespec ts;
	int chip, first, last, n = 0, i, line;
	long interval_us = 5000;

	if (argc < 3) {
		fprintf(stderr, "usage: %s <first> <last> [interval_us]\n", argv[0]);
		return 1;
	}
	first = atoi(argv[1]);
	last = atoi(argv[2]);
	if (argc > 3)
		interval_us = atol(argv[3]);

	chip = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (chip < 0) {
		perror("open gpiochip0");
		return 1;
	}

	for (line = first; line <= last && n < MAX_LINES; line++) {
		memset(&req, 0, sizeof(req));
		req.lineoffsets[0] = line;
		req.flags = GPIOHANDLE_REQUEST_INPUT;
		req.lines = 1;
		snprintf(req.consumer_label, sizeof(req.consumer_label), "gpiomulti");
		if (ioctl(chip, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
			fprintf(stderr, "skip %d: %s\n", line, strerror(errno));
			continue;
		}
		lines[n].fd = req.fd;
		lines[n].offset = line;
		lines[n].last = -1;
		n++;
	}

	fprintf(stderr, "monitoring %d lines\n", n);
	for (i = 0; i < n; i++) {
		memset(&data, 0, sizeof(data));
		if (ioctl(lines[i].fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL,
			  &data) == 0) {
			lines[i].last = data.values[0];
			clock_gettime(CLOCK_MONOTONIC, &ts);
			printf("%ld.%03ld gpio%d=%d\n", (long)ts.tv_sec,
			       ts.tv_nsec / 1000000, lines[i].offset,
			       lines[i].last);
		}
	}
	fflush(stdout);

	for (;;) {
		for (i = 0; i < n; i++) {
			memset(&data, 0, sizeof(data));
			if (ioctl(lines[i].fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL,
				  &data) < 0)
				continue;
			if (data.values[0] != lines[i].last) {
				clock_gettime(CLOCK_MONOTONIC, &ts);
				printf("%ld.%03ld gpio%d=%d\n",
				       (long)ts.tv_sec, ts.tv_nsec / 1000000,
				       lines[i].offset, data.values[0]);
				fflush(stdout);
				lines[i].last = data.values[0];
			}
		}
		usleep(interval_us);
	}
}
