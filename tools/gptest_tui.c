// SPDX-License-Identifier: GPL-2.0
/*
 * 通用 fbcon 手柄测试工具。
 *
 * 扫描 /dev/input/event*，保留“像手柄”的设备（有手柄按键或摇杆轴），
 * 合并它们的事件并在 /dev/tty0 上绘制实时 TUI。
 * 不写死 event 编号，所以同一个二进制在 Konkr / Air Mini 等机器上都能用。
 *
 * 按键标识按当前设备（Xbox / Switch / PlayStation）显示对应手柄的丝印名称，
 * 便于核对 InputPlumber 转发后的 evdev 输出。
 */
#define _GNU_SOURCE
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

/* 一个被打开的输入设备 */
struct dev {
	int fd;
	char path[32];
	char name[96];
};

/* 需要显示的按键 */
struct key {
	int code;
	const char *label;
	int down;
	int supported;
};

static struct dev devs[MAX_DEVS];
static int ndev;

/* 显示表：兼容标准手柄按键与 Konkr 的额外键（F0/F1/F2） */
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
	{ BTN_MODE,    "AYA", 0, 0 },
	{ BTN_THUMBL,  "L3", 0, 0 },
	{ BTN_THUMBR,  "R3", 0, 0 },
	{ BTN_DPAD_UP, "DUP", 0, 0 },
	{ BTN_DPAD_DOWN, "DDOWN", 0, 0 },
	{ BTN_DPAD_LEFT, "DLEFT", 0, 0 },
	{ BTN_DPAD_RIGHT, "DRIGHT", 0, 0 },
	{ BTN_BACK,    "BACK", 0, 0 },
	{ BTN_Z,       "M1/Z", 0, 0 },
	{ BTN_C,       "M2/C", 0, 0 },
	{ 0x2ef,       "LC", 0, 0 },
	{ 0x2f0,       "RC", 0, 0 },
	{ 0x2f1,       "EQ", 0, 0 },
	{ 0x2f2,       "F2", 0, 0 },
	{ KEY_RECORD,  "CAPTURE", 0, 0 },
};
#define NKEYS (int)(sizeof(keys) / sizeof(keys[0]))

/* 当前手柄布局：决定按键/轴显示为哪一家手柄的丝印名称 */
enum pad_layout {
	PAD_LAYOUT_XBOX = 0,
	PAD_LAYOUT_SWITCH,
	PAD_LAYOUT_PS,
	PAD_LAYOUT_GENERIC,
};

static enum pad_layout pad_layout = PAD_LAYOUT_GENERIC;

static enum pad_layout layout_from_name(const char *name)
{
	if (!name)
		return PAD_LAYOUT_GENERIC;
	if (strcasestr(name, "switch") || strcasestr(name, "nintendo"))
		return PAD_LAYOUT_SWITCH;
	if (strcasestr(name, "dualsense") || strcasestr(name, "dualshock") ||
	    strcasestr(name, "playstation") || strcasestr(name, "sony") ||
	    strcasestr(name, "ps5"))
		return PAD_LAYOUT_PS;
	if (strcasestr(name, "xbox") || strcasestr(name, "x-box") ||
	    strcasestr(name, "xb360"))
		return PAD_LAYOUT_XBOX;
	return PAD_LAYOUT_GENERIC;
}

static const char *key_label(const struct key *k)
{
	int code = k->code;

	switch (pad_layout) {
	case PAD_LAYOUT_SWITCH:
		switch (code) {
		case BTN_SOUTH: return "B";
		case BTN_EAST:  return "A";
		case BTN_NORTH: return "X";
		case BTN_WEST:  return "Y";
		case BTN_TL:    return "L";
		case BTN_TR:    return "R";
		case BTN_TL2:   return "ZL";
		case BTN_TR2:   return "ZR";
		case BTN_SELECT: return "MINUS";
		case BTN_START:  return "PLUS";
		case BTN_MODE:   return "HOME";
		case KEY_RECORD: return "CAPTURE";
		default: break;
		}
		break;
	case PAD_LAYOUT_PS:
		switch (code) {
		case BTN_SOUTH: return "CROSS";
		case BTN_EAST:  return "CIRCLE";
		case BTN_NORTH: return "TRIANGLE";
		case BTN_WEST:  return "SQUARE";
		case BTN_TL:    return "L1";
		case BTN_TR:    return "R1";
		case BTN_TL2:   return "L2";
		case BTN_TR2:   return "R2";
		case BTN_SELECT: return "CREATE";
		case BTN_START:  return "OPTIONS";
		case BTN_MODE:   return "PS";
		default: break;
		}
		break;
	case PAD_LAYOUT_XBOX:
		switch (code) {
		case BTN_SOUTH: return "A";
		case BTN_EAST:  return "B";
		case BTN_NORTH: return "X";
		case BTN_WEST:  return "Y";
		case BTN_TL:    return "LB";
		case BTN_TR:    return "RB";
		case BTN_TL2:   return "LT";
		case BTN_TR2:   return "RT";
		case BTN_SELECT: return "BACK";
		case BTN_START:  return "START";
		case BTN_MODE:   return "XBOX";
		case KEY_RECORD: return "CAPTURE";
		default: break;
		}
		break;
	default:
		break;
	}
	return k->label;
}

/* 轴/扳机的标识也跟随手柄布局（Xbox: LT/RT，PS: L2/R2，Switch: ZL/ZR） */
static const char *axis_label(int code)
{
	switch (code) {
	case ABS_X:  return "LX";
	case ABS_Y:  return "LY";
	case ABS_RX: return "RX";
	case ABS_RY: return "RY";
	case ABS_Z:
		if (pad_layout == PAD_LAYOUT_XBOX) return "LT";
		if (pad_layout == PAD_LAYOUT_PS) return "L2";
		if (pad_layout == PAD_LAYOUT_SWITCH) return "ZL";
		return "Z";
	case ABS_RZ:
		if (pad_layout == PAD_LAYOUT_XBOX) return "RT";
		if (pad_layout == PAD_LAYOUT_PS) return "R2";
		if (pad_layout == PAD_LAYOUT_SWITCH) return "ZR";
		return "RZ";
	case ABS_GAS:
		if (pad_layout == PAD_LAYOUT_XBOX) return "LT";
		if (pad_layout == PAD_LAYOUT_PS) return "L2";
		if (pad_layout == PAD_LAYOUT_SWITCH) return "ZL";
		return "GAS";
	case ABS_BRAKE:
		if (pad_layout == PAD_LAYOUT_XBOX) return "RT";
		if (pad_layout == PAD_LAYOUT_PS) return "R2";
		if (pad_layout == PAD_LAYOUT_SWITCH) return "ZR";
		return "BRAKE";
	default:
		return "?";
	}
}

static volatile sig_atomic_t stop;
static int outfd = -1;
static int vibfd = -1;	/* /dev/vibpulse: 每次按键触发一次短震 */

static void vib_pulse(void)
{
	if (vibfd >= 0)
		(void)write(vibfd, "1", 1);
}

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

/* 输出到控制台（/dev/tty0） */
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

/* 判断位图中某一位是否置位（按 unsigned long 的位宽索引） */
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

/* 判断一个 event 设备是否“像手柄”：排除触摸屏，保留有手柄按键或摇杆轴的设备 */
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

	/* 触摸屏是 INPUT_PROP_DIRECT，且带 BTN_TOUCH，直接排除 */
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

/*
 * gamepad-xboxd 会把物理手柄合并成一个虚拟手柄。若存在虚拟手柄，
 * 只显示它：多个设备混在一起时，每个设备的轴取值范围不同
 * （物理轴 0..4095、虚拟轴 -32768..32767），共用一份 abs_min/abs_max
 * 会把某一类值夹死，造成“推了没反应”的假象。
 */
static const char *const virtual_pad_names[] = {
	"Nintendo Switch Pro Controller",
	"Xbox Wireless Controller",
	"Microsoft X-Box 360 pad",
};

static int is_virtual_pad_name(const char *name)
{
	if (strcasestr(name, "IMU") || strcasestr(name, "Motion"))
		return 0;
	for (size_t i = 0; i < sizeof(virtual_pad_names) /
				     sizeof(virtual_pad_names[0]); i++) {
		if (strcmp(name, virtual_pad_names[i]) == 0)
			return 1;
	}
	return strcasestr(name, "DualSense") ||
	       strcasestr(name, "DualShock") ||
	       strcasestr(name, "PlayStation") ||
	       strcasestr(name, "Xbox") ||
	       strcasestr(name, "X-Box");
}

static int find_virtual_pad(char *name, size_t len)
{
	DIR *dir;
	struct dirent *ent;
	int found = 0;

	dir = opendir("/dev/input");
	if (!dir)
		return 0;

	while ((ent = readdir(dir)) != NULL) {
		char path[64];
		int fd;

		if (strncmp(ent->d_name, "event", 5) != 0)
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (ioctl(fd, EVIOCGNAME(len - 1), name) >= 0) {
			if (is_virtual_pad_name(name))
				found = 1;
		}
		close(fd);
		if (found)
			break;
	}
	closedir(dir);
	return found;
}

/* 扫描所有 event 设备，打开手柄类设备 */
static void scan_devices(void)
{
	DIR *dir;
	struct dirent *ent;
	char only_name[96] = "";
	int only = find_virtual_pad(only_name, sizeof(only_name));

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

		if (only && strcmp(name, only_name) != 0) {
			close(fd);
			continue;
		}

		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);
		ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);

		/* 记录设备支持哪些按键 */
		for (i = 0; i < NKEYS; i++)
			if (bit_set(keybits, keys[i].code))
				keys[i].supported = 1;

		/* 记录支持的轴及其取值范围 */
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

	if (only)
		pad_layout = layout_from_name(only_name);
	else if (ndev)
		pad_layout = layout_from_name(devs[0].name);
}

/* 画一根轴进度条：双极轴（如 -32768..32767）从中间向两边填，
 * 单极轴（如扳机 0..255）从左端填。 */
static void draw_bar(const char *label, int code, int width)
{
	int v = abs_val[code];
	int lo = abs_min[code];
	int hi = abs_max[code];
	int span, mid, pos, i;
	int bipolar;

	if (hi <= lo) {
		lo = 0;
		hi = 4095;
	}
	if (v < lo)
		v = lo;
	if (v > hi)
		v = hi;

	span = hi - lo;
	mid = (width - 1) / 2;
	pos = (int)((long long)(v - lo) * (width - 1) / span);
	if (pos < 0)
		pos = 0;
	if (pos >= width)
		pos = width - 1;
	bipolar = (lo < 0 && hi > 0);

	out(" %-5s [", label);
	for (i = 0; i < width; i++) {
		int filled;

		if (bipolar)
			filled = (pos >= mid) ? (i > mid && i <= pos) :
						(i >= pos && i < mid);
		else
			filled = (i < pos);

		if (i == mid)
			out("|");
		else if (filled)
			out("#");
		else
			out(".");
	}
	out("] %6d\n", v);
}

/* 整屏重绘 */
static void draw(void)
{
	int i, n = 0;

	out("\033[2J\033[H");
	out("\033[1;36mARMDECK GAMEPAD TEST (auto-detect)\033[0m\n");
	out("Devices:\n");
	for (i = 0; i < ndev && i < 4; i++)
		out("  %s  %s\n", devs[i].path, devs[i].name);
	if (!ndev)
		out("  none (no gamepad-like event device)\n");

	out("\nButtons:\n");
	for (i = 0; i < NKEYS; i++) {
		const char *label;
		if (!keys[i].supported)
			continue;
		label = key_label(&keys[i]);
		if (keys[i].down)
			out("\033[7m[%-8s]\033[0m ", label);
		else
			out("[%-8s] ", label);
		if (++n % 4 == 0)
			out("\n");
	}
	if (n % 4)
		out("\n");

	out("\nAxes:\n");
	if (abs_supported[ABS_X]) draw_bar(axis_label(ABS_X), ABS_X, 36);
	if (abs_supported[ABS_Y]) draw_bar(axis_label(ABS_Y), ABS_Y, 36);
	if (abs_supported[ABS_RX]) draw_bar(axis_label(ABS_RX), ABS_RX, 36);
	if (abs_supported[ABS_RY]) draw_bar(axis_label(ABS_RY), ABS_RY, 36);
	if (abs_supported[ABS_Z]) draw_bar(axis_label(ABS_Z), ABS_Z, 36);
	if (abs_supported[ABS_RZ]) draw_bar(axis_label(ABS_RZ), ABS_RZ, 36);
	if (abs_supported[ABS_GAS]) draw_bar(axis_label(ABS_GAS), ABS_GAS, 36);
	if (abs_supported[ABS_BRAKE]) draw_bar(axis_label(ABS_BRAKE), ABS_BRAKE, 36);
	if (abs_supported[ABS_HAT0X] || abs_supported[ABS_HAT0Y]) {
		/* hat 的值是有符号的：上/左为 -1，下/右为 +1。
		 * 只判断“非零”会让所有方向都点亮 UP/LEFT
		 * （gpio-keys 通过 linux,input-value 区分正负）。 */
		int up    = abs_val[ABS_HAT0Y] < 0;
		int down  = abs_val[ABS_HAT0Y] > 0;
		int left  = abs_val[ABS_HAT0X] < 0;
		int right = abs_val[ABS_HAT0X] > 0;
		out(" D-pad: %s %s %s %s\n",
		    up ? "\033[7m[UP]\033[0m" : "[UP]",
		    down ? "\033[7m[DOWN]\033[0m" : "[DOWN]",
		    left ? "\033[7m[LEFT]\033[0m" : "[LEFT]",
		    right ? "\033[7m[RIGHT]\033[0m" : "[RIGHT]");
	}

	out("\n Press buttons / move sticks. Stop: sudo pkill gptest_tui\n");
	out("\033[?25l");
}

/* 处理一条 evdev 事件 */
static void update(int type, int code, int value)
{
	int i;

	if (type == EV_KEY) {
		for (i = 0; i < NKEYS; i++)
			if (keys[i].code == code)
				keys[i].down = !!value;
		if (value == 1)
			vib_pulse();
	} else if (type == EV_ABS && code >= 0 && code < ABS_CNT) {
		abs_val[code] = value;
	}
}

int main(void)
{
	struct pollfd pfd[MAX_DEVS];
	long long last = 0;
	int dirty = 1;

	/* 必须画在文本控制台上（fbcon），优先 /dev/tty0 */
	outfd = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (outfd < 0) {
		outfd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
		if (outfd < 0)
			return 1;
	}

	vibfd = open("/dev/vibpulse", O_WRONLY | O_CLOEXEC);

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
		/* 限帧，避免高频事件刷屏 */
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
	return 0;
}
