// SPDX-License-Identifier: GPL-2.0
/*
 * Generic fbcon gamepad tester.
 *
 * Scans /dev/input/event*, keeps gamepad-like devices (buttons or axes),
 * merges their events and draws a live TUI on /dev/tty0.  No fixed event
 * numbers, so the same binary works on Air Mini and Konkr.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS 16
#define MAX_KEYS 32
#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define BITS_TO_LONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)

struct dev {
	int fd;
	char path[32];
	char name[96];
};

struct key {
	int code;
	const char *label;
	int down;
	int supported;
};

static struct dev devs[MAX_DEVS];
static int ndev;

static struct key keys[MAX_KEYS] = {
	{ BTN_SOUTH,   "A", 0, 0 },
	{ BTN_EAST,    "B", 0, 0 },
	{ BTN_NORTH,   "X", 0, 0 },
	{ BTN_WEST,    "Y", 0, 0 },
	{ BTN_TL,      "LB", 0, 0 },
	{ BTN_TR,      "RB", 0, 0 },
	{ BTN_TL2,     "L2", 0, 0 },
	{ BTN_TR2,     "R2", 0, 0 },
	{ BTN_SELECT,  "SELECT", 0, 0 },
	{ BTN_START,   "START", 0, 0 },
	{ BTN_MODE,    "MODE", 0, 0 },
	{ BTN_THUMBL,  "L3", 0, 0 },
	{ BTN_THUMBR,  "R3", 0, 0 },
	{ BTN_DPAD_UP, "DUP", 0, 0 },
	{ BTN_DPAD_DOWN, "DDOWN", 0, 0 },
	{ BTN_DPAD_LEFT, "DLEFT", 0, 0 },
	{ BTN_DPAD_RIGHT, "DRIGHT", 0, 0 },
	{ 0x2f0,       "F0", 0, 0 },
	{ 0x2f1,       "F1", 0, 0 },
	{ 0x2f2,       "F2", 0, 0 },
};
#define NKEYS (int)(sizeof(keys) / sizeof(keys[0]))

static volatile sig_atomic_t stop;
static int outfd = -1;
static FILE *logfp;
static int abs_supported[ABS_CNT];
static int abs_min[ABS_CNT];
static int abs_max[ABS_CNT];
static int abs_val[ABS_CNT];

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void out(const char *fmt, ...)
{
	char buf[4096];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0)
		(void)write(outfd, buf, (size_t)n);
}

static int bit_set(const unsigned long *bits, int nr)
{
	return !!(bits[nr / BITS_PER_LONG] &
		  (1UL << (nr % BITS_PER_LONG)));
}

static int code_supported(const int *codes, int n, int code)
{
	int i;

	for (i = 0; i < n; i++)
		if (codes[i] == code)
			return 1;
	return 0;
}

static int looks_like_gamepad(int fd)
{
	unsigned long keybits[BITS_TO_LONGS(KEY_CNT)] = { 0 };
	unsigned long absbits[BITS_TO_LONGS(ABS_CNT)] = { 0 };
	unsigned long props[BITS_TO_LONGS(INPUT_PROP_CNT)] = { 0 };
	static const int axis_codes[] = {
		ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ,
		ABS_GAS, ABS_BRAKE, ABS_HAT0X, ABS_HAT0Y,
		ABS_HAT1X, ABS_HAT1Y,
	};
	int i;

	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0)
		return 0;
	if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0)
		return 0;
	if (ioctl(fd, EVIOCGPROP(sizeof(props)), props) < 0)
		memset(props, 0, sizeof(props));

	if (bit_set(props, INPUT_PROP_DIRECT))
		return 0;
	if (bit_set(keybits, BTN_TOUCH))
		return 0;

	for (i = 0; i < NKEYS; i++)
		if (bit_set(keybits, keys[i].code))
			return 1;
	for (i = 0; i < (int)(sizeof(axis_codes) / sizeof(axis_codes[0])); i++)
		if (bit_set(absbits, axis_codes[i]))
			return 1;
	return 0;
}

static void scan_devices(void)
{
	DIR *dir;
	struct dirent *ent;

	ndev = 0;
	memset(abs_supported, 0, sizeof(abs_supported));
	memset(abs_min, 0, sizeof(abs_min));
	memset(abs_max, 0, sizeof(abs_max));
	memset(abs_val, 0, sizeof(abs_val));
	for (int i = 0; i < NKEYS; i++) {
		keys[i].supported = 0;
		keys[i].down = 0;
	}

	dir = opendir("/dev/input");
	if (!dir)
		return;

	while ((ent = readdir(dir)) != NULL && ndev < MAX_DEVS) {
		char path[64];
		char name[96] = "?";
		unsigned long keybits[BITS_TO_LONGS(KEY_CNT)] = { 0 };
		unsigned long absbits[BITS_TO_LONGS(ABS_CNT)] = { 0 };
		struct input_absinfo ai;
		int fd, i;

		if (strncmp(ent->d_name, "event", 5) != 0)
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (!looks_like_gamepad(fd)) {
			close(fd);
			continue;
		}
		ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
		name[sizeof(name) - 1] = 0;

		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);
		ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);

		for (i = 0; i < NKEYS; i++)
			if (bit_set(keybits, keys[i].code))
				keys[i].supported = 1;

		for (i = 0; i < ABS_CNT; i++) {
			if (!bit_set(absbits, i))
				continue;
			if (!code_supported((const int[]){
					ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ,
					ABS_GAS, ABS_BRAKE, ABS_HAT0X, ABS_HAT0Y,
					ABS_HAT1X, ABS_HAT1Y }, 12, i))
				continue;
			abs_supported[i] = 1;
			memset(&ai, 0, sizeof(ai));
			if (ioctl(fd, EVIOCGABS(i), &ai) == 0) {
				abs_min[i] = ai.minimum;
				abs_max[i] = ai.maximum;
			}
		}

		devs[ndev].fd = fd;
		snprintf(devs[ndev].path, sizeof(devs[ndev].path), "%s",
			 ent->d_name);
		snprintf(devs[ndev].name, sizeof(devs[ndev].name), "%s", name);
		ndev++;
	}
	closedir(dir);
}

static void draw_bar(const char *label, int code, int width)
{
	int v = abs_val[code];
	int lo = abs_min[code];
	int hi = abs_max[code];
	int pos, i;

	if (hi <= lo) {
		lo = 0;
		hi = 4095;
	}
	if (v < lo)
		v = lo;
	if (v > hi)
		v = hi;
	pos = (v - lo) * width / (hi - lo);
	out(" %-5s [", label);
	for (i = 0; i < width; i++) {
		if (i == width / 2)
			out("|");
		else if (i < pos)
			out("#");
		else
			out(".");
	}
	out("] %6d\n", v);
}

static void draw(void)
{
	int i, n = 0;
	int gas = abs_val[ABS_GAS];
	int brake = abs_val[ABS_BRAKE];
	int gbar = gas * 24 / 255;
	int bbar = brake * 24 / 255;

	out("\033[2J\033[H");
	out("\033[1;36mARMDECK GAMEPAD TEST (auto-detect)\033[0m\n");
	out("Devices:\n");
	for (i = 0; i < ndev && i < 4; i++)
		out("  %s  %s\n", devs[i].path, devs[i].name);
	if (!ndev)
		out("  none (no gamepad-like event device)\n");

	out("\nButtons:\n");
	for (i = 0; i < NKEYS; i++) {
		if (!keys[i].supported)
			continue;
		if (keys[i].down)
			out("\033[7m[%-6s]\033[0m ", keys[i].label);
		else
			out("[%-6s] ", keys[i].label);
		if (++n % 4 == 0)
			out("\n");
	}
	if (n % 4)
		out("\n");

	out("\nAxes:\n");
	if (abs_supported[ABS_X]) draw_bar("LX", ABS_X, 36);
	if (abs_supported[ABS_Y]) draw_bar("LY", ABS_Y, 36);
	if (abs_supported[ABS_RX]) draw_bar("RX", ABS_RX, 36);
	if (abs_supported[ABS_RY]) draw_bar("RY", ABS_RY, 36);
	if (abs_supported[ABS_Z]) draw_bar("Z", ABS_Z, 36);
	if (abs_supported[ABS_RZ]) draw_bar("RZ", ABS_RZ, 36);
	if (abs_supported[ABS_GAS]) {
		out(" GAS   [");
		for (i = 0; i < 24; i++) out(i < gbar ? "#" : ".");
		out("] %6d\n", gas);
	}
	if (abs_supported[ABS_BRAKE]) {
		out(" BRAKE [");
		for (i = 0; i < 24; i++) out(i < bbar ? "#" : ".");
		out("] %6d\n", brake);
	}
	if (abs_supported[ABS_HAT0X] || abs_supported[ABS_HAT0Y]) {
		int hx = abs_val[ABS_HAT0X];
		int hy = abs_val[ABS_HAT0Y];

		out(" D-pad: %s %s %s %s   (HAT0X=%d HAT0Y=%d)\n",
		    hy < 0 ? "\033[7m[UP]\033[0m" : "[UP]",
		    hy > 0 ? "\033[7m[DOWN]\033[0m" : "[DOWN]",
		    hx < 0 ? "\033[7m[LEFT]\033[0m" : "[LEFT]",
		    hx > 0 ? "\033[7m[RIGHT]\033[0m" : "[RIGHT]",
		    hx, hy);
	}

	out("\n Press buttons / move sticks. Stop: pkill gptest_tui\n");
	out("\033[?25l");
}

static void update(int type, int code, int value)
{
	int i;

	if (logfp && (type == EV_KEY || type == EV_ABS)) {
		struct timespec ts;

		clock_gettime(CLOCK_MONOTONIC, &ts);
		fprintf(logfp, "%lld.%03ld %s %d %d\n",
			(long long)ts.tv_sec, ts.tv_nsec / 1000000,
			type == EV_KEY ? "KEY" : "ABS", code, value);
		fflush(logfp);
	}

	if (type == EV_KEY) {
		for (i = 0; i < NKEYS; i++)
			if (keys[i].code == code)
				keys[i].down = !!value;
	} else if (type == EV_ABS && code >= 0 && code < ABS_CNT) {
		abs_val[code] = value;
	}
}

int main(void)
{
	struct pollfd pfd[MAX_DEVS];
	long long last = 0;
	int dirty = 1;

	outfd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (outfd < 0) {
		outfd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
		if (outfd < 0)
			return 1;
	}

	logfp = fopen("/tmp/gptest_events.log", "w");
	scan_devices();
	if (!ndev) {
		out("\033[2J\033[HNo gamepad-like input devices found.\n");
		return 1;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);

	for (int i = 0; i < ndev; i++) {
		pfd[i].fd = devs[i].fd;
		pfd[i].events = POLLIN;
	}
	out("\033[?25l");

	while (!stop) {
		int pr = poll(pfd, ndev, 100);
		struct input_event ev;

		if (pr > 0) {
			for (int i = 0; i < ndev; i++) {
				while (read(devs[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
					update(ev.type, ev.code, ev.value);
					dirty = 1;
				}
			}
		}
		if (dirty && now_ms() - last >= 20) {
			draw();
			last = now_ms();
			dirty = 0;
		}
	}
	out("\033[2J\033[H\033[?25h");
	for (int i = 0; i < ndev; i++)
		close(devs[i].fd);
	close(outfd);
	if (logfp)
		fclose(logfp);
	return 0;
}
