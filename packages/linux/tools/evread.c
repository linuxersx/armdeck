// SPDX-License-Identifier: GPL-2.0
/* Print evdev events from one input device. */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct input_event ev;
	int fd;

	if (argc < 2) {
		fprintf(stderr, "usage: %s /dev/input/eventN\n", argv[0]);
		return 1;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	for (;;) {
		ssize_t n = read(fd, &ev, sizeof(ev));

		if (n != sizeof(ev)) {
			if (n < 0 && errno == EINTR)
				continue;
			break;
		}
		printf("%ld.%06ld type=%u code=%u value=%d\n",
		       (long)ev.time.tv_sec, (long)ev.time.tv_usec,
		       ev.type, ev.code, ev.value);
		fflush(stdout);
	}
	close(fd);
	return 0;
}
