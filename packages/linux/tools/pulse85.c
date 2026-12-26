// SPDX-License-Identifier: GPL-2.0
/* Count low pulses on GPIO85 with 1 ms sampling. */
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

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	struct gpiohandle_request req;
	struct gpiohandle_data data;
	long long end, start, low_start = 0, last_report;
	long long low_total = 0, low_max = 0;
	int fd, pulses = 0, last = 1, sec = 0;
	int seconds = argc > 1 ? atoi(argv[1]) : 10;

	fd = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (fd < 0) { perror("gpiochip0"); return 1; }
	memset(&req, 0, sizeof(req));
	req.lineoffsets[0] = 85;
	req.flags = GPIOHANDLE_REQUEST_INPUT;
	req.lines = 1;
	snprintf(req.consumer_label, sizeof(req.consumer_label), "pulse85");
	if (ioctl(fd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
		perror("request gpio85");
		return 2;
	}

	start = now_ms();
	end = start + seconds * 1000;
	last_report = start;
	printf("START %d s\n", seconds);
	while (now_ms() < end) {
		if (ioctl(req.fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) == 0) {
			int v = data.values[0];

			if (last && !v) {
				pulses++;
				low_start = now_ms();
			} else if (!last && v && low_start) {
				long long d = now_ms() - low_start;

				low_total += d;
				if (d > low_max)
					low_max = d;
				low_start = 0;
			}
			last = v;
		}
		if (now_ms() - last_report >= 1000) {
			last_report = now_ms();
			sec++;
			printf("SEC %d pulses=%d low_ms=%lld max_ms=%lld\n",
			       sec, pulses, low_total, low_max);
			fflush(stdout);
		}
		usleep(1000);
	}
	if (!last && low_start) {
		long long d = now_ms() - low_start;

		low_total += d;
		if (d > low_max)
			low_max = d;
	}
	printf("END pulses=%d low_ms=%lld max_ms=%lld\n",
	       pulses, low_total, low_max);
	return 0;
}
