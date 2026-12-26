// SPDX-License-Identifier: GPL-2.0
/* Print evdev events for a fixed number of seconds, then exit. */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct input_event ev;
	struct pollfd pfd;
	time_t end;
	int fd, count = 0;

	if (argc < 3) {
		fprintf(stderr, "usage: %s /dev/input/eventN seconds\n", argv[0]);
		return 1;
	}
	end = time(NULL) + atoi(argv[2]);
	fd = open(argv[1], O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	pfd.fd = fd;
	pfd.events = POLLIN;

	while (time(NULL) < end) {
		if (poll(&pfd, 1, 100) <= 0)
			continue;
		while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
			printf("type=%u code=%u value=%d\n",
			       ev.type, ev.code, ev.value);
			count++;
		}
	}
	close(fd);
	printf("count=%d\n", count);
	return 0;
}
