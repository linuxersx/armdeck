// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 ArmDeck
/*
 * armdeck-powerd — ArmDeck 系统级电源与休眠策略。
 * armdeck-powerd — ArmDeck system-level power and sleep policy.
 *
 * 不 grab 物理电源键：
 * Does not grab the physical power key:
 *   - 只读 KEY_POWER，用于唤醒/解冻；
 *   - Read-only KEY_POWER, used for wake/thaw;
 *   - 太极/MinUI 短按由本程序关背光；
 *   - Short press in Taiji/MinUI turns off the backlight in this program;
 *   - Steam 短按原生锁屏/息屏，本程序只观察 LockedHint/backlight；
 *   - Steam short press uses native lock/screen-off; this program only observes LockedHint/backlight;
 *   - 长按继续由 Steam/太极原生菜单处理。
 *   - Long press continues to be handled by the native Steam/Taiji menu.
 *
 * 显式 Sleep 由 systemd-suspend.service 的 drop-in 调用
 * Explicit Sleep is invoked by the systemd-suspend.service drop-in as
 * `armdeck-powerd sleep`，在 native 与 fake-dozed 之间分发。
 * `armdeck-powerd sleep`, which dispatches between native and fake-dozed.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <gio/gio.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define ARMDECK_BTPROTO_HCI 1
#define ARMDECK_HCI_DEV_NONE 0xffff
#define ARMDECK_HCI_CHANNEL_MONITOR 2

/* Wi-Fi 活动阈值：按采样窗口内的平均字节率判断，避免单次 500ms 突发
 * 误判，也避免低码率音频/下载被误认为无活动。
 * Wi-Fi activity threshold: use the average byte rate over the sample window
 * to avoid single 500ms burst false positives and missing low-bitrate traffic. */
#define WIFI_ACTIVITY_BYTES_PER_SEC 4096ULL

struct armdeck_sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

#define CONF "/etc/armdeck/powerd.conf"
#define RUNDIR "/run/armdeck"
#define STATE RUNDIR "/screen-off"
#define SLEEPING RUNDIR "/sleeping"
#define FROZEN RUNDIR "/frozen"
#define PROFILE_MARK RUNDIR "/profile-before"
#define WIFI_PS_MARK RUNDIR "/wifi-ps-before"
#define FAKE_WIFI RUNDIR "/fakedozed-wifi"
#define FAKE_BT RUNDIR "/fakedozed-bt"
#define FAKE_BT_RECONNECT RUNDIR "/fakedozed-bt-reconnect"
#define FAKE_UDC RUNDIR "/fakedozed-udc"
#define FAN_OFF_MARK RUNDIR "/fan-off"
#define BRIGHT_SAVE RUNDIR "/brightness-before"
#define CGROUP_FREEZE "/sys/fs/cgroup/user.slice/cgroup.freeze"
#define CGROUP_EVENTS "/sys/fs/cgroup/user.slice/cgroup.events"
#define NATIVE_TABLE_SYS "/usr/share/armdeck/sleep-quirks.conf"
#define NATIVE_TABLE_ETC "/etc/armdeck/sleep-quirks.conf"
#define NATIVE_DIR "/var/lib/armdeck"
#define NATIVE_PENDING NATIVE_DIR "/native-pending"
#define NATIVE_BAD NATIVE_DIR "/native-bad"
#define NATIVE_OK NATIVE_DIR "/native-ok"
#define DEEP_LOG NATIVE_DIR "/deep.log"
#define MEM_SLEEP "/sys/power/mem_sleep"

#define LOCK_STATE RUNDIR "/lock-state"
#define WAKE_REQUEST RUNDIR "/wake-request"
#define DPMS_LOCK RUNDIR "/dpms.lock"
#define DPMS_LAST_OFF RUNDIR "/dpms-last-off"
/* 输出 power off 后至少间隔这么久才允许重新 on，避免快速 off/on 或
 * After powering off the output, require at least this interval before turning it on again, to avoid rapid off/on or
 * 中止冻结时连续 CRTC commit 触发 Odin3 QTB/DPU runtime suspend 边界。
 * consecutive CRTC commits when aborting freeze triggering the Odin3 QTB/DPU runtime suspend boundary. */
#define DPMS_MIN_INTERVAL_MS 800
#define LOCK_REQUEST_FILE "/run/user/1000/taiji/lock_request"
#define LOCK_REQUEST_DIR "/run/user/1000/taiji"
#define DBUS_NAME "org.armdeck.Power1"
#define DBUS_PATH "/org/armdeck/Power1/Lock1"
#define DBUS_IFACE "org.armdeck.Power1.Lock1"

#define MAX_DEVS 32

struct config {
    char backend[32];
    int deep_ok;
    int settle_sec;
    int fake_deep_sec;
    int fake_usb_sec;
    int usb_pc_keep;
    int wifi_ps;
    int profile_saver;
    int freeze;
    int native_idle_sec;
    int native_rtc_sec;
    int native_guard;   /* 仅测试阶段开启：native 失败时写 native-bad 并禁用 native */
    // Only enabled during testing: write native-bad and disable native when native fails
    char lock_mode[16];
    int wake_only_power;
    int boot_lock;
    int ack_timeout_ms;
    int wake_input_guard_ms;
};

struct session {
    char id[32];
    char kind[16];
    char user[64];
    char uid[32];
    int active;
    int locked;
};

static struct config cfg = {
    .backend = "auto",
    .deep_ok = 0,
    .settle_sec = 2,
    .fake_deep_sec = 30,
    .fake_usb_sec = 60,
    .usb_pc_keep = 1,
    .wifi_ps = 1,
    .profile_saver = 1,
    .freeze = 1,
    .native_idle_sec = 300,
    .native_rtc_sec = 0,
    .native_guard = 0,
    .lock_mode = "press3",
    .wake_only_power = 1,
    .boot_lock = 0,
    .ack_timeout_ms = 400,
    .wake_input_guard_ms = 150,
};

static volatile sig_atomic_t stop;
static long wake_guard_ms;

/* Odin3 deep quirk：睡眠期间 USB 断开（尤其连着进入 deep 后拔线）会触发
 * Odin3 deep quirk: USB disconnect during sleep (especially unplugging after entering deep while connected) triggers
 * SM8750 固件 power-collapse 硬挂死。进入 deep 前主动清掉 USB role 并
 * a hard hang from SM8750 firmware power-collapse. Before entering deep, actively clear the USB role and
 * soft-disconnect UDC，把 USB 从 deep 唤醒/电源岛链里摘出去；resume 后恢复。
 * soft-disconnect the UDC to remove USB from the deep wake/power-island chain; restore after resume. */
static int usb_quarantine_active;
static int usb_resume_force_reconnect;
static char usb_quarantine_role_path[320];
static char usb_quarantine_role[32];
static int usb_quarantine_udc_disconnected;

static char bl_dir[256] = "/sys/class/backlight/backlight";

static const char *bl_file(const char *name)
{
    static char buf[320];
    snprintf(buf, sizeof(buf), "%s/%s", bl_dir, name);
    return buf;
}

static void detect_backlight(void)
{
    glob_t g;
    size_t i;

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/backlight/*", 0, NULL, &g) == 0) {
        for (i = 0; i < g.gl_pathc; i++) {
            char p[320];
            struct stat st;
            snprintf(p, sizeof(p), "%s/bl_power", g.gl_pathv[i]);
            if (stat(p, &st) == 0) {
                snprintf(bl_dir, sizeof(bl_dir), "%s", g.gl_pathv[i]);
                break;
            }
        }
        globfree(&g);
    }
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void logmsg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("armdeck-powerd: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static int read_int(const char *path, int def)
{
    char buf[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;
    if (fd < 0)
        return def;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return def;
    buf[n] = 0;
    return atoi(buf);
}

static unsigned long long read_ull(const char *path, unsigned long long def)
{
    char buf[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;
    if (fd < 0)
        return def;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return def;
    buf[n] = 0;
    return strtoull(buf, NULL, 10);
}

static int write_str(const char *path, const char *value)
{
    /* 普通 marker 需要 O_CREAT；sysfs/cgroup 文件已存在，O_CREAT 也可能被拒绝，失败时重试。 */
    /* Regular markers need O_CREAT; sysfs/cgroup files already exist and O_CREAT may be rejected, so retry on failure. */
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    ssize_t n;
    if (fd < 0)
        fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    n = write(fd, value, strlen(value));
    close(fd);
    return n == (ssize_t)strlen(value) ? 0 : -1;
}

static int run_cmd(char *out, size_t outlen, const char *fmt, ...)
{
    char cmd[512];
    va_list ap;
    FILE *fp;
    size_t used = 0;

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    fp = popen(cmd, "r");
    if (!fp)
        return -1;
    if (out && outlen) {
        while (used + 1 < outlen && fgets(out + used, outlen - used, fp))
            used = strlen(out);
        out[used] = 0;
    }
    return pclose(fp);
}

static int run_ok(const char *fmt, ...)
{
    char cmd[2048];
    va_list ap;
    int rc;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    rc = system(cmd);
    return rc == 0 ? 0 : -1;
}

static void load_conf(void)
{
    FILE *f = fopen(CONF, "r");
    char line[256];
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        char *v;
        if (!eq || line[0] == '#')
            continue;
        *eq = 0;
        v = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (!strcmp(line, "BACKEND"))
            snprintf(cfg.backend, sizeof(cfg.backend), "%s", v);
        else if (!strcmp(line, "DEEP_OK"))
            cfg.deep_ok = atoi(v);
        else if (!strcmp(line, "NATIVE_IDLE_SEC"))
            cfg.native_idle_sec = atoi(v);
        else if (!strcmp(line, "NATIVE_RTC_SEC"))
            cfg.native_rtc_sec = atoi(v);
        else if (!strcmp(line, "NATIVE_GUARD"))
            cfg.native_guard = atoi(v);
        else if (!strcmp(line, "SETTLE_SEC"))
            cfg.settle_sec = atoi(v);
        else if (!strcmp(line, "FAKE_DEEP_SEC"))
            cfg.fake_deep_sec = atoi(v);
        else if (!strcmp(line, "FAKE_USB_SEC"))
            cfg.fake_usb_sec = atoi(v);
        else if (!strcmp(line, "USB_PC_KEEP"))
            cfg.usb_pc_keep = atoi(v);
        else if (!strcmp(line, "WIFI_POWER_SAVE"))
            cfg.wifi_ps = atoi(v);
        else if (!strcmp(line, "POWER_PROFILE_SAVER"))
            cfg.profile_saver = atoi(v);
        else if (!strcmp(line, "FREEZE"))
            cfg.freeze = atoi(v);
        else if (!strcmp(line, "LOCK_MODE")) {
            if (!strcmp(v, "off") || !strcmp(v, "press3"))
                snprintf(cfg.lock_mode, sizeof(cfg.lock_mode), "%s", v);
        }
        else if (!strcmp(line, "WAKE_ONLY_POWER"))
            cfg.wake_only_power = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "BOOT_LOCK"))
            cfg.boot_lock = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "ACK_TIMEOUT_MS")) {
            int ms = atoi(v);
            if (ms >= 50 && ms <= 10000)
                cfg.ack_timeout_ms = ms;
        }
        else if (!strcmp(line, "WAKE_INPUT_GUARD_MS")) {
            int ms = atoi(v);
            if (ms >= 0 && ms <= 5000)
                cfg.wake_input_guard_ms = ms;
        }
    }
    fclose(f);
}

/* 通过 sysfs 探测无线网卡，避免 fake-dozed 轮询里反复 spawn nmcli。 */
/* Detect the wireless NIC via sysfs to avoid repeatedly spawning nmcli in the fake-dozed polling loop. */
static const char *wifi_iface(char *buf, size_t len)
{
    static const char *patterns[] = {
        "/sys/class/net/*/wireless",
        "/sys/class/net/*/phy80211",
    };
    glob_t g;
    size_t i, k;
    const char *prefix = "/sys/class/net/";

    if (access("/sys/class/net/wlan0/wireless", F_OK) == 0 ||
        access("/sys/class/net/wlan0/phy80211", F_OK) == 0) {
        snprintf(buf, len, "wlan0");
        return buf;
    }
    for (k = 0; k < G_N_ELEMENTS(patterns); k++) {
        memset(&g, 0, sizeof(g));
        if (glob(patterns[k], 0, NULL, &g) != 0)
            continue;
        for (i = 0; i < g.gl_pathc; i++) {
            const char *p = g.gl_pathv[i] + strlen(prefix);
            const char *slash = strchr(p, '/');
            if (slash && slash > p) {
                snprintf(buf, len, "%.*s", (int)(slash - p), p);
                globfree(&g);
                return buf;
            }
        }
        globfree(&g);
    }
    snprintf(buf, len, "wlan0");
    return buf;
}

static unsigned long long wifi_bytes(void)
{
    char ifc[64];
    char path[256];
    unsigned long long sum = 0;
    wifi_iface(ifc, sizeof(ifc));
    snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/rx_bytes", ifc);
    sum += read_ull(path, 0);
    snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/tx_bytes", ifc);
    sum += read_ull(path, 0);
    return sum;
}

/* 蓝牙活动通过 HCI monitor 通道统计真实 HCI 流量；仅连接状态不算活动，
 * 这样连着空闲蓝牙耳机/手柄也会按无活动计时进入 fake-dozed deep。
 * Bluetooth activity is measured from real HCI traffic via the HCI monitor
 * channel; connection state alone is not activity, so an idle connected
 * headset/controller still reaches fake-dozed deep after the idle timeout. */
static int bt_monitor_open(void)
{
    int fd;
    struct armdeck_sockaddr_hci addr;

    fd = socket(AF_BLUETOOTH,
                SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,
                ARMDECK_BTPROTO_HCI);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof(addr));
    addr.hci_family = AF_BLUETOOTH;
    addr.hci_dev = ARMDECK_HCI_DEV_NONE;
    addr.hci_channel = ARMDECK_HCI_CHANNEL_MONITOR;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bt_monitor_drain(int fd)
{
    char buf[4096];
    int total = 0;
    int reads = 0;

    if (fd < 0)
        return 0;
    while (total < 256 * 1024 && reads++ < 256) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            total += (int)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    return total;
}

static int deep_irq_sum(const char *needle);

static int rtc_alarm_irq_sum(void)
{
    FILE *f = fopen("/proc/interrupts", "r");
    char line[1024];
    int sum = 0;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        char *p;
        if (!strstr(line, "rtc") || !strstr(line, "alarm"))
            continue;
        p = strchr(line, ':');
        if (!p)
            continue;
        p++;
        while (*p) {
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p < '0' || *p > '9')
                break;
            sum += (int)strtol(p, &p, 10);
        }
    }
    fclose(f);
    return sum;
}

static int usb_activity_irq_sum(void)
{
    int a = deep_irq_sum("dwc3");
    int b = deep_irq_sum("xhci");
    if (a < 0)
        a = 0;
    if (b < 0)
        b = 0;
    return a + b;
}

struct net_activity {
    int started;
    int bt_fd;
    unsigned long long wifi_bytes;
    long wifi_at;
    int usb_irq;
};

static void net_activity_init(struct net_activity *a)
{
    memset(a, 0, sizeof(*a));
    a->bt_fd = -1;
    a->usb_irq = -1;
}

static void net_activity_reset(struct net_activity *a, long now)
{
    a->wifi_bytes = wifi_bytes();
    a->wifi_at = now;
    a->usb_irq = usb_activity_irq_sum();
    (void)bt_monitor_drain(a->bt_fd);
}

static void net_activity_start(struct net_activity *a)
{
    static int warned;
    long now = now_ms();

    memset(a, 0, sizeof(*a));
    a->bt_fd = bt_monitor_open();
    if (a->bt_fd < 0) {
        if (!warned) {
            logmsg("bt monitor unavailable: %s; using timeout only",
                   strerror(errno));
            warned = 1;
        }
    }
    a->started = 1;
    net_activity_reset(a, now);
}

static void net_activity_stop(struct net_activity *a)
{
    if (a->bt_fd >= 0) {
        close(a->bt_fd);
        a->bt_fd = -1;
    }
    a->started = 0;
}

/* 返回 1 表示有 WiFi/蓝牙/USB 真实流量活动；include_radio=0 时只检查 USB
 *（fake-dozed deep 关闭 WiFi/蓝牙后仍要让 USB 活动阻止进入 native）。
 * 活动只重置空闲计时，不唤醒屏幕、不恢复射频。
 * Returns 1 for real Wi-Fi/Bluetooth/USB traffic activity; with
 * include_radio=0 only USB is checked (after fake-dozed deep turns off
 * Wi-Fi/Bluetooth, USB activity must still block native suspend).
 * Activity only resets the idle timer; it never wakes the screen or restores radios. */
static int net_activity_poll(struct net_activity *a, long now, int include_radio)
{
    int active = 0;
    long dt = now - a->wifi_at;

    if (dt >= 200) {
        unsigned long long cur = wifi_bytes();
        unsigned long long delta = cur >= a->wifi_bytes ?
                                   cur - a->wifi_bytes : 0;
        a->wifi_bytes = cur;
        a->wifi_at = now;
        if (include_radio && delta * 1000ULL >=
            WIFI_ACTIVITY_BYTES_PER_SEC * (unsigned long long)dt)
            active = 1;
    }
    if (include_radio && bt_monitor_drain(a->bt_fd) > 0)
        active = 1;
    else if (!include_radio)
        (void)bt_monitor_drain(a->bt_fd);

    {
        int cur = usb_activity_irq_sum();
        if (a->usb_irq >= 0 && cur > a->usb_irq)
            active = 1;
        a->usb_irq = cur;
    }
    return active;
}

static int typec_host(void)
{
    char buf[128];
    int fd = open("/sys/class/typec/port0/data_role", O_RDONLY | O_CLOEXEC);
    ssize_t n;
    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return strstr(buf, "[host]") != NULL;
}

/* UDC 已 configured 说明主机完成了枚举，数据链路存在。
 * UDC being configured means the host completed enumeration and a data link exists.
 * 比 usb_type 更可靠：MTP/ADB 都依赖这条链路。
 * More reliable than usb_type: both MTP/ADB depend on this link. */
static int usb_configured(void)
{
    glob_t g;
    size_t i;
    int ret = 0;

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/udc/*/state", 0, NULL, &g) != 0)
        return 0;
    for (i = 0; i < g.gl_pathc; i++) {
        char buf[64];
        int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
        ssize_t n;
        if (fd < 0)
            continue;
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0)
            continue;
        buf[n] = 0;
        if (strstr(buf, "configured")) {
            ret = 1;
            break;
        }
    }
    globfree(&g);
    return ret;
}

static int usb_mode(void)
{
    glob_t g;
    size_t i;
    int ret = 0;
    char buf[512];

    if (typec_host())
        return 2; /* host */
    /* 已和主机完成枚举：PC/数据链路，保留 ADB/MTP。 */
    /* Enumerated with the host: PC/data link, keep ADB/MTP. */
    if (usb_configured())
        return 1;
    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/power_supply/*/usb_type", 0, NULL, &g) == 0) {
        for (i = 0; i < g.gl_pathc; i++) {
            int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
            ssize_t n;
            if (fd < 0)
                continue;
            n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n <= 0)
                continue;
            buf[n] = 0;
            if (strstr(buf, "[CDP]") || strstr(buf, "[SDP]")) {
                ret = 1; /* pc */
                break;
            }
            if (strstr(buf, "[DCP]"))
                ret = 3; /* charger */
        }
    }
    globfree(&g);
    return ret;
}

static int screen_off(void)
{
    glob_t g;
    size_t i;
    int bright = read_int(bl_file("actual_brightness"), 1);

    if (access(STATE, F_OK) == 0)
        return 1;
    if (bright == 0)
        return 1;
    /* Steam/合成器可能只置 bl_power（FB_BLANK_POWERDOWN=4），
     * The Steam/compositor may only set bl_power (FB_BLANK_POWERDOWN=4),
     * actual_brightness 仍是旧值；这里一并识别。
     * while actual_brightness still holds the old value; detect that here as well. */
    if (read_int(bl_file("bl_power"), 0) != 0)
        return 1;
    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/drm/card0-*/dpms", 0, NULL, &g) == 0) {
        for (i = 0; i < g.gl_pathc; i++) {
            char buf[32];
            int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
            ssize_t n;
            if (fd < 0)
                continue;
            n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n > 0) {
                buf[n] = 0;
                if (!strncmp(buf, "Off", 3)) {
                    globfree(&g);
                    return 1;
                }
            }
        }
    }
    globfree(&g);
    return 0;
}

static int gamescope_sleep(int on)
{
    glob_t g;
    size_t i;
    int ok = 0;

    memset(&g, 0, sizeof(g));
    if (glob("/run/user/*/gamescope-[0-9]*", 0, NULL, &g) != 0)
        return -1;
    for (i = 0; i < g.gl_pathc; i++) {
        struct stat st;
        struct passwd *pw;
        char user[64], sock[64], uid[32], cmd[1024];
        const char *base = strrchr(g.gl_pathv[i], '/');
        const char *slash;

        if (stat(g.gl_pathv[i], &st) != 0 || !S_ISSOCK(st.st_mode))
            continue;
        pw = getpwuid(st.st_uid);
        if (!pw)
            continue;
        snprintf(user, sizeof(user), "%s", pw->pw_name);
        slash = strchr(g.gl_pathv[i] + 10, '/');
        if (!slash)
            continue;
        snprintf(uid, sizeof(uid), "%.*s", (int)(slash - (g.gl_pathv[i] + 10)),
                 g.gl_pathv[i] + 10);
        base = base ? base + 1 : g.gl_pathv[i];
        snprintf(sock, sizeof(sock), "%s", base);
        snprintf(cmd, sizeof(cmd),
                 "timeout 5 runuser -u %s -- env XDG_RUNTIME_DIR=/run/user/%s "
                 "WAYLAND_DISPLAY=%s GAMESCOPE_WAYLAND_DISPLAY=%s "
                 "gamescopectl drm_sleep_internal_screen %d >/dev/null 2>&1",
                 user, uid, sock, sock, on ? 1 : 0);
        if (run_ok("%s", cmd) == 0)
            ok = 1;
    }
    globfree(&g);
    return ok ? 0 : -1;
}

/* Taiji 合成器 DPMS 开关（docs/70 约定）。优先于背光 bl_power 回退。 */
/* Taiji compositor DPMS switch (docs/70 convention). Preferred over the backlight bl_power fallback. */
static int taiji_sleep(int on)
{
    glob_t g;
    size_t i;
    int ok = 0;

    memset(&g, 0, sizeof(g));
    if (glob("/run/user/*/taiji-compositor.sock", 0, NULL, &g) != 0)
        return -1;
    for (i = 0; i < g.gl_pathc; i++) {
        struct stat st;
        struct passwd *pw;
        char user[64], uid[32];
        const char *slash;

        if (stat(g.gl_pathv[i], &st) != 0 || !S_ISSOCK(st.st_mode))
            continue;
        pw = getpwuid(st.st_uid);
        if (!pw)
            continue;
        snprintf(user, sizeof(user), "%s", pw->pw_name);
        slash = strchr(g.gl_pathv[i] + 10, '/');
        if (!slash)
            continue;
        snprintf(uid, sizeof(uid), "%.*s",
                 (int)(slash - (g.gl_pathv[i] + 10)),
                 g.gl_pathv[i] + 10);
        if (run_ok("timeout 5 runuser -u %s -- env XDG_RUNTIME_DIR=/run/user/%s "
                   "sh -c 'command -v taiji-compositor-ctl >/dev/null && "
                   "taiji-compositor-ctl set-output-power %s' "
                   ">/dev/null 2>&1",
                   user, uid, on ? "off" : "on") == 0)
            ok = 1;
    }
    globfree(&g);
    return ok ? 0 : -1;
}

static void blank_once(int on)
{
    /* user.slice 已冻结说明已经进入 fake-dozed（屏已灭）；此时再 runuser
     * user.slice being frozen means we are already in fake-dozed (screen is off); calling the compositor via runuser at this point
     * 调合成器会被冻结阻塞，直接跳过。
     * would block due to the freeze, so skip it. */
    if (on && access(FROZEN, F_OK) == 0)
        return;
    if (gamescope_sleep(on) == 0)
        return;
    if (taiji_sleep(on) == 0) {
        /* TAIJI ctl 幂等：若 dpms 已是 On 但内核 bl_power/actual_brightness
         * TAIJI ctl is idempotent: if dpms is already On but the kernel bl_power/actual_brightness
         * 还停在 off（前面 fallback 或 ctl 超时造成），在亮屏时补一次背光恢复。
         * is still off (caused by an earlier fallback or ctl timeout), perform a backlight restore when turning the screen on. */
        if (!on &&
            (read_int(bl_file("bl_power"), 0) != 0 ||
             read_int(bl_file("actual_brightness"), 1) == 0)) {
            if (read_int(bl_file("actual_brightness"), 1) == 0) {
                int bright = read_int(bl_file("brightness"), -1);
                int saved = read_int(BRIGHT_SAVE, -1);
                int val = saved > 0 ? saved : bright;
                if (val > 0) {
                    char b[32];
                    snprintf(b, sizeof(b), "%d", val);
                    write_str(bl_file("brightness"), b);
                }
            }
            write_str(bl_file("bl_power"), "0");
        }
        return;
    }
    if (write_str(bl_file("bl_power"), on ? "4" : "0") == 0)
        return;
    if (on) {
        int bright = read_int(bl_file("brightness"), -1);
        if (bright > 0) {
            char b[32];
            snprintf(b, sizeof(b), "%d", bright);
            write_str(BRIGHT_SAVE, b);
            write_str(bl_file("brightness"), "0");
        }
    } else {
        int saved = read_int(BRIGHT_SAVE, -1);
        int max = read_int(bl_file("max_brightness"), 1);
        char b[32];
        if (saved > 0)
            snprintf(b, sizeof(b), "%d", saved);
        else
            snprintf(b, sizeof(b), "%d", max / 2 > 0 ? max / 2 : 1);
        write_str(bl_file("brightness"), b);
        unlink(BRIGHT_SAVE);
    }
}

static long read_dpms_last_off(void)
{
    FILE *f = fopen(DPMS_LAST_OFF, "r");
    long v = -1;
    if (!f)
        return -1;
    if (fscanf(f, "%ld", &v) != 1)
        v = -1;
    fclose(f);
    return v;
}

static void write_dpms_last_off(long ms)
{
    char buf[32];
    int fd = open(DPMS_LAST_OFF, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int n = snprintf(buf, sizeof(buf), "%ld\n", ms);
    if (fd < 0)
        return;
    (void)write(fd, buf, (size_t)n);
    close(fd);
}

/* 串行化 daemon 与 sleep 进程的 DPMS 切换，并限制 off→on 的最小间隔。 */
/* Serialize DPMS switching between the daemon and sleep processes, and enforce a minimum off→on interval. */
static void blank(int on)
{
    int lfd;

    if (on && access(FROZEN, F_OK) == 0)
        return;
    lfd = open(DPMS_LOCK, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lfd >= 0)
        (void)flock(lfd, LOCK_EX);
    if (!on) {
        long last = read_dpms_last_off();
        long now = now_ms();
        if (last > 0 && now >= last && now - last < DPMS_MIN_INTERVAL_MS) {
            long wait_ms = DPMS_MIN_INTERVAL_MS - (now - last);
            logmsg("dpms guard: wait %ldms before output on", wait_ms);
            usleep((useconds_t)wait_ms * 1000);
        }
    }
    blank_once(on);
    if (on)
        write_dpms_last_off(now_ms());
    else
        unlink(DPMS_LAST_OFF);
    if (lfd >= 0) {
        (void)flock(lfd, LOCK_UN);
        close(lfd);
    }
}

static int cgroup_frozen_state(int *out)
{
    FILE *f = fopen(CGROUP_EVENTS, "r");
    char line[128];
    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "frozen ", 7)) {
            fclose(f);
            *out = atoi(line + 7);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

static int *g_power_fds;
static int g_power_fd_count;

/* 等待冻结确认期间同时监听电源键：用户刚息屏就按电源键时立即中止冻结，
 * Also listen for the power key while waiting for freeze confirmation: if the user presses the power key right after screen-off, abort the freeze immediately,
 * 避免主线程被 5s freeze 等待卡住、导致唤醒延迟或按键事件被后续重扫丢弃。
 * to avoid blocking the main thread on the 5s freeze wait, which would delay wake or cause the key event to be dropped by a later rescan. */
static int poll_power_key_press(int timeout_ms)
{
    struct pollfd pfd[MAX_DEVS];
    int i, rc;

    if (!g_power_fds || g_power_fd_count <= 0) {
        if (timeout_ms > 0)
            usleep((useconds_t)timeout_ms * 1000);
        return 0;
    }
    for (i = 0; i < g_power_fd_count; i++) {
        pfd[i].fd = g_power_fds[i];
        pfd[i].events = POLLIN;
        pfd[i].revents = 0;
    }
    rc = poll(pfd, g_power_fd_count, timeout_ms);
    if (rc <= 0)
        return 0;
    for (i = 0; i < g_power_fd_count; i++) {
        struct input_event ev[32];
        ssize_t n;
        size_t k;

        if (g_power_fds[i] < 0 || !(pfd[i].revents & POLLIN))
            continue;
        n = read(g_power_fds[i], ev, sizeof(ev));
        if (n <= 0)
            continue;
        for (k = 0; k < (size_t)n / sizeof(ev[0]); k++) {
            if (ev[k].type == EV_KEY && ev[k].code == KEY_POWER &&
                ev[k].value == 1)
                return 1;
        }
    }
    return 0;
}

static int wait_cgroup_frozen(int want, int timeout_ms)
{
    int waited = 0;
    while (waited <= timeout_ms) {
        int v = 0;
        if (cgroup_frozen_state(&v) == 0 && v == want)
            return 0;
        usleep(50000);
        waited += 50;
    }
    return -1;
}

/* 返回 1 表示冻结等待期间收到电源键按下，已被调用方取消待机。 */
/* Returns 1 to indicate a power key press was received during the freeze wait and standby was cancelled by the caller. */
static int freeze_user(int on)
{
    if (!cfg.freeze) {
        if (!on)
            unlink(FROZEN);
        return 0;
    }
    if (write_str(CGROUP_FREEZE, on ? "1" : "0") != 0) {
        logmsg("%s: failed to write %s", on ? "freeze" : "thaw",
               CGROUP_FREEZE);
        if (!on)
            unlink(FROZEN);
        return 0;
    }
    if (on) {
        int waited = 0;
        while (waited <= 5000) {
            int v = 0;
            if (cgroup_frozen_state(&v) == 0 && v == 1) {
                write_str(FROZEN, "1");
                return 0;
            }
            if (poll_power_key_press(50)) {
                logmsg("freeze aborted by power key");
                write_str(CGROUP_FREEZE, "0");
                if (wait_cgroup_frozen(0, 2000) != 0)
                    logmsg("thaw: timeout");
                unlink(FROZEN);
                return 1;
            }
            waited += 50;
        }
        logmsg("freeze: timeout");
    } else {
        /* 唤醒时先等 user.slice 真正解冻，再让 blank()/gamescopectl 开屏，
         * On wake, wait for user.slice to actually thaw before letting blank()/gamescopectl turn the screen on,
         * 避免 gamescope 还处于冻结状态导致开屏命令丢失。
         * to avoid losing the screen-on command while gamescope is still frozen. */
        if (wait_cgroup_frozen(0, 2000) != 0)
            logmsg("thaw: timeout");
        unlink(FROZEN);
    }
    return 0;
}

#define PPD_NAME "org.freedesktop.UPower.PowerProfiles"
#define PPD_PATH "/org/freedesktop/UPower/PowerProfiles"
#define PPD_IFACE "org.freedesktop.UPower.PowerProfiles"
#define PPD_PROP_IFACE "org.freedesktop.DBus.Properties"

/* 直接走 GDBus 读写 PowerProfiles.ActiveProfile，避免每次 spawn
 * Access PowerProfiles.ActiveProfile directly via GDBus to avoid spawning
 * powerprofilesctl（Python 启动在这台设备上一次就要 3~4 秒，拖慢息屏/唤醒）。
 * powerprofilesctl each time (Python startup takes 3–4 seconds on this device, slowing screen-off/wake). */
static int ppd_get_active_profile(char *out, size_t len)
{
    GError *err = NULL;
    GVariant *res, *val = NULL;
    GDBusConnection *conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    const char *s;

    if (!conn) {
        logmsg("profile: cannot connect system bus: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        return -1;
    }
    res = g_dbus_connection_call_sync(
        conn, PPD_NAME, PPD_PATH, PPD_PROP_IFACE, "Get",
        g_variant_new("(ss)", PPD_IFACE, "ActiveProfile"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, &err);
    g_object_unref(conn);
    if (!res) {
        logmsg("profile: Get ActiveProfile failed: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        return -1;
    }
    g_variant_get(res, "(v)", &val);
    s = g_variant_get_string(val, NULL);
    snprintf(out, len, "%s", s ? s : "");
    g_variant_unref(val);
    g_variant_unref(res);
    return 0;
}

static int ppd_set_active_profile(const char *profile)
{
    GError *err = NULL;
    GVariant *params, *res;
    GDBusConnection *conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);

    if (!conn) {
        logmsg("profile: cannot connect system bus: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        return -1;
    }
    params = g_variant_ref_sink(
        g_variant_new("(ssv)", PPD_IFACE, "ActiveProfile",
                      g_variant_new_string(profile)));
    res = g_dbus_connection_call_sync(
        conn, PPD_NAME, PPD_PATH, PPD_PROP_IFACE, "Set", params, NULL,
        G_DBUS_CALL_FLAGS_NONE, 1000, NULL, &err);
    g_variant_unref(params);
    g_object_unref(conn);
    if (!res) {
        logmsg("profile: Set ActiveProfile '%s' failed: %s", profile,
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        return -1;
    }
    g_variant_unref(res);
    return 0;
}

static void profile_saver(void)
{
    char out[64];
    if (!cfg.profile_saver)
        return;
    if (ppd_get_active_profile(out, sizeof(out)) != 0 || !out[0])
        return;
    if (access(PROFILE_MARK, F_OK) != 0)
        write_str(PROFILE_MARK, out);
    (void)ppd_set_active_profile("power-saver");
}

static void profile_restore(void)
{
    char buf[64];
    int fd = open(PROFILE_MARK, O_RDONLY | O_CLOEXEC);
    ssize_t n;
    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    unlink(PROFILE_MARK);
    if (n <= 0)
        return;
    buf[n] = 0;
    buf[strcspn(buf, "\r\n")] = 0;
    if (buf[0])
        (void)ppd_set_active_profile(buf);
}

static void wifi_ps_on(void)
{
    char ifc[64], out[128];
    if (!cfg.wifi_ps || access(WIFI_PS_MARK, F_OK) == 0)
        return;
    wifi_iface(ifc, sizeof(ifc));
    run_cmd(out, sizeof(out), "iw dev %s get power_save 2>/dev/null", ifc);
    char *p = strrchr(out, ' ');
    write_str(WIFI_PS_MARK, p ? p + 1 : "off\n");
    run_ok("iw dev %s set power_save on >/dev/null 2>&1", ifc);
}

static void wifi_ps_off(void)
{
    char ifc[64], buf[32];
    int fd = open(WIFI_PS_MARK, O_RDONLY | O_CLOEXEC);
    ssize_t n;
    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    unlink(WIFI_PS_MARK);
    if (n <= 0)
        return;
    buf[n] = 0;
    buf[strcspn(buf, "\r\n")] = 0;
    wifi_iface(ifc, sizeof(ifc));
    run_ok("iw dev %s set power_save %s >/dev/null 2>&1", ifc,
           buf[0] ? buf : "off");
}

static void udc_soft(char *path, size_t len)
{
    glob_t g;
    path[0] = 0;
    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/udc/*/soft_connect", 0, NULL, &g) == 0) {
        if (g.gl_pathc)
            snprintf(path, len, "%s", g.gl_pathv[0]);
        globfree(&g);
    }
}

static void read_small_file(const char *path, char *out, size_t len)
{
    int fd;
    ssize_t n;

    if (!len)
        return;
    out[0] = 0;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    n = read(fd, out, len - 1);
    close(fd);
    if (n <= 0) {
        out[0] = 0;
        return;
    }
    out[n] = 0;
    out[strcspn(out, "\r\n")] = 0;
}

static int is_odin3_device(void)
{
    char buf[256];
    int fd;
    ssize_t n;

    fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return strstr(buf, "ayn,odin3") != NULL;
}

static void usb_deep_quarantine_prepare(void)
{
    glob_t g;

    usb_quarantine_active = 0;
    usb_quarantine_role_path[0] = 0;
    usb_quarantine_role[0] = 0;
    usb_quarantine_udc_disconnected = 0;

    if (!is_odin3_device())
        return;

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/usb_role/*/role", 0, NULL, &g) == 0) {
        if (g.gl_pathc) {
            snprintf(usb_quarantine_role_path, sizeof(usb_quarantine_role_path),
                     "%s", g.gl_pathv[0]);
            read_small_file(usb_quarantine_role_path,
                            usb_quarantine_role, sizeof(usb_quarantine_role));
            if (usb_quarantine_role[0] &&
                strcmp(usb_quarantine_role, "none") != 0) {
                if (write_str(usb_quarantine_role_path, "none") == 0) {
                    logmsg("native usb quarantine: role %s -> none",
                           usb_quarantine_role);
                    usb_quarantine_active = 1;
                } else {
                    logmsg("native usb quarantine: write role none failed");
                }
            }
        }
        globfree(&g);
    }

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/udc/*/soft_connect", 0, NULL, &g) == 0) {
        if (g.gl_pathc) {
            if (write_str(g.gl_pathv[0], "disconnect") == 0) {
                logmsg("native usb quarantine: UDC disconnect");
                usb_quarantine_udc_disconnected = 1;
                usb_quarantine_active = 1;
            } else {
                logmsg("native usb quarantine: UDC disconnect failed");
            }
        }
        globfree(&g);
    }
}

static void usb_deep_quarantine_restore(void)
{
    if (!usb_quarantine_active)
        return;

    if (usb_quarantine_role_path[0] && usb_quarantine_role[0] &&
        strcmp(usb_quarantine_role, "none") != 0) {
        if (write_str(usb_quarantine_role_path, usb_quarantine_role) == 0)
            logmsg("native usb quarantine: role restored to %s",
                   usb_quarantine_role);
        else
            logmsg("native usb quarantine: restore role %s failed",
                   usb_quarantine_role);
    }
    if (usb_quarantine_udc_disconnected)
        usb_resume_force_reconnect = 1;
    usb_quarantine_active = 0;
}

/* native resume 后部分机型（Odin3/QCOM DWC3）会丢失 USB gadget 配置，
 * After native resume, some models (Odin3/QCOM DWC3) lose USB gadget configuration:
 * 表现为 UDC state 仍是 not attached/default，仅靠 adbd-watch 要等 30s 才软重连。
 * the UDC state remains not attached/default, and relying on adbd-watch takes 30s to soft reconnect.
 * 这里在 systemd-sleep 返回后立刻做一次 UDC soft_connect 重连，主机通常几秒内恢复枚举。
 * Here, immediately after systemd-sleep returns, perform a UDC soft_connect reconnect; the host usually re-enumerates within seconds. */
static void usb_resume_reconnect(void)
{
    glob_t g;
    size_t i;

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/udc/*/soft_connect", 0, NULL, &g) != 0) {
        logmsg("usb resume: no UDC soft_connect found");
        return;
    }
    for (i = 0; i < g.gl_pathc; i++) {
        char dir[512], state_path[544], soft_path[544], state[64] = "";
        char *slash;
        int fd;
        ssize_t n;

        snprintf(dir, sizeof(dir), "%s", g.gl_pathv[i]);
        slash = strrchr(dir, '/');
        if (!slash)
            continue;
        *slash = 0;
        snprintf(state_path, sizeof(state_path), "%s/state", dir);
        snprintf(soft_path, sizeof(soft_path), "%s/soft_connect", dir);
        fd = open(state_path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            n = read(fd, state, sizeof(state) - 1);
            close(fd);
            if (n > 0) {
                state[n] = 0;
                state[strcspn(state, "\r\n")] = 0;
            }
        }
        if (!strcmp(state, "configured") && !usb_resume_force_reconnect) {
            logmsg("usb resume: UDC already configured (%s)", state_path);
            continue;
        }
        logmsg("usb resume: UDC state=%s%s, soft reconnect",
               state[0] ? state : "unknown",
               usb_resume_force_reconnect ? " (forced)" : "");
        /* quarantine 已在睡前写过 soft_connect=disconnect，resume 时 UDC 已停，
         * 直接 connect 即可；再写一次 disconnect 只会触发内核 "UDC had already
         * stopped" 警告并多等 500ms。非 quarantine 场景才先 disconnect 再 connect。
         * quarantine already wrote soft_connect=disconnect before sleep, so UDC is
         * stopped and a direct connect is enough; writing disconnect again only
         * triggers "UDC had already stopped" and wastes 500ms. For non-quarantine
         * cases do disconnect then connect. */
        if (usb_resume_force_reconnect) {
            if (write_str(soft_path, "connect") != 0) {
                logmsg("usb resume: write connect failed");
                continue;
            }
        } else {
            if (write_str(soft_path, "disconnect") != 0) {
                logmsg("usb resume: write disconnect failed");
                continue;
            }
            usleep(300000);
            if (write_str(soft_path, "connect") != 0) {
                logmsg("usb resume: write connect failed");
                continue;
            }
        }
        /* 只短暂确认是否重新枚举，不阻塞唤醒；失败由 adbd-watch 做 role/USB 重试。 */
        /* Briefly check re-enumeration without blocking wake; failures are retried
         * by adbd-watch via role/USB recovery. */
        {
            int k;
            for (k = 0; k < 5; k++) {
                usleep(100000);
                state[0] = 0;
                fd = open(state_path, O_RDONLY | O_CLOEXEC);
                if (fd >= 0) {
                    n = read(fd, state, sizeof(state) - 1);
                    close(fd);
                    if (n > 0) {
                        state[n] = 0;
                        state[strcspn(state, "\r\n")] = 0;
                    }
                }
                if (!strcmp(state, "configured"))
                    break;
            }
            if (!strcmp(state, "configured"))
                logmsg("usb resume: UDC configured after reconnect");
            else
                logmsg("usb resume: UDC still %s; adbd-watch will retry",
                       state[0] ? state : "unknown");
        }
    }
    globfree(&g);
}

static void usb_after_native_restore(void)
{
    usb_deep_quarantine_restore();
    usb_resume_reconnect();
    usb_resume_force_reconnect = 0;
}

/* 持久化 deep 测试打点：/var/lib/armdeck/deep.log，fsync 落盘，
 * Persist deep test checkpoints to /var/lib/armdeck/deep.log with fsync,
 * 即使 deep 挂死/冷启动也能保留最后一条 pre 记录和下一次 boot 记录。
 * so even a deep hang/cold boot retains the last pre record and the next boot record. */
static void deep_log_write(const char *fmt, ...)
{
    char msg[1024], line[1280], ts[32];
    struct stat st;
    time_t now = time(NULL);
    struct tm tm;
    va_list ap;
    int fd;

    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    mkdir(NATIVE_DIR, 0755);
    if (stat(DEEP_LOG, &st) == 0 && st.st_size > 256 * 1024)
        rename(DEEP_LOG, DEEP_LOG ".1");
    fd = open(DEEP_LOG, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    snprintf(line, sizeof(line), "%s %s\n", ts, msg);
    (void)write(fd, line, strlen(line));
    fsync(fd);
    close(fd);
}

static int deep_irq_sum(const char *needle)
{
    FILE *f = fopen("/proc/interrupts", "r");
    char line[1024];
    int sum = 0;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        char *p;
        if (!strstr(line, needle))
            continue;
        p = strchr(line, ':');
        if (!p)
            continue;
        p++;
        while (*p) {
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p < '0' || *p > '9')
                break;
            sum += (int)strtol(p, &p, 10);
        }
        break;
    }
    fclose(f);
    return sum;
}

static int deep_suspend_success(void)
{
    FILE *f = fopen("/sys/kernel/debug/suspend_stats", "r");
    char line[256];
    int v = -1;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "success: %d", &v) == 1)
            break;
    }
    fclose(f);
    return v;
}

static double deep_boottime_sec(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
        return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static void deep_usb_state(char *role, size_t role_len, char *udc, size_t udc_len)
{
    glob_t g;

    snprintf(role, role_len, "none");
    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/usb_role/*/role", 0, NULL, &g) == 0) {
        if (g.gl_pathc)
            read_small_file(g.gl_pathv[0], role, role_len);
        globfree(&g);
    }

    snprintf(udc, udc_len, "unknown");
    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/udc/*/state", 0, NULL, &g) == 0) {
        if (g.gl_pathc)
            read_small_file(g.gl_pathv[0], udc, udc_len);
        globfree(&g);
    }
}

static void deep_log_snapshot(const char *tag, const char *mode,
                              const char *result, int status,
                              double sleep_sec)
{
    char boot[64] = "", wake[64] = "", rtc_since[64] = "", mem[64] = "";
    char role[32] = "", udc[32] = "";

    read_small_file("/proc/sys/kernel/random/boot_id", boot, sizeof(boot));
    read_small_file("/sys/class/rtc/rtc0/wakealarm", wake, sizeof(wake));
    read_small_file("/sys/class/rtc/rtc0/since_epoch", rtc_since,
                    sizeof(rtc_since));
    read_small_file(MEM_SLEEP, mem, sizeof(mem));
    deep_usb_state(role, sizeof(role), udc, sizeof(udc));
    deep_log_write("%s: mode=%s result=%s status=%d sleep_sec=%.1f "
                   "boot_id=%s wakealarm=%s rtc_since=%s mem_sleep=%s "
                   "suspend_success=%d pwrkey_irq=%d rtc_irq=%d "
                   "usb_role=%s udc_state=%s guard=%d bad_marker=%d",
                   tag, mode && mode[0] ? mode : "-",
                   result && result[0] ? result : "-", status, sleep_sec,
                   boot[0] ? boot : "-", wake[0] ? wake : "-",
                   rtc_since[0] ? rtc_since : "-", mem[0] ? mem : "-",
                   deep_suspend_success(), deep_irq_sum("pmic_pwrkey"),
                   deep_irq_sum("pm8xxx_rtc_alarm"), role, udc,
                   cfg.native_guard, access(NATIVE_BAD, F_OK) == 0);
}

/* 读取 /sys/class/rfkill 下指定 type 的 soft 状态：
 * Read the soft state of the specified type under /sys/class/rfkill:
 * 1=至少一个设备未软阻断（radio on），0=全部软阻断（off），-1=未找到该类型。
 * 1=at least one device is not soft-blocked (radio on), 0=all are soft-blocked (off), -1=no device of that type found. */
static int radio_soft_enabled(const char *type)
{
    glob_t g;
    size_t i;
    int found = 0;

    memset(&g, 0, sizeof(g));
    if (glob("/sys/class/rfkill/rfkill*", 0, NULL, &g) != 0)
        return -1;
    for (i = 0; i < g.gl_pathc; i++) {
        char path[320], t[32] = "", s[16] = "";

        snprintf(path, sizeof(path), "%s/type", g.gl_pathv[i]);
        read_small_file(path, t, sizeof(t));
        if (strcmp(t, type) != 0)
            continue;
        found = 1;
        snprintf(path, sizeof(path), "%s/soft", g.gl_pathv[i]);
        read_small_file(path, s, sizeof(s));
        if (!strcmp(s, "0")) {
            globfree(&g);
            return 1;
        }
    }
    globfree(&g);
    return found ? 0 : -1;
}

/* native 唤醒后延迟补一次 WiFi radio on：NetworkManager 的 sleep wake 回调
 * Re-assert WiFi radio on after native wake with a delay: NetworkManager's sleep wake callback
 * 比 daemon 的 wake guard 晚，若立即恢复会被 NM 用睡前 WirelessEnabled=false
 * runs later than the daemon's wake guard; if restored immediately, NM will overwrite it with the pre-sleep WirelessEnabled=false
 * 覆盖并重新 soft-block。
 * and soft-block it again. */
static int wifi_reassert_pending;
static long wifi_reassert_at;

/* marker 内容：1=唤醒前 radio 开启（需要恢复），0=唤醒前已关闭（保持关闭）；
 * Marker content: 1=radio was on before wake (needs restore), 0=was off before wake (keep off);
 * 兼容旧版空 marker / "1" 默认恢复开启。
 * Compatible with legacy empty marker / "1" defaults to restoring on. */
static int mark_saved_enabled(const char *path)
{
    char buf[16] = "";

    read_small_file(path, buf, sizeof(buf));
    return strcmp(buf, "0") != 0;
}

static void bt_save_connected_devices(void)
{
    char out[4096];
    FILE *f;
    char *line, *save;
    int count = 0;

    unlink(FAKE_BT_RECONNECT);
    if (run_cmd(out, sizeof(out),
                "bluetoothctl devices Connected 2>/dev/null") < 0)
        return;
    f = fopen(FAKE_BT_RECONNECT, "w");
    if (!f)
        return;
    for (line = strtok_r(out, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char mac[20];
        if (sscanf(line, "Device %19s", mac) == 1) {
            fprintf(f, "%s\n", mac);
            count++;
        }
    }
    fclose(f);
    if (!count)
        unlink(FAKE_BT_RECONNECT);
}

static void bt_queue_reconnect(void)
{
    if (access(FAKE_BT_RECONNECT, F_OK) != 0)
        return;
    logmsg("fake-dozed: Bluetooth reconnect queued");
    run_ok("(sleep 2; while read -r mac; do "
           "[ -n \"$mac\" ] && timeout 15 bluetoothctl connect \"$mac\" "
           ">/dev/null 2>&1; done < %s; rm -f %s) >/dev/null 2>&1 &",
           FAKE_BT_RECONNECT, FAKE_BT_RECONNECT);
}

static void restore_radios(void)
{
    char path[256];
    if (access(FAKE_WIFI, F_OK) == 0) {
        if (mark_saved_enabled(FAKE_WIFI)) {
            logmsg("fake-dozed: restore WiFi on");
            run_ok("nmcli radio wifi on >/dev/null 2>&1");
            wifi_reassert_pending = 1;
            wifi_reassert_at = now_ms() + 2000;
        } else {
            logmsg("fake-dozed: WiFi was off before sleep; keep off");
        }
        unlink(FAKE_WIFI);
    }
    if (access(FAKE_BT, F_OK) == 0) {
        if (mark_saved_enabled(FAKE_BT)) {
            logmsg("fake-dozed: restore Bluetooth on");
            run_ok("rfkill unblock bluetooth >/dev/null 2>&1");
            bt_queue_reconnect();
        } else {
            logmsg("fake-dozed: Bluetooth was off before sleep; keep off");
            unlink(FAKE_BT_RECONNECT);
        }
        unlink(FAKE_BT);
    }
    if (access(FAKE_UDC, F_OK) == 0) {
        udc_soft(path, sizeof(path));
        if (path[0]) {
            if (write_str(path, "connect") == 0)
                logmsg("fake-dozed: restore USB gadget");
            else
                logmsg("fake-dozed: restore USB gadget failed");
        }
        unlink(FAKE_UDC);
    }
}

static void light_enter(void)
{
    /* 通知 powermgr：fake-dozed 期间低温时停扇，升温自动恢复。 */
    /* Notify powermgr: stop the fan during fake-dozed when temperature is low, auto-restore on temperature rise. */
    write_str(FAN_OFF_MARK, "1\n");
    profile_saver();
    wifi_ps_on();
}

static int usb_keep_allowed(void)
{
    int mode = usb_mode();
    if (mode == 2) /* host，可能是 U 盘/键鼠 */
    // host, possibly a USB drive or keyboard/mouse
        return 1;
    if (mode == 1 && cfg.usb_pc_keep) /* 接电脑：保 ADB/MTP */
    // connected to a PC: keep ADB/MTP
        return 1;
    return 0;
}

static void usb_maybe_off(void)
{
    char path[256];
    if (access(FAKE_UDC, F_OK) == 0 || usb_keep_allowed())
        return;
    udc_soft(path, sizeof(path));
    if (path[0]) {
        /* sysfs soft_connect 只接受 connect/disconnect，写 0/1 会 EINVAL。 */
        /* sysfs soft_connect only accepts connect/disconnect; writing 0/1 returns EINVAL. */
        if (write_str(path, "disconnect") == 0) {
            logmsg("fake-dozed: USB gadget off (no PC/host)");
            write_str(FAKE_UDC, "1");
        } else {
            logmsg("fake-dozed: USB gadget off failed");
        }
    }
}

static void deep_enter(void)
{
    if (access(FAKE_WIFI, F_OK) != 0) {
        int was_on = radio_soft_enabled("wlan");
        if (was_on == 0) {
            /* 睡前 WiFi 已关闭：不要改动，唤醒时保持关闭。 */
            /* WiFi was already off before sleep: do not modify, keep it off on wake. */
            logmsg("fake-dozed: WiFi already off (keep off)");
            write_str(FAKE_WIFI, "0\n");
        } else {
            logmsg("fake-dozed: WiFi off");
            run_ok("nmcli radio wifi off >/dev/null 2>&1");
            write_str(FAKE_WIFI, "1\n");
        }
    }
    if (access(FAKE_BT, F_OK) != 0) {
        int was_on = radio_soft_enabled("bluetooth");
        if (was_on <= 0) {
            /* 睡前蓝牙已软阻断或无蓝牙设备：保持关闭，唤醒时不要 unblock。 */
            /* Bluetooth was already soft-blocked or absent before sleep: keep it off, do not unblock on wake. */
            logmsg("fake-dozed: Bluetooth already off (keep off)");
            write_str(FAKE_BT, "0\n");
            unlink(FAKE_BT_RECONNECT);
        } else {
            /* 空闲到点后即使有已连接设备也断开蓝牙；记录设备以便唤醒后重连。 */
            /* Disconnect Bluetooth after idle even with connected devices; remember devices for reconnect on wake. */
            bt_save_connected_devices();
            logmsg("fake-dozed: Bluetooth off");
            run_ok("rfkill block bluetooth >/dev/null 2>&1");
            write_str(FAKE_BT, "1\n");
        }
    }
}

static void cleanup(void)
{
    unlink(FAN_OFF_MARK);
    freeze_user(0);
    restore_radios();
    profile_restore();
    wifi_ps_off();
    unlink(STATE);
    blank(0);
}

static void wake_up(void)
{
    unlink(FAN_OFF_MARK);
    freeze_user(0);
    restore_radios();
    profile_restore();
    wifi_ps_off();
    blank(0);
    unlink(STATE);
    wake_guard_ms = now_ms() + cfg.wake_input_guard_ms;
    logmsg("wake: thaw + restore");
}

static int get_session(struct session *s)
{
    char out[4096];
    char *line, *save;
    memset(s, 0, sizeof(*s));
    if (run_cmd(out, sizeof(out), "loginctl list-sessions --no-legend 2>/dev/null") < 0)
        return 0;
    for (line = strtok_r(out, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char id[32], info[1024];
        char *sp = strchr(line, ' ');
        if (!sp)
            continue;
        *sp = 0;
        snprintf(id, sizeof(id), "%s", line);
        if (run_cmd(info, sizeof(info),
                    "loginctl show-session %s -p State -p Type -p Leader -p LockedHint -p Name -p User 2>/dev/null",
                    id) < 0)
            continue;
        if (strstr(info, "State=active") && !strstr(info, "Type=unspecified")) {
            char *lp = strstr(info, "Leader=");
            char *np = strstr(info, "Name=");
            char *up = strstr(info, "User=");
            char leader[32] = "";
            char cmdline[1024] = "";
            if (lp) {
                sscanf(lp + 7, "%31s", leader);
            }
            if (np)
                sscanf(np + 5, "%63s", s->user);
            if (up)
                sscanf(up + 5, "%31s", s->uid);
            s->active = 1;
            s->locked = strstr(info, "LockedHint=yes") != NULL;
            snprintf(s->id, sizeof(s->id), "%s", id);
            if (leader[0]) {
                char path[128];
                int fd;
                snprintf(path, sizeof(path), "/proc/%s/cmdline", leader);
                fd = open(path, O_RDONLY | O_CLOEXEC);
                if (fd >= 0) {
                    ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
                    close(fd);
                    if (n > 0) {
                        ssize_t i;
                        cmdline[n] = 0;
                        for (i = 0; i < n; i++)
                            if (cmdline[i] == 0)
                                cmdline[i] = ' ';
                    }
                }
            }
            if (strstr(cmdline, "steam"))
                snprintf(s->kind, sizeof(s->kind), "steam");
            else if (strstr(cmdline, "taiji"))
                snprintf(s->kind, sizeof(s->kind), "taiji");
            else if (strstr(cmdline, "minui"))
                snprintf(s->kind, sizeof(s->kind), "minui");
            else
                snprintf(s->kind, sizeof(s->kind), "unknown");
            return 1;
        }
    }
    return 0;
}

static char *str_trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
                     e[-1] == '\r' || e[-1] == '\n'))
        *--e = 0;
    return s;
}

static int read_text_file(const char *path, char *out, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    if (!fgets(out, len, f)) {
        fclose(f);
        return 0;
    }
    fclose(f);
    str_trim(out);
    return out[0] != 0;
}

/* /proc/device-tree 的 compatible 是 NUL 分隔字符串，取第一段。 */
/* /proc/device-tree compatible is a NUL-separated string; take the first segment. */
static int read_dt_key(const char *path, char *out, size_t len)
{
    char buf[512];
    int fd, n;
    size_t i;

    if (len == 0)
        return 0;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    for (i = 0; i < (size_t)n && buf[i]; i++)
        ;
    if (i == 0 || i >= len)
        return 0;
    memcpy(out, buf, i);
    out[i] = 0;
    str_trim(out);
    return out[0] != 0;
}

static int kernel_matches(const char *want)
{
    struct utsname u;

    if (!want[0] || !strcmp(want, "*"))
        return 1;
    if (uname(&u) != 0)
        return 0;
    return !strncmp(u.release, want, strlen(want));
}

static int table_lookup_file(const char *path, const char *key,
                             char *mode, size_t len)
{
    FILE *f = fopen(path, "r");
    char line[512], cur[256] = "", kver[128] = "", kmode[32] = "";
    int in_section = 0, matched = 0;

    if (!f)
        return 0;

    while (fgets(line, sizeof(line), f)) {
        char *p = str_trim(line);

        if (!p[0] || p[0] == '#' || p[0] == ';')
            continue;

        if (p[0] == '[') {
            char *end = strchr(p + 1, ']');
            if (in_section && matched && kver[0] && kernel_matches(kver) &&
                (!strcmp(kmode, "fake") || !strcmp(kmode, "s2idle") ||
                 !strcmp(kmode, "deep"))) {
                snprintf(mode, len, "%s", kmode);
                fclose(f);
                return 1;
            }
            if (!end)
                continue;
            *end = 0;
            snprintf(cur, sizeof(cur), "%s", str_trim(p + 1));
            in_section = 1;
            matched = !strcmp(cur, key);
            kver[0] = 0;
            kmode[0] = 0;
            continue;
        }

        if (!in_section)
            continue;

        {
            char *eq = strchr(p, '=');
            char *name, *val;
            if (!eq)
                continue;
            *eq = 0;
            name = str_trim(p);
            val = str_trim(eq + 1);
            if (!strcmp(name, "kernel"))
                snprintf(kver, sizeof(kver), "%s", val);
            else if (!strcmp(name, "mode"))
                snprintf(kmode, sizeof(kmode), "%s", val);
        }
    }

    if (in_section && matched && kver[0] && kernel_matches(kver) &&
        (!strcmp(kmode, "fake") || !strcmp(kmode, "s2idle") ||
         !strcmp(kmode, "deep"))) {
        snprintf(mode, len, "%s", kmode);
        fclose(f);
        return 1;
    }

    fclose(f);
    return 0;
}

static int table_lookup_key(const char *key, char *mode, size_t len)
{
    /* /etc 优先，便于单机覆盖；再读发行版自带表。 */
    /* /etc takes priority for per-machine overrides; then read the distro-provided table. */
    if (table_lookup_file(NATIVE_TABLE_ETC, key, mode, len))
        return 1;
    return table_lookup_file(NATIVE_TABLE_SYS, key, mode, len);
}

/*
 * 机型表只决定“这台机器允许尝试哪种 native 状态”。
 * The device table only determines "which native state this machine is allowed to try".
 * 没有命中、kernel 不匹配、或写 fake，都回 fake-dozed。
 * No match, kernel mismatch, or table says fake all fall back to fake-dozed.
 */
static int table_mode(char *mode, size_t len)
{
    char key[256];

    snprintf(mode, len, "fake");
    if (read_dt_key("/proc/device-tree/compatible", key, sizeof(key)) &&
        table_lookup_key(key, mode, len))
        return 1;
    if (read_text_file("/proc/device-tree/model", key, sizeof(key)) &&
        table_lookup_key(key, mode, len))
        return 1;
    if (read_text_file("/sys/class/dmi/id/product_name", key, sizeof(key)) &&
        table_lookup_key(key, mode, len))
        return 1;
    return 0;
}

static int table_native_mode(char *mode, size_t len)
{
    if (!table_mode(mode, len))
        return 0;
    return !strcmp(mode, "s2idle") || !strcmp(mode, "deep");
}

static int native_bad(void)
{
    return cfg.native_guard && access(NATIVE_BAD, F_OK) == 0;
}

static void native_check_previous(void)
{
    if (access(NATIVE_PENDING, F_OK) != 0)
        return;
    mkdir(NATIVE_DIR, 0755);
    deep_log_write("pending-leftover: previous native attempt did not resume; guard=%d",
                   cfg.native_guard);
    if (cfg.native_guard) {
        write_str(NATIVE_BAD, "1\n");
        logmsg("native: previous attempt did not resume; forcing fake-dozed");
    } else {
        logmsg("native: previous attempt did not resume (NATIVE_GUARD=0; continue)");
    }
    unlink(NATIVE_PENDING);
}

static int mem_sleep_has(const char *mode)
{
    char buf[256];
    FILE *f = fopen(MEM_SLEEP, "r");

    if (!f)
        return 0;
    if (!fgets(buf, sizeof(buf), f)) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return strstr(buf, mode) != NULL;
}

static int mem_sleep_set(const char *mode)
{
    return write_str(MEM_SLEEP, mode);
}

static void rtc_alarm_set(int sec)
{
    if (sec > 0)
        run_ok("rtcwake -m no -s %d >/dev/null 2>&1", sec);
}

static void rtc_alarm_clear(void)
{
    run_ok("rtcwake -m disable >/dev/null 2>&1");
    write_str("/sys/class/rtc/rtc0/wakealarm", "0");
}

static int screen_off_daemon_running(void)
{
    char out[256];
    run_cmd(out, sizeof(out), "pgrep -f '^/usr/libexec/armdeck-screen-off$' 2>/dev/null");
    return out[0] != 0;
}

/*
 * Steam Game Mode 自己处理短按/长按电源键：
 * Steam Game Mode handles short/long power key presses itself:
 *   steam://shortpowerpress  -> Steam 的短按动作（默认 sleep/息屏）
 *   steam://shortpowerpress  -> Steam short-press action (default sleep/screen-off)
 *   steam://longpowerpress   -> Steam 原生电源菜单
 *   steam://longpowerpress   -> Steam native power menu
 * powerd 只负责把物理电源键转成 URI，不直接 freeze/blank，
 * powerd only converts the physical power key into a URI and does not freeze/blank directly,
 * 这样不会绕过 Steam 自己的电源策略。
 * so it does not bypass Steam's own power policy.
 */
static void steam_uri(const struct session *s, const char *what)
{
    char home[128], rt[256], steam[512], cmd[2048];

    if (!s || !s->user[0] || !s->uid[0])
        return;

    snprintf(home, sizeof(home), "/home/%s", s->user);
    snprintf(rt, sizeof(rt), "%s/.local/share/Steam/steamrtarm64", home);
    snprintf(steam, sizeof(steam), "%s/steam", rt);
    if (access(steam, X_OK) != 0) {
        snprintf(steam, sizeof(steam), "/usr/bin/steam");
        if (access(steam, X_OK) != 0) {
            logmsg("steam: binary not found for %s", s->user);
            return;
        }
    }

    snprintf(cmd, sizeof(cmd),
             "timeout 2 runuser -u %s -- env HOME=%s XDG_RUNTIME_DIR=/run/user/%s "
             "LD_LIBRARY_PATH=%s %s -ifrunning 'steam://%s' >/dev/null 2>&1",
             s->user, home, s->uid, rt, steam, what);
    logmsg("steam: %s", what);
    run_ok("%s", cmd);
}

static int evdev_has_key_power(int fd)
{
    unsigned long bits[96 / sizeof(unsigned long)] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0)
        return 0;
    return (bits[KEY_POWER / (8 * sizeof(unsigned long))] &
            (1UL << (KEY_POWER % (8 * sizeof(unsigned long))))) != 0;
}

static int open_power_devices(int *fds, int max)
{
    glob_t g;
    size_t i;
    int count = 0;
    memset(&g, 0, sizeof(g));
    if (glob("/dev/input/event*", 0, NULL, &g) != 0)
        return 0;
    for (i = 0; i < g.gl_pathc && count < max; i++) {
        int fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (evdev_has_key_power(fd))
            fds[count++] = fd;
        else
            close(fd);
    }
    globfree(&g);
    return count;
}

/* 增量重扫：保留仍然有效的旧 fd（避免关闭 fd 丢掉已排队的电源键事件），
 * Incremental rescan: keep old fds that are still valid (to avoid closing a fd and losing queued power key events),
 * 只移除失效节点并补充新增的 KEY_POWER 设备。
 * only remove invalid nodes and add newly appeared KEY_POWER devices. */
static int rescan_power_devices(int *fds, int count, int max)
{
    int out[MAX_DEVS];
    dev_t seen[MAX_DEVS];
    int n = 0, ns = 0;
    glob_t g;
    size_t i;

    for (int k = 0; k < count && k < max; k++) {
        struct stat st;
        int dup = 0;
        if (fds[k] < 0)
            continue;
        if (fstat(fds[k], &st) != 0) {
            close(fds[k]);
            continue;
        }
        for (int j = 0; j < ns; j++)
            if (seen[j] == st.st_rdev)
                dup = 1;
        if (dup) {
            close(fds[k]);
            continue;
        }
        out[n++] = fds[k];
        seen[ns++] = st.st_rdev;
    }

    memset(&g, 0, sizeof(g));
    if (glob("/dev/input/event*", 0, NULL, &g) == 0) {
        for (i = 0; i < g.gl_pathc && n < max; i++) {
            struct stat st;
            int dup = 0, fd;
            if (stat(g.gl_pathv[i], &st) != 0)
                continue;
            for (int j = 0; j < ns; j++)
                if (seen[j] == st.st_rdev)
                    dup = 1;
            if (dup)
                continue;
            fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0)
                continue;
            if (!evdev_has_key_power(fd)) {
                close(fd);
                continue;
            }
            out[n++] = fd;
            seen[ns++] = st.st_rdev;
        }
        globfree(&g);
    }
    for (int k = 0; k < n; k++)
        fds[k] = out[k];
    return n;
}

static void close_power_devices(int *fds, int count)
{
    for (int i = 0; i < count; i++) {
        if (fds[i] >= 0)
            close(fds[i]);
        fds[i] = -1;
    }
}

static int have_invalid_power_fd(int *fds, int count)
{
    for (int i = 0; i < count; i++)
        if (fds[i] < 0)
            return 1;
    return 0;
}

static int read_power_events(int *fds, int count, int *val, int timeout_ms)
{
    struct pollfd pfd[MAX_DEVS];
    int i, rc;
    for (i = 0; i < count; i++) {
        pfd[i].fd = fds[i];
        pfd[i].events = POLLIN;
        pfd[i].revents = 0;
    }
    rc = poll(pfd, count, timeout_ms);
    if (rc <= 0)
        return 0;
    for (i = 0; i < count; i++) {
        struct input_event ev[32];
        ssize_t n;
        if (fds[i] < 0)
            continue;
        /* InputPlumber target 切换时临时输入节点（如 InputPlumber Keyboard）
         * Temporary input nodes (e.g. InputPlumber Keyboard) can be deleted when the InputPlumber target switches;
         * 会被删除；旧 evdev fd 会一直以 POLLERR/POLLNVAL 就绪，必须关闭
         * the old evdev fd stays ready with POLLERR/POLLNVAL, so it must be closed
         * 并交给主循环重扫，否则 poll 立刻返回会导致 100% CPU 忙循环。
         * and handed to the main loop for rescan; otherwise poll returns immediately and causes a 100% CPU busy loop. */
        if (pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            close(fds[i]);
            fds[i] = -1;
            continue;
        }
        if (!(pfd[i].revents & POLLIN))
            continue;
        n = read(fds[i], ev, sizeof(ev));
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
                continue;
            close(fds[i]);
            fds[i] = -1;
            continue;
        }
        for (size_t k = 0; k < (size_t)n / sizeof(ev[0]); k++) {
            if (ev[k].type == EV_KEY && ev[k].code == KEY_POWER) {
                *val = ev[k].value;
                return 1;
            }
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * 锁屏状态机 / Taiji 待机锁屏
 * Lock-screen state machine / Taiji standby lock screen
 * ------------------------------------------------------------------------- */
struct lock_state {
    int locked;
    uint32_t epoch;
    uint32_t last_epoch;
    uint32_t about_epoch;
    char mode[16];
    int wake_only_power;
    char phase[16];
    char ack[16];
    int awake;
    long updated_ms;
    long ack_deadline_ms;
    int ack_file_written;
    int sleep_reason;
};

static struct lock_state lockst = {
    .locked = 0,
    .epoch = 0,
    .last_epoch = 0,
    .about_epoch = 0,
    .mode = "press3",
    .wake_only_power = 1,
    .phase = "idle",
    .ack = "none",
    .awake = 1,
};
static GMutex lock_mu;
static GDBusConnection *dbus_conn;
static GMainLoop *dbus_loop;
static GThread *dbus_thread;
static GDBusNodeInfo *dbus_node_info;
static volatile int dbus_name_done;

static void lock_state_write_locked(void)
{
    char path[256], tmp[320];
    char buf[1024];
    int fd, n;

    mkdir(RUNDIR, 0775);
    lockst.updated_ms = now_ms();
    n = snprintf(buf, sizeof(buf),
                 "locked=%d\n"
                 "epoch=%u\n"
                 "last_epoch=%u\n"
                 "mode=%s\n"
                 "wake_only_power=%d\n"
                 "phase=%s\n"
                 "ack=%s\n"
                 "awake=%d\n"
                 "updated_ms=%ld\n",
                 lockst.locked ? 1 : 0, lockst.locked ? lockst.epoch : 0,
                 lockst.last_epoch, lockst.mode, lockst.wake_only_power,
                 lockst.phase, lockst.ack, lockst.awake ? 1 : 0,
                 lockst.updated_ms);
    snprintf(path, sizeof(path), "%s", LOCK_STATE);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", LOCK_STATE, (int)getpid());
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        logmsg("lock-state: cannot write %s: %s", tmp, strerror(errno));
        return;
    }
    if (write(fd, buf, (size_t)n) != n)
        logmsg("lock-state: short write: %s", strerror(errno));
    close(fd);
    chmod(tmp, 0644);
    if (rename(tmp, path) != 0) {
        logmsg("lock-state: rename failed: %s", strerror(errno));
        unlink(tmp);
    }
}

static void lock_state_load(void)
{
    FILE *f = fopen(LOCK_STATE, "r");
    char line[256];

    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        char *v;
        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (!strcmp(line, "locked"))
            lockst.locked = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "epoch"))
            lockst.epoch = (uint32_t)strtoul(v, NULL, 10);
        else if (!strcmp(line, "last_epoch")) {
            uint32_t le = (uint32_t)strtoul(v, NULL, 10);
            if (le > lockst.last_epoch)
                lockst.last_epoch = le;
        }
        else if (!strcmp(line, "mode")) {
            if (!strcmp(v, "press3") || !strcmp(v, "off"))
                snprintf(lockst.mode, sizeof(lockst.mode), "%s", v);
        }
        else if (!strcmp(line, "wake_only_power"))
            lockst.wake_only_power = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "phase")) {
            if (!strcmp(v, "idle") || !strcmp(v, "locking") ||
                !strcmp(v, "locked") || !strcmp(v, "blanked") ||
                !strcmp(v, "sleeping") || !strcmp(v, "resuming") ||
                !strcmp(v, "unlocked"))
                snprintf(lockst.phase, sizeof(lockst.phase), "%s", v);
        }
        else if (!strcmp(line, "ack")) {
            if (!strcmp(v, "ok") || !strcmp(v, "timeout") || !strcmp(v, "none"))
                snprintf(lockst.ack, sizeof(lockst.ack), "%s", v);
        }
        else if (!strcmp(line, "awake"))
            lockst.awake = atoi(v) ? 1 : 0;
    }
    fclose(f);
    if (!lockst.locked) {
        lockst.epoch = 0;
        if (!strcmp(lockst.phase, "blanked") ||
            !strcmp(lockst.phase, "sleeping") ||
            !strcmp(lockst.phase, "resuming"))
            snprintf(lockst.phase, sizeof(lockst.phase), "unlocked");
    } else if (lockst.epoch == 0) {
        lockst.locked = 0;
        snprintf(lockst.phase, sizeof(lockst.phase), "idle");
    } else if (lockst.epoch > lockst.last_epoch) {
        lockst.last_epoch = lockst.epoch;
    }
    lockst.ack_deadline_ms = 0;
    lockst.ack_file_written = 0;
    lockst.sleep_reason = 0;
}

static const char *lock_mode_value(void)
{
    if (!strcmp(cfg.lock_mode, "off"))
        return "off";
    return "press3";
}

/* persist=0 用于 CLI/sleep 只读加载，避免覆盖 daemon 正在维护的状态文件。 */
/* persist=0 is used for CLI/sleep read-only loading to avoid overwriting the state file maintained by the daemon. */
static void lock_state_init(int persist)
{
    g_mutex_init(&lock_mu);
    memset(&lockst, 0, sizeof(lockst));
    lockst.locked = 0;
    lockst.epoch = 0;
    lockst.last_epoch = 0;
    lockst.about_epoch = 0;
    snprintf(lockst.mode, sizeof(lockst.mode), "%s", lock_mode_value());
    lockst.wake_only_power = cfg.wake_only_power ? 1 : 0;
    snprintf(lockst.phase, sizeof(lockst.phase), "idle");
    snprintf(lockst.ack, sizeof(lockst.ack), "none");
    lockst.awake = 1;
    lock_state_load();
    snprintf(lockst.mode, sizeof(lockst.mode), "%s", lock_mode_value());
    lockst.wake_only_power = cfg.wake_only_power ? 1 : 0;
    if (!lockst.locked) {
        lockst.epoch = 0;
        if (!strcmp(lockst.phase, "idle") ||
            !strcmp(lockst.phase, "blanked") ||
            !strcmp(lockst.phase, "sleeping") ||
            !strcmp(lockst.phase, "resuming") ||
            !strcmp(lockst.phase, "locked") ||
            !strcmp(lockst.phase, "locking"))
            snprintf(lockst.phase, sizeof(lockst.phase), "idle");
    }
    if (lockst.locked) {
        if (!strcmp(lockst.phase, "blanked") ||
            !strcmp(lockst.phase, "sleeping") ||
            !strcmp(lockst.phase, "resuming"))
            lockst.awake = 0;
    }
    if (persist)
        lock_state_write_locked();
}

/* 写 /run/user/1000/taiji/lock_request（原子 rename，确保 armdeck 可读/删除） */
/* Write /run/user/1000/taiji/lock_request (atomic rename, ensuring armdeck can read/delete it) */
static int lock_write_request_file(const char *msg)
{
    char tmp[320], path[256];
    struct passwd *pw;
    uid_t uid = 1000;
    gid_t gid = 1000;
    int fd;

    pw = getpwnam("armdeck");
    if (pw) {
        uid = pw->pw_uid;
        gid = pw->pw_gid;
    }
    if (mkdir(LOCK_REQUEST_DIR, 0700) != 0 && errno != EEXIST)
        return -1;
    {
        struct stat st;
        if (stat(LOCK_REQUEST_DIR, &st) == 0 &&
            (st.st_uid != uid || st.st_gid != gid)) {
            (void)chown(LOCK_REQUEST_DIR, uid, gid);
        }
    }
    snprintf(tmp, sizeof(tmp), "%s/.lock_request.tmp.%d",
             LOCK_REQUEST_DIR, (int)getpid());
    snprintf(path, sizeof(path), "%s", LOCK_REQUEST_FILE);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    if (write(fd, msg, strlen(msg)) != (ssize_t)strlen(msg)) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    close(fd);
    (void)chmod(tmp, 0644);
    (void)chown(tmp, uid, gid);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void lock_emit_signal(const char *name, GVariant *params)
{
    GError *err = NULL;
    if (!dbus_conn) {
        if (params)
            g_variant_unref(g_variant_ref_sink(params));
        return;
    }
    if (!g_dbus_connection_emit_signal(dbus_conn, NULL, DBUS_PATH, DBUS_IFACE,
                                       name, params, &err)) {
        logmsg("dbus: emit %s failed: %s", name,
               err ? err->message : "unknown");
    }
    if (err)
        g_error_free(err);
}

static uint32_t lock_request_new(const char *reason, int write_file)
{
    uint32_t epoch;
    const char *why = (reason && reason[0]) ? reason : "unknown";

    g_mutex_lock(&lock_mu);
    lockst.last_epoch++;
    if (lockst.last_epoch == 0)
        lockst.last_epoch = 1;
    epoch = lockst.last_epoch;
    lockst.locked = 1;
    lockst.epoch = epoch;
    lockst.about_epoch = 0;
    snprintf(lockst.mode, sizeof(lockst.mode), "%s", lock_mode_value());
    lockst.wake_only_power = cfg.wake_only_power ? 1 : 0;
    snprintf(lockst.phase, sizeof(lockst.phase), "locking");
    snprintf(lockst.ack, sizeof(lockst.ack), "none");
    lockst.awake = 1;
    lockst.ack_deadline_ms = now_ms() + cfg.ack_timeout_ms;
    lockst.ack_file_written = 0;
    lockst.sleep_reason = !strcmp(why, "sleep");
    lock_state_write_locked();
    lock_emit_signal("LockRequested", g_variant_new("(us)", epoch, why));
    g_mutex_unlock(&lock_mu);

    if (write_file) {
        if (lock_write_request_file("lock") != 0) {
            logmsg("lock request epoch=%u: cannot write %s", epoch,
                   LOCK_REQUEST_FILE);
        } else {
            g_mutex_lock(&lock_mu);
            if (lockst.locked && lockst.epoch == epoch)
                lockst.ack_file_written = 1;
            g_mutex_unlock(&lock_mu);
        }
    }
    logmsg("lock request epoch=%u reason=%s", epoch, why);
    return epoch;
}

static void lock_emit_about_to_sleep_locked(uint32_t epoch);

/* 调用方需持有 lock_mu */
/* Caller must hold lock_mu */
static void lock_poll_ack_locked(long now, int log_it)
{
    if (!lockst.locked || strcmp(lockst.phase, "locking") != 0)
        return;
    if (strcmp(lockst.ack, "none") != 0) {
        snprintf(lockst.phase, sizeof(lockst.phase), "locked");
        lock_state_write_locked();
        return;
    }
    if (lockst.ack_file_written &&
        access(LOCK_REQUEST_FILE, F_OK) != 0) {
        snprintf(lockst.ack, sizeof(lockst.ack), "ok");
        snprintf(lockst.phase, sizeof(lockst.phase), "locked");
        /* 显式 sleep（reason=sleep）在 ack 后、真正 DPMS off 前先发信号。 */
        /* For explicit sleep (reason=sleep), emit the signal after ack and before the actual DPMS off. */
        if (lockst.sleep_reason)
            lock_emit_about_to_sleep_locked(lockst.epoch);
        lock_state_write_locked();
        if (log_it)
            logmsg("ack epoch=%u ok (file)", lockst.epoch);
        return;
    }
    if (lockst.ack_deadline_ms > 0 && now >= lockst.ack_deadline_ms) {
        snprintf(lockst.ack, sizeof(lockst.ack), "timeout");
        snprintf(lockst.phase, sizeof(lockst.phase), "locked");
        if (lockst.sleep_reason)
            lock_emit_about_to_sleep_locked(lockst.epoch);
        lock_state_write_locked();
        if (log_it)
            logmsg("ack epoch=%u timeout", lockst.epoch);
    }
}

static void lock_poll_pending_ack(void)
{
    g_mutex_lock(&lock_mu);
    lock_poll_ack_locked(now_ms(), 1);
    g_mutex_unlock(&lock_mu);
}

/* 等待 AckLock(epoch) 或 lock_request 文件被 Taiji 消费，最多 timeout_ms。
 * Wait for AckLock(epoch) or for the lock_request file to be consumed by Taiji, up to timeout_ms.
 * 返回 1=已锁且流程继续，0=期间被解锁/被新 epoch 覆盖。
 * Returns 1=locked and flow continues, 0=unlocked or overwritten by a new epoch in the meantime. */
static int lock_wait_ack(uint32_t epoch, int timeout_ms)
{
    long deadline = now_ms() + timeout_ms;
    int ok = 1;

    for (;;) {
        long now = now_ms();
        g_mutex_lock(&lock_mu);
        if (!lockst.locked || lockst.epoch != epoch) {
            g_mutex_unlock(&lock_mu);
            return 0;
        }
        lock_poll_ack_locked(now, 1);
        if (strcmp(lockst.ack, "none") != 0) {
            g_mutex_unlock(&lock_mu);
            break;
        }
        if (now >= deadline) {
            snprintf(lockst.ack, sizeof(lockst.ack), "timeout");
            snprintf(lockst.phase, sizeof(lockst.phase), "locked");
            lock_state_write_locked();
            logmsg("ack epoch=%u timeout", epoch);
            g_mutex_unlock(&lock_mu);
            break;
        }
        g_mutex_unlock(&lock_mu);
        usleep(10000);
    }
    g_mutex_lock(&lock_mu);
    if (!lockst.locked || lockst.epoch != epoch)
        ok = 0;
    g_mutex_unlock(&lock_mu);
    return ok;
}

/* D-Bus AckLock：返回 0 成功，非 0 拒绝（stale/unlocked） */
/* D-Bus AckLock: returns 0 on success, non-zero for rejection (stale/unlocked) */
static int lock_ack_epoch(uint32_t epoch)
{
    int rc = 0;

    g_mutex_lock(&lock_mu);
    if (!lockst.locked || lockst.epoch == 0 || epoch != lockst.epoch) {
        logmsg("ack epoch=%u rejected stale (current=%u locked=%d)",
               epoch, lockst.epoch, lockst.locked);
        rc = 1;
    } else if (!strcmp(lockst.ack, "ok")) {
        logmsg("ack epoch=%u ok (idempotent)", epoch);
        if (strcmp(lockst.phase, "locking") == 0) {
            snprintf(lockst.phase, sizeof(lockst.phase), "locked");
            lock_state_write_locked();
        }
    } else {
        snprintf(lockst.ack, sizeof(lockst.ack), "ok");
        if (strcmp(lockst.phase, "locking") == 0)
            snprintf(lockst.phase, sizeof(lockst.phase), "locked");
        if (lockst.sleep_reason)
            lock_emit_about_to_sleep_locked(lockst.epoch);
        lock_state_write_locked();
        logmsg("ack epoch=%u ok", epoch);
    }
    g_mutex_unlock(&lock_mu);
    return rc;
}

/* D-Bus UnlockByGesture：返回 0 成功，1=stale/未锁，2=count 错误 */
/* D-Bus UnlockByGesture: returns 0 on success, 1=stale/unlocked, 2=bad count */
static int lock_unlock_gesture(uint32_t epoch, uint32_t count)
{
    int rc = 0;
    uint32_t old_epoch = 0;

    g_mutex_lock(&lock_mu);
    if (count != 3) {
        logmsg("unlock gesture epoch=%u count=%u rejected (need count=3)",
               epoch, count);
        rc = 2;
    } else if (!lockst.locked) {
        if (epoch != 0) {
            logmsg("unlock gesture epoch=%u rejected stale (unlocked)",
                   epoch);
            rc = 1;
        } else {
            old_epoch = 0;
            snprintf(lockst.phase, sizeof(lockst.phase), "unlocked");
            lockst.awake = 1;
            lock_state_write_locked();
            logmsg("unlock gesture epoch=0 count=3 (already unlocked)");
        }
    } else if (lockst.epoch == 0 || epoch != lockst.epoch) {
        logmsg("unlock gesture epoch=%u rejected stale (current=%u)",
               epoch, lockst.epoch);
        rc = 1;
    } else {
        old_epoch = lockst.epoch;
        lockst.locked = 0;
        lockst.epoch = 0;
        lockst.about_epoch = 0;
        lockst.sleep_reason = 0;
        snprintf(lockst.phase, sizeof(lockst.phase), "unlocked");
        snprintf(lockst.ack, sizeof(lockst.ack), "none");
        lockst.awake = 1;
        lock_state_write_locked();
        lock_emit_signal("Unlocked", g_variant_new("(u)", old_epoch));
        logmsg("unlock gesture epoch=%u count=3", old_epoch);
    }
    g_mutex_unlock(&lock_mu);
    if (rc == 0 && old_epoch > 0)
        unlink(LOCK_REQUEST_FILE);
    return rc;
}

static void lock_debug_unlock(void)
{
    uint32_t epoch = 0;
    g_mutex_lock(&lock_mu);
    epoch = lockst.locked ? lockst.epoch : 0;
    g_mutex_unlock(&lock_mu);
    (void)lock_unlock_gesture(epoch, 3);
}

/* 调用方需持有 lock_mu */
/* Caller must hold lock_mu */
static void lock_emit_about_to_sleep_locked(uint32_t epoch)
{
    if (lockst.locked && lockst.epoch == epoch &&
        lockst.about_epoch != epoch) {
        lockst.about_epoch = epoch;
        lock_emit_signal("AboutToSleep", g_variant_new("(u)", epoch));
        logmsg("about-to-sleep epoch=%u", epoch);
    }
}

static void lock_emit_about_to_sleep(uint32_t epoch)
{
    g_mutex_lock(&lock_mu);
    int changed = lockst.locked && lockst.epoch == epoch &&
                  lockst.about_epoch != epoch;
    lock_emit_about_to_sleep_locked(epoch);
    if (changed)
        lock_state_write_locked();
    g_mutex_unlock(&lock_mu);
}

static void lock_mark_blanked(uint32_t epoch, const char *phase,
                              const char *what)
{
    g_mutex_lock(&lock_mu);
    if (lockst.locked && lockst.epoch == epoch) {
        int changed = strcmp(lockst.phase, phase) != 0 || lockst.awake != 0;
        if (changed) {
            snprintf(lockst.phase, sizeof(lockst.phase), "%s", phase);
            lockst.awake = 0;
            lock_state_write_locked();
            logmsg("%s epoch=%u locked=1", what, epoch);
        }
    }
    g_mutex_unlock(&lock_mu);
}

static void lock_mark_sleeping(uint32_t epoch)
{
    g_mutex_lock(&lock_mu);
    if (lockst.locked && lockst.epoch == epoch) {
        if (strcmp(lockst.phase, "sleeping") != 0) {
            snprintf(lockst.phase, sizeof(lockst.phase), "sleeping");
            lockst.awake = 0;
            lock_state_write_locked();
            logmsg("sleeping epoch=%u locked=1", epoch);
        }
    }
    g_mutex_unlock(&lock_mu);
}

static void lock_handle_resume(const char *why)
{
    int locked = 0;
    uint32_t epoch = 0;

    g_mutex_lock(&lock_mu);
    if (lockst.locked && lockst.epoch != 0) {
        locked = 1;
        epoch = lockst.epoch;
        snprintf(lockst.phase, sizeof(lockst.phase), "resuming");
        lockst.awake = 1;
        lock_state_write_locked();
        (void)lock_write_request_file("wake");
        lock_emit_signal("Resumed", g_variant_new("(u)", epoch));
        snprintf(lockst.phase, sizeof(lockst.phase), "locked");
        lock_state_write_locked();
        logmsg("resume epoch=%u locked=1 (%s)", epoch,
               (why && why[0]) ? why : "wake");
    }
    g_mutex_unlock(&lock_mu);
    (void)locked;
}

static uint32_t lock_current_epoch(void)
{
    uint32_t epoch;
    g_mutex_lock(&lock_mu);
    epoch = lockst.locked ? lockst.epoch : 0;
    g_mutex_unlock(&lock_mu);
    return epoch;
}

static int lock_is_locked(void)
{
    int locked;
    g_mutex_lock(&lock_mu);
    locked = lockst.locked;
    g_mutex_unlock(&lock_mu);
    return locked;
}

static int lock_phase_asleep(void)
{
    int asleep;
    g_mutex_lock(&lock_mu);
    asleep = lockst.locked && lockst.epoch != 0 &&
             (!strcmp(lockst.phase, "blanked") ||
              !strcmp(lockst.phase, "sleeping"));
    g_mutex_unlock(&lock_mu);
    return asleep;
}

/* -------------------------------------------------------------------------
 * D-Bus org.armdeck.Power1.Lock1（系统总线）
 * D-Bus org.armdeck.Power1.Lock1 (system bus)
 * ------------------------------------------------------------------------- */
static const char lock_introspection_xml[] =
    "<node>"
    "  <interface name='" DBUS_IFACE "'>"
    "    <property name='Locked' type='b' access='read'/>"
    "    <property name='Epoch' type='u' access='read'/>"
    "    <property name='Mode' type='s' access='read'/>"
    "    <property name='WakeOnlyPower' type='b' access='read'/>"
    "    <property name='Phase' type='s' access='read'/>"
    "    <property name='Awake' type='b' access='read'/>"
    "    <method name='Lock'>"
    "      <arg type='s' direction='in' name='reason'/>"
    "      <arg type='u' direction='out' name='epoch'/>"
    "    </method>"
    "    <method name='AckLock'>"
    "      <arg type='u' direction='in' name='epoch'/>"
    "    </method>"
    "    <method name='UnlockByGesture'>"
    "      <arg type='u' direction='in' name='epoch'/>"
    "      <arg type='u' direction='in' name='count'/>"
    "    </method>"
    "    <method name='GetState'>"
    "      <arg type='b' direction='out' name='locked'/>"
    "      <arg type='u' direction='out' name='epoch'/>"
    "      <arg type='s' direction='out' name='mode'/>"
    "      <arg type='s' direction='out' name='phase'/>"
    "      <arg type='b' direction='out' name='awake'/>"
    "      <arg type='s' direction='out' name='ack'/>"
    "    </method>"
    "    <signal name='LockRequested'>"
    "      <arg type='u' direction='out' name='epoch'/>"
    "      <arg type='s' direction='out' name='reason'/>"
    "    </signal>"
    "    <signal name='Resumed'>"
    "      <arg type='u' direction='out' name='epoch'/></signal>"
    "    <signal name='AboutToSleep'>"
    "      <arg type='u' direction='out' name='epoch'/></signal>"
    "    <signal name='Unlocked'>"
    "      <arg type='u' direction='out' name='epoch'/></signal>"
    "  </interface>"
    "</node>";

static void on_method_call(GDBusConnection *conn, const gchar *sender,
                           const gchar *object_path,
                           const gchar *interface_name,
                           const gchar *method_name, GVariant *parameters,
                           GDBusMethodInvocation *invocation,
                           gpointer user_data)
{
    (void)conn; (void)sender; (void)object_path; (void)interface_name;
    (void)user_data;

    if (!strcmp(method_name, "Lock")) {
        const char *reason = "";
        uint32_t epoch;
        g_variant_get(parameters, "(&s)", &reason);
        epoch = lock_request_new(reason, 1);
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(u)", epoch));
        return;
    }
    if (!strcmp(method_name, "AckLock")) {
        uint32_t epoch = 0;
        g_variant_get(parameters, "(u)", &epoch);
        if (lock_ack_epoch(epoch) != 0)
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.armdeck.Power1.Error.StaleEpoch",
                "stale or unlocked epoch");
        else
            g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    if (!strcmp(method_name, "UnlockByGesture")) {
        uint32_t epoch = 0, count = 0;
        int rc;
        g_variant_get(parameters, "(uu)", &epoch, &count);
        rc = lock_unlock_gesture(epoch, count);
        if (rc == 1)
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.armdeck.Power1.Error.StaleEpoch",
                "stale epoch");
        else if (rc == 2)
            g_dbus_method_invocation_return_dbus_error(
                invocation, "org.armdeck.Power1.Error.InvalidCount",
                "gesture count must be 3");
        else
            g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    if (!strcmp(method_name, "GetState")) {
        gboolean locked;
        uint32_t epoch;
        gboolean awake;
        char mode[16], phase[16], ack[16];

        g_mutex_lock(&lock_mu);
        locked = lockst.locked ? TRUE : FALSE;
        epoch = lockst.locked ? lockst.epoch : 0;
        snprintf(mode, sizeof(mode), "%s", lockst.mode);
        snprintf(phase, sizeof(phase), "%s", lockst.phase);
        awake = lockst.awake ? TRUE : FALSE;
        snprintf(ack, sizeof(ack), "%s", lockst.ack);
        g_mutex_unlock(&lock_mu);
        g_dbus_method_invocation_return_value(
            invocation,
            g_variant_new("(bussbs)", locked, epoch, mode, phase, awake, ack));
        return;
    }
    g_dbus_method_invocation_return_dbus_error(
        invocation, "org.freedesktop.DBus.Error.UnknownMethod",
        "unknown method");
}

static GVariant *on_get_property(GDBusConnection *conn, const gchar *sender,
                                 const gchar *object_path,
                                 const gchar *interface_name,
                                 const gchar *property_name, GError **error,
                                 gpointer user_data)
{
    GVariant *v = NULL;

    (void)conn; (void)sender; (void)object_path; (void)interface_name;
    (void)user_data;
    g_mutex_lock(&lock_mu);
    if (!strcmp(property_name, "Locked"))
        v = g_variant_ref_sink(g_variant_new_boolean(lockst.locked ? TRUE : FALSE));
    else if (!strcmp(property_name, "Epoch"))
        v = g_variant_ref_sink(g_variant_new_uint32(lockst.locked ? lockst.epoch : 0));
    else if (!strcmp(property_name, "Mode"))
        v = g_variant_ref_sink(g_variant_new_string(lockst.mode));
    else if (!strcmp(property_name, "WakeOnlyPower"))
        v = g_variant_ref_sink(g_variant_new_boolean(lockst.wake_only_power ? TRUE : FALSE));
    else if (!strcmp(property_name, "Phase"))
        v = g_variant_ref_sink(g_variant_new_string(lockst.phase));
    else if (!strcmp(property_name, "Awake"))
        v = g_variant_ref_sink(g_variant_new_boolean(lockst.awake ? TRUE : FALSE));
    g_mutex_unlock(&lock_mu);
    if (!v)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Unknown property %s", property_name);
    return v;
}

static gboolean on_set_property(GDBusConnection *conn, const gchar *sender,
                                const gchar *object_path,
                                const gchar *interface_name,
                                const gchar *property_name, GVariant *value,
                                GError **error, gpointer user_data)
{
    (void)conn; (void)sender; (void)object_path; (void)interface_name;
    (void)property_name; (void)value; (void)user_data;
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                "Lock1 properties are read-only");
    return FALSE;
}

static const GDBusInterfaceVTable lock_vtable = {
    .method_call = on_method_call,
    .get_property = on_get_property,
    .set_property = on_set_property,
};

static void on_name_acquired(GDBusConnection *conn, const gchar *name,
                             gpointer user_data)
{
    (void)conn; (void)user_data;
    dbus_name_done = 1;
    logmsg("dbus: %s acquired", name);
}

static void on_name_lost(GDBusConnection *conn, const gchar *name,
                         gpointer user_data)
{
    (void)conn; (void)user_data;
    dbus_name_done = 1;
    logmsg("dbus: %s lost/unavailable", name);
}

static gpointer dbus_thread_main(gpointer data)
{
    GError *err = NULL;
    GDBusConnection *conn;
    guint reg_id;

    (void)data;
    conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!conn) {
        logmsg("dbus: cannot connect system bus: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        return NULL;
    }
    dbus_node_info = g_dbus_node_info_new_for_xml(lock_introspection_xml, &err);
    if (!dbus_node_info) {
        logmsg("dbus: introspection parse failed: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        g_object_unref(conn);
        return NULL;
    }
    reg_id = g_dbus_connection_register_object(
        conn, DBUS_PATH, dbus_node_info->interfaces[0], &lock_vtable,
        NULL, NULL, &err);
    if (reg_id == 0) {
        logmsg("dbus: register object failed: %s",
               err ? err->message : "unknown");
        if (err)
            g_error_free(err);
        g_dbus_node_info_unref(dbus_node_info);
        dbus_node_info = NULL;
        g_object_unref(conn);
        return NULL;
    }
    g_bus_own_name_on_connection(conn, DBUS_NAME,
                                 G_BUS_NAME_OWNER_FLAGS_NONE,
                                 on_name_acquired, on_name_lost,
                                 NULL, NULL);
    g_mutex_lock(&lock_mu);
    dbus_conn = conn;
    g_mutex_unlock(&lock_mu);
    dbus_loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(dbus_loop);
    g_mutex_lock(&lock_mu);
    dbus_conn = NULL;
    g_mutex_unlock(&lock_mu);
    g_main_context_unref(g_main_loop_get_context(dbus_loop));
    g_main_loop_unref(dbus_loop);
    dbus_loop = NULL;
    g_dbus_connection_unregister_object(conn, reg_id);
    if (dbus_node_info) {
        g_dbus_node_info_unref(dbus_node_info);
        dbus_node_info = NULL;
    }
    g_object_unref(conn);
    return NULL;
}

static void lock_dbus_start(void)
{
    if (dbus_thread)
        return;
    dbus_name_done = 0;
    dbus_thread = g_thread_new("armdeck-powerd-dbus", dbus_thread_main, NULL);
}

/* 等系统总线连接和 BusName 就绪（最多 1s），保证早期信号有正确 sender。 */
/* Wait for the system bus connection and BusName to be ready (up to 1s), ensuring early signals have the correct sender. */
static void lock_dbus_wait_ready(void)
{
    for (int i = 0; i < 20; i++) {
        int conn_ok;
        g_mutex_lock(&lock_mu);
        conn_ok = dbus_conn != NULL;
        g_mutex_unlock(&lock_mu);
        if (conn_ok && dbus_name_done)
            return;
        usleep(50000);
    }
}

/* CLI 侧同步调用 D-Bus；成功返回 0，reply 由调用方 unref */
/* Synchronous D-Bus call on the CLI side; returns 0 on success, caller must unref reply */
static int cli_dbus_call(const char *method, GVariant *params,
                         GVariant **reply)
{
    GError *err = NULL;
    GDBusConnection *conn;
    GVariant *res;

    if (params)
        params = g_variant_ref_sink(params);
    conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!conn) {
        if (err) {
            logmsg("dbus: %s", err->message);
            g_error_free(err);
        }
        if (params)
            g_variant_unref(params);
        return -1;
    }
    res = g_dbus_connection_call_sync(
        conn, DBUS_NAME, DBUS_PATH, DBUS_IFACE, method, params, NULL,
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &err);
    g_object_unref(conn);
    if (params)
        g_variant_unref(params);
    if (!res) {
        if (err) {
            logmsg("dbus: %s failed: %s", method, err->message);
            g_error_free(err);
        }
        return -1;
    }
    if (reply)
        *reply = res;
    else
        g_variant_unref(res);
    return 0;
}

static void daemon_loop(void)
{
    int fds[MAX_DEVS], count;
    long power_down = 0, long_fired = 0;
    int fake_active = 0, fake_deep = 0;
    long off_since = 0, last_activity = 0, last_sess = 0, last_usb = 0;
    long last_act_log = 0;
    int auto_suspend_sent = 0;
    int auto_suspend_started = 0;
    long auto_suspend_at = 0, auto_retry_after = 0;
    int rtc_irq_base = -1;
    struct net_activity net_act;
    struct session sess;
    int have_sess = 0;
    int native_pending_seen = 0;
    long last_scan = 0;
    int boot_lock_done = 0;
    int press_woke = 0;
    int explicit_sleep_seen = 0;

    net_activity_init(&net_act);
    mkdir(RUNDIR, 0775);
    cleanup();
    lock_dbus_start();
    lock_dbus_wait_ready();
    count = open_power_devices(fds, MAX_DEVS);
    g_power_fds = fds;
    g_power_fd_count = count;
    last_scan = now_ms();
    (void)last_scan;
    logmsg("started: backend=%s", cfg.backend);

    while (!stop) {
        long now = now_ms();
        int val, off, steam;

        if (fake_active && !net_act.started)
            net_activity_start(&net_act);
        else if (!fake_active && net_act.started)
            net_activity_stop(&net_act);

        if (wifi_reassert_pending && now >= wifi_reassert_at) {
            wifi_reassert_pending = 0;
            logmsg("fake-dozed: reassert WiFi on after wake");
            run_ok("nmcli radio wifi on >/dev/null 2>&1");
            run_ok("rfkill unblock wlan >/dev/null 2>&1");
        }

        lock_poll_pending_ack();
        if (access(WAKE_REQUEST, F_OK) == 0) {
            unlink(WAKE_REQUEST);
            wake_up();
            lock_handle_resume("cli-wake");
            fake_active = 0;
            fake_deep = 0;
            auto_suspend_sent = 0;
            auto_suspend_started = 0;
            auto_suspend_at = 0;
            auto_retry_after = 0;
            off_since = 0;
            last_activity = 0;
        }
        /* 输入节点可能被 InputPlumber 目标切换删除/重建；发现失效 fd 立即
         * Input nodes may be deleted/recreated by InputPlumber target switching; on finding an invalid fd, rescan immediately
         * 重扫，另外每 30 秒兜底一次以发现新增的 KEY_POWER 节点。
         * and also rescan every 30 seconds as a fallback to discover newly added KEY_POWER nodes. */
        if (have_invalid_power_fd(fds, count) || now - last_scan >= 30000) {
            count = rescan_power_devices(fds, count, MAX_DEVS);
            g_power_fd_count = count;
            last_scan = now;
        }

        if (now - last_sess > (fake_active ? 60000 : 3000)) {
            have_sess = get_session(&sess);
            last_sess = now;
        }

        if (cfg.boot_lock && !boot_lock_done && have_sess &&
            !strcmp(sess.kind, "taiji")) {
            boot_lock_done = 1;
            if (!lock_is_locked()) {
                /* 保持亮屏等待手势解锁，不进入 blank/freeze */
                /* Keep the screen on waiting for gesture unlock; do not enter blank/freeze */
                (void)lock_request_new("boot", 1);
            }
        }
        /* 显式 fake sleep 的进程会写 SLEEPING marker；在这里补 AboutToSleep/phase，
         * The explicit fake sleep process writes the SLEEPING marker; fill in AboutToSleep/phase here,
         * 并在 marker 消失（sleep_fake 自己 wake_up 后）补 Resumed。
         * and emit Resumed when the marker disappears (after sleep_fake calls wake_up itself). */
        {
            int sleeping_marker = access(SLEEPING, F_OK) == 0;
            if (lock_is_locked() && sleeping_marker) {
                uint32_t ep = lock_current_epoch();
                if (ep) {
                    lock_emit_about_to_sleep(ep);
                    lock_mark_sleeping(ep);
                }
                explicit_sleep_seen = 1;
            }
            if (!sleeping_marker && explicit_sleep_seen) {
                explicit_sleep_seen = 0;
                if (lock_phase_asleep()) {
                    wake_up();
                    lock_handle_resume("sleep-resume");
                }
                fake_active = 0;
                fake_deep = 0;
                off_since = 0;
                last_activity = 0;
                auto_suspend_sent = 0;
                auto_suspend_started = 0;
                auto_suspend_at = 0;
            }
        }

        /* native suspend 期间（systemd-sleep 还没返回）忽略电源键事件，
         * Ignore power key events during native suspend (before systemd-sleep returns),
         * 否则唤醒那一下会被当成新的 short/longpowerpress 再发给 Steam；
         * otherwise the wake press would be treated as a new short/longpowerpress and sent to Steam again;
         * 唤醒完成后再吞掉 1.2s 内的残留按键。
         * after wake completes, swallow residual key presses within 1.2s. */
        if (access(NATIVE_PENDING, F_OK) == 0) {
            int v;
            if (!native_pending_seen && lock_is_locked()) {
                uint32_t ep = lock_current_epoch();
                if (ep) {
                    lock_emit_about_to_sleep(ep);
                    lock_mark_sleeping(ep);
                }
            }
            native_pending_seen = 1;
            (void)read_power_events(fds, count, &v, 200);
            continue;
        }
        if (native_pending_seen) {
            native_pending_seen = 0;
            wake_guard_ms = now_ms() + 1200;
            power_down = 0;
            long_fired = 1;
            logmsg("native wake guard");
            if (lock_is_locked()) {
                wake_up();
                lock_handle_resume("native");
                fake_active = 0;
                fake_deep = 0;
                off_since = 0;
                last_activity = 0;
                auto_suspend_sent = 0;
                auto_suspend_started = 0;
                auto_suspend_at = 0;
            }
        }

        /* 自动 native idle 请求的失败兜底：systemctl suspend -i 在后台
         * Fallback for failed auto native idle requests: systemctl suspend -i is started in the background;
         * 发起，若 15 秒内既没有出现 sleeping marker 也没有 native-pending，
         * if within 15 seconds neither the sleeping marker nor native-pending appears,
         * 视为请求未启动，重置标志并在 30 秒后重试，避免永久失去 native 机会。
         * treat the request as not started, reset the flag, and retry after 30 seconds to avoid permanently losing native opportunities. */
        if (auto_suspend_sent && !auto_suspend_started &&
            (access(SLEEPING, F_OK) == 0 || access(NATIVE_PENDING, F_OK) == 0))
            auto_suspend_started = 1;
        if (auto_suspend_sent && !auto_suspend_started &&
            auto_suspend_at > 0 && now - auto_suspend_at >= 15000L) {
            logmsg("native idle: suspend request did not start; retry later");
            auto_suspend_sent = 0;
            auto_suspend_started = 0;
            auto_suspend_at = 0;
            auto_retry_after = now + 30000L;
        }

        steam = have_sess && !strcmp(sess.kind, "steam");
        off = screen_off() || access(STATE, F_OK) == 0;
        if (now < wake_guard_ms)
            off = 0;
        /* Steam 大屏自己管理息屏/sleep（短按走 steam://shortpowerpress）；
         * Steam Big Picture manages screen-off/sleep itself (short press goes through steam://shortpowerpress);
         * powerd 不能在 Steam 会话里再次冻结 user.slice/关背光，否则
         * powerd must not freeze user.slice/turn off the backlight again in a Steam session, otherwise
         * Steam/gamescope 被冻住，电源键要按很多次才恢复。
         * Steam/gamescope gets frozen and the power key must be pressed many times to recover. */
        if (steam)
            off = 0;

        if (!off && fake_active) {
            if (lock_is_locked() && cfg.wake_only_power) {
                /* 锁定待机期间只有电源键能唤醒；其他来源亮屏立即重新黑屏。 */
                /* During locked standby only the power key can wake; screen-on from any other source is immediately blanked again. */
                logmsg("wake ignored: locked, not power key");
                blank(1);
                off_since = now;
            } else {
                wake_up();
                lock_handle_resume("screen-on");
                fake_active = 0;
                fake_deep = 0;
                auto_suspend_sent = 0;
                auto_suspend_started = 0;
                auto_suspend_at = 0;
                auto_retry_after = 0;
                off_since = 0;
                last_activity = 0;
            }
        }

        if (off) {
            if (!off_since)
                off_since = now;
            if (!fake_active && access(SLEEPING, F_OK) != 0 &&
                now - off_since >= cfg.settle_sec * 1000L) {
                uint32_t ep = lock_current_epoch();
                logmsg("screen off observed: %s",
                       have_sess ? sess.kind : "unknown");
                if (ep)
                    lock_mark_blanked(ep, "blanked", "blank");
                write_str(STATE, "1\n");
                light_enter();
                if (cfg.freeze) {
                    logmsg("screen off: freeze user.slice");
                    if (freeze_user(1)) {
                        wake_up();
                        lock_handle_resume("power-key");
                        press_woke = 1;
                        fake_active = 0;
                        fake_deep = 0;
                        auto_suspend_sent = 0;
                        auto_suspend_started = 0;
                        auto_suspend_at = 0;
                        auto_retry_after = 0;
                        off_since = 0;
                        last_activity = 0;
                        continue;
                    }
                }
                fake_active = 1;
                fake_deep = 0;
                last_activity = now;
                rtc_irq_base = rtc_alarm_irq_sum();
                if (net_act.started)
                    net_activity_stop(&net_act);
                net_activity_start(&net_act);
            }
        } else {
            off_since = 0;
        }

        if (fake_active) {
            int rtc_now = rtc_alarm_irq_sum();
            if (rtc_irq_base >= 0 && rtc_now > rtc_irq_base) {
                /* fake-dozed 只允许电源键/RTC 唤醒；WiFi/蓝牙/USB 活动只重置计时。 */
                /* fake-dozed only wakes on power key/RTC; WiFi/BT/USB activity only resets the idle timer. */
                logmsg("fake-dozed: rtc alarm wake");
                wake_up();
                lock_handle_resume("rtc-wake");
                fake_active = 0;
                fake_deep = 0;
                auto_suspend_sent = 0;
                auto_suspend_started = 0;
                auto_suspend_at = 0;
                auto_retry_after = 0;
                off_since = 0;
                last_activity = 0;
                rtc_irq_base = -1;
                continue;
            }
            if (net_activity_poll(&net_act, now, !fake_deep)) {
                /* 射频关闭后仍监测 USB；任何活动只推迟 native，不唤醒/不恢复射频。 */
                /* USB is still monitored after radios are off; activity only delays native,
                 * never wakes the device or restores radios. */
                last_activity = now;
                auto_suspend_sent = 0;
                auto_suspend_started = 0;
                auto_suspend_at = 0;
                auto_retry_after = 0;
                if (now - last_act_log >= 10000) {
                    logmsg("activity: network/USB traffic, idle timer reset");
                    last_act_log = now;
                }
            }
            if (now - off_since >= cfg.fake_usb_sec * 1000L &&
                now - last_usb >= 10000) {
                usb_maybe_off();
                last_usb = now;
            }
            if (!fake_deep && now - last_activity >= cfg.fake_deep_sec * 1000L) {
                logmsg("fake-dozed: deep (radios)");
                deep_enter();
                fake_deep = 1;
                net_activity_reset(&net_act, now);
            }
        }

        if (fake_active && cfg.native_idle_sec > 0 && !auto_suspend_sent &&
            now >= auto_retry_after &&
            now - last_activity >= cfg.native_idle_sec * 1000L &&
            !native_bad() && access(SLEEPING, F_OK) != 0 &&
            (!strcmp(cfg.backend, "auto") || !strcmp(cfg.backend, "native"))) {
            char mode[16];
            if (table_native_mode(mode, sizeof(mode)) && mem_sleep_has(mode)) {
                logmsg("native idle: requesting %s suspend", mode);
                /*
                 * ArmDeck：-i 忽略 inhibitor（Taiji kiosk 会持有 block 级
                 * ArmDeck: -i ignores inhibitors (Taiji kiosk holds a block-level
                 * sleep inhibitor，否则 systemctl suspend 会被拒绝）。
                 * sleep inhibitor, otherwise systemctl suspend would be refused).
                 */
                run_ok("systemctl suspend -i >/dev/null 2>&1 &");
            } else {
                logmsg("native idle: table mode %s, keep fake-dozed", mode);
            }
            auto_suspend_sent = 1;
            auto_suspend_started = 0;
            auto_suspend_at = now;
        }

        val = 0;
        if (read_power_events(fds, count, &val, fake_active ? 500 : 200)) {
            if (now < wake_guard_ms) {
                if (val == 0)
                    press_woke = 0;
                power_down = 0;
                long_fired = 1;
                continue;
            }
            if (val == 1) {
                power_down = now;
                long_fired = 0;
                if (off || fake_active || access(FROZEN, F_OK) == 0) {
                    /* 这次电源键用于唤醒：吞掉它的 release，不计入短按/解锁手势。 */
                    /* This power key press is for wake: swallow its release and do not count it as a short press/unlock gesture. */
                    press_woke = 1;
                    wake_up();
                    lock_handle_resume("power-key");
                    fake_active = 0;
                    fake_deep = 0;
                    auto_suspend_sent = 0;
                    auto_suspend_started = 0;
                    auto_suspend_at = 0;
                    auto_retry_after = 0;
                    off_since = 0;
                } else {
                    press_woke = 0;
                }
            } else if (val == 0) {
                long held;
                if (press_woke) {
                    press_woke = 0;
                    power_down = 0;
                    continue;
                }
                held = power_down ? now - power_down : 0;
                power_down = 0;
                if (long_fired)
                    continue;
                if (now < wake_guard_ms)
                    continue;
                if (have_sess && !strcmp(sess.kind, "steam")) {
                    if (held >= 1000) {
                        if (!long_fired)
                            steam_uri(&sess, "longpowerpress");
                    } else {
                        steam_uri(&sess, "shortpowerpress");
                    }
                    continue;
                }
                if (held >= 1000)
                    continue;
                if (have_sess && !strcmp(sess.kind, "taiji") &&
                    screen_off_daemon_running())
                    continue;
                if (off)
                    continue;
                if (have_sess && !strcmp(sess.kind, "taiji") &&
                    !strcmp(cfg.lock_mode, "press3")) {
                    uint32_t epoch;
                    epoch = lock_request_new("power-key", 1);
                    if (!epoch)
                        continue;
                    if (!lock_wait_ack(epoch, cfg.ack_timeout_ms)) {
                        logmsg("short press: lock cancelled before sleep");
                        continue;
                    }
                    if (!lock_is_locked() || lock_current_epoch() != epoch)
                        continue;
                    if (poll_power_key_press(0)) {
                        logmsg("short press: wake key during handshake; cancel sleep");
                        press_woke = 1;
                        continue;
                    }
                    lock_emit_about_to_sleep(epoch);
                    if (!lock_is_locked() || lock_current_epoch() != epoch) {
                        logmsg("short press: lock cancelled before blank");
                        continue;
                    }
                    lock_mark_blanked(epoch, "blanked", "blank");
                    logmsg("short press: screen off (taiji locked epoch=%u)",
                           epoch);
                    write_str(STATE, "1\n");
                    blank(1);
                    light_enter();
                    if (cfg.freeze) {
                        logmsg("short press: freeze user.slice");
                        if (freeze_user(1)) {
                            wake_up();
                            lock_handle_resume("power-key");
                            press_woke = 1;
                            fake_active = 0;
                            fake_deep = 0;
                            auto_suspend_sent = 0;
                            auto_suspend_started = 0;
                            auto_suspend_at = 0;
                            auto_retry_after = 0;
                            off_since = 0;
                            last_activity = 0;
                            continue;
                        }
                    }
                    fake_active = 1;
                    fake_deep = 0;
                    off_since = now;
                    last_activity = now;
                    rtc_irq_base = rtc_alarm_irq_sum();
                    if (net_act.started)
                        net_activity_stop(&net_act);
                    net_activity_start(&net_act);
                    continue;
                }
                logmsg("short press: screen off (%s)",
                       have_sess ? sess.kind : "unknown");
                write_str(STATE, "1\n");
                blank(1);
                light_enter();
                if (cfg.freeze) {
                    logmsg("short press: freeze user.slice");
                    if (freeze_user(1)) {
                        wake_up();
                        lock_handle_resume("power-key");
                        press_woke = 1;
                        fake_active = 0;
                        fake_deep = 0;
                        auto_suspend_sent = 0;
                        auto_suspend_started = 0;
                        auto_suspend_at = 0;
                        auto_retry_after = 0;
                        off_since = 0;
                        last_activity = 0;
                        continue;
                    }
                }
                fake_active = 1;
                fake_deep = 0;
                off_since = now;
                last_activity = now;
                rtc_irq_base = rtc_alarm_irq_sum();
                if (net_act.started)
                    net_activity_stop(&net_act);
                net_activity_start(&net_act);
            }
        }
        if (power_down && have_sess && !strcmp(sess.kind, "steam") &&
            !long_fired && now >= wake_guard_ms &&
            now - power_down >= 1000) {
            steam_uri(&sess, "longpowerpress");
            long_fired = 1;
        }
        if (power_down && !long_fired && now - power_down >= 1500)
            long_fired = 1;

    }
    net_activity_stop(&net_act);
    for (int i = 0; i < count; i++)
        close(fds[i]);
    cleanup();
}

/*
 * 进入 fake-dozed 浅休眠并等待无 WiFi/蓝牙活动：
 * Enter fake-dozed light sleep and wait for Wi-Fi/Bluetooth activity to stop:
 *   - FAKE_DEEP_SEC 无活动后关 WiFi/蓝牙（fake-dozed deep）；
 *   - allow_native=1 时，NATIVE_IDLE_SEC 无活动返回 0，调用方继续 native suspend；
 *   - allow_native=0 时，一直保持 fake-dozed 等电源键唤醒，返回 1；
 *   - 期间电源键/信号唤醒会清理状态并返回 1。
 *   - after FAKE_DEEP_SEC idle turn off Wi-Fi/Bluetooth (fake-dozed deep);
 *   - with allow_native=1, return 0 after NATIVE_IDLE_SEC idle so caller can enter native suspend;
 *   - with allow_native=0, stay in fake-dozed until power key wake, returning 1;
 *   - power key/signal wake during the wait cleans up state and returns 1.
 */
static int fake_doze_loop(int allow_native)
{
    int fds[MAX_DEVS], count, val;
    long last_scan;
    long doze_start, last_activity, last_usb = 0, last_act_log = 0;
    int fake_radio_deep;
    int ready = 0;
    int rtc_base = -1;
    struct net_activity net;

    mkdir(RUNDIR, 0775);
    logmsg(allow_native ? "fake-dozed: enter (pre-native)"
                        : "fake suspend: enter");
    count = open_power_devices(fds, MAX_DEVS);
    g_power_fds = fds;
    g_power_fd_count = count;
    last_scan = now_ms();
    if (write_str(SLEEPING, "1\n") != 0)
        logmsg("fake-dozed: cannot write sleeping marker");
    write_str(STATE, "1\n");
    blank(1);
    light_enter();
    fake_radio_deep = access(FAKE_WIFI, F_OK) == 0 ||
                      access(FAKE_BT, F_OK) == 0;

    if (freeze_user(1)) {
        logmsg("fake-dozed: power key aborted freeze");
    } else {
        net_activity_init(&net);
        net_activity_start(&net);
        doze_start = now_ms();
        last_activity = doze_start;
        rtc_base = rtc_alarm_irq_sum();
        while (!stop) {
            long now = now_ms();
            int key_press;

            if (have_invalid_power_fd(fds, count) ||
                now - last_scan >= 30000) {
                count = rescan_power_devices(fds, count, MAX_DEVS);
                g_power_fd_count = count;
                last_scan = now_ms();
            }
            val = 0;
            key_press = read_power_events(fds, count, &val, 500) &&
                        val == 1;
            now = now_ms();
            if (key_press) {
                logmsg("fake-dozed: power key wake");
                break;
            }
            if (access(STATE, F_OK) != 0) {
                /* daemon/外部已执行 wake_up（例如 CLI wake 或亮屏）。 */
                /* daemon/external already ran wake_up (e.g. CLI wake or screen-on). */
                logmsg("fake-dozed: external wake");
                break;
            }
            {
                int rtc_now = rtc_alarm_irq_sum();
                if (rtc_base >= 0 && rtc_now > rtc_base) {
                    logmsg("fake-dozed: rtc alarm wake");
                    break;
                }
            }
            if (net_activity_poll(&net, now, !fake_radio_deep)) {
                last_activity = now;
                if (now - last_act_log >= 10000) {
                    logmsg("fake-dozed: network/USB traffic, idle timer reset");
                    last_act_log = now;
                }
            }
            if (now - doze_start >= cfg.fake_usb_sec * 1000L &&
                now - last_usb >= 10000) {
                usb_maybe_off();
                last_usb = now;
            }
            if (!fake_radio_deep &&
                now - last_activity >= cfg.fake_deep_sec * 1000L) {
                logmsg("fake-dozed: deep (radios)");
                deep_enter();
                fake_radio_deep = 1;
                net_activity_reset(&net, now);
            }
            if (allow_native) {
                long native_sec = cfg.native_idle_sec > 0 ?
                                  cfg.native_idle_sec : cfg.fake_deep_sec;
                if (native_sec < 1)
                    native_sec = 1;
                if (now - last_activity >= native_sec * 1000L) {
                    logmsg("fake-dozed: idle threshold reached");
                    ready = 1;
                    break;
                }
            }
        }
        net_activity_stop(&net);
    }
    close_power_devices(fds, count);
    g_power_fds = NULL;
    g_power_fd_count = 0;
    if (ready)
        return 0;
    if (access(STATE, F_OK) == 0)
        wake_up();
    unlink(SLEEPING);
    return 1;
}

static void sleep_fake(void)
{
    (void)fake_doze_loop(0);
}

static int sleep_native(const char *mode)
{
    pid_t pid;
    int status;
    double t0 = 0.0;

    mkdir(NATIVE_DIR, 0755);
    if (write_str(NATIVE_PENDING, "1\n") != 0) {
        logmsg("native: cannot write pending marker; fallback fake");
        return -1;
    }
    rtc_alarm_set(cfg.native_rtc_sec);
    if (mem_sleep_set(mode) != 0) {
        logmsg("native: failed to set mem_sleep=%s", mode);
        unlink(NATIVE_PENDING);
        rtc_alarm_clear();
        return -1;
    }

    logmsg("native suspend: %s", mode);
    deep_log_snapshot("pre", mode, "prepare", 0, 0.0);
    if (!strcmp(mode, "deep"))
        usb_deep_quarantine_prepare();
    deep_log_write("quarantine: mode=%s active=%d saved_role=%s udc_disconnected=%d",
                   mode, usb_quarantine_active,
                   usb_quarantine_role[0] ? usb_quarantine_role : "-",
                   usb_quarantine_udc_disconnected);
    sync();
    t0 = deep_boottime_sec();
    pid = fork();
    if (pid == 0) {
        execl("/usr/lib/systemd/systemd-sleep", "systemd-sleep",
              "suspend", (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        logmsg("native: fork failed");
        unlink(NATIVE_PENDING);
        rtc_alarm_clear();
        usb_after_native_restore();
        deep_log_snapshot("post", mode, "fork-failed", -1, 0.0);
        return -1;
    }

    status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR)
            continue;
        logmsg("native: waitpid failed: %s", strerror(errno));
        unlink(NATIVE_PENDING);
        rtc_alarm_clear();
        usb_after_native_restore();
        deep_log_snapshot("post", mode, "waitpid-failed", -1, 0.0);
        return -1;
    }
    unlink(NATIVE_PENDING);
    rtc_alarm_clear();

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        double slept = deep_boottime_sec() - t0;
        write_str(NATIVE_OK, "1\n");
        logmsg("native: resumed (%s)", mode);
        usb_after_native_restore();
        deep_log_snapshot("post", mode, "resumed", 0, slept);
        return 0;
    }

    if (cfg.native_guard) {
        /* 测试保护：明确失败时拉黑 native，后续走 fake-dozed，人工确认后删 native-bad。 */
        /* Test guard: on explicit failure blacklist native and use fake-dozed afterwards; delete native-bad after manual confirmation. */
        write_str(NATIVE_BAD, "1\n");
        logmsg("native: systemd-sleep failed (status=%d); mark native-bad, fallback fake",
               status);
    } else {
        logmsg("native: systemd-sleep failed (status=%d); fallback fake (NATIVE_GUARD=0)",
               status);
    }
    usb_after_native_restore();
    deep_log_snapshot("post", mode, "failed", status, deep_boottime_sec() - t0);
    return -1;
}

/* 读取 /run/armdeck/lock-state 中的 epoch/ack（供 sleep 进程等待 daemon ack）。 */
/* Read epoch/ack from /run/armdeck/lock-state (for the sleep process to wait for daemon ack). */
static int lock_read_file_epoch_ack(uint32_t *epoch, char *ack, size_t acklen)
{
    FILE *f = fopen(LOCK_STATE, "r");
    char line[256];
    uint32_t ep = 0;
    int locked = 0;

    ack[0] = 0;
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        char *v;
        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (!strcmp(line, "locked"))
            locked = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "epoch"))
            ep = (uint32_t)strtoul(v, NULL, 10);
        else if (!strcmp(line, "ack"))
            snprintf(ack, acklen, "%s", v);
    }
    fclose(f);
    if (epoch)
        *epoch = locked ? ep : 0;
    return locked;
}

static int sleep_taiji_lock_mode(void)
{
    struct session s;

    memset(&s, 0, sizeof(s));
    return get_session(&s) && !strcmp(s.kind, "taiji") &&
           !strcmp(cfg.lock_mode, "press3");
}

/* 显式 systemctl suspend 前，太极会话先完成锁屏握手（daemon 在跑时走 D-Bus）。 */
/* Before an explicit systemctl suspend, the Taiji session completes the lock-screen handshake first (via D-Bus if the daemon is running). */
static void sleep_lock_handshake(int *daemon_up)
{
    GVariant *reply = NULL;
    uint32_t epoch = 0;
    gboolean locked = FALSE;
    int have_daemon = 0;

    *daemon_up = 0;
    if (!sleep_taiji_lock_mode())
        return;

    if (cli_dbus_call("GetState", NULL, &reply) == 0) {
        gboolean awake = FALSE;
        gchar *mode = NULL, *phase = NULL, *ack = NULL;
        g_variant_get(reply, "(bussbs)", &locked, &epoch, &mode, &phase,
                      &awake, &ack);
        g_free(mode); g_free(phase); g_free(ack);
        g_variant_unref(reply);
        have_daemon = 1;
        *daemon_up = 1;
    }
    if (have_daemon) {
        int lock_ok = 0;
        /* 无论当前是否已锁定都发起新的 sleep 请求，让 Taiji 播放息屏动画
         * Always issue a new sleep request regardless of whether it is currently locked, so Taiji plays the screen-off animation
         * 并返回新 epoch；已锁定时新 epoch 会重置 Taiji 锁屏进度。
         * and returns a new epoch; when already locked, the new epoch resets Taiji's lock-screen progress. */
        reply = NULL;
        if (cli_dbus_call("Lock", g_variant_new("(s)", "sleep"),
                          &reply) == 0) {
            g_variant_get(reply, "(u)", &epoch);
            g_variant_unref(reply);
            logmsg("sleep: lock requested epoch=%u", epoch);
            lock_ok = 1;
        } else {
            logmsg("sleep: lock request failed; continuing without ack wait");
        }
        if (lock_ok) {
            /* 等 daemon 把 ack 写入 lock-state（D-Bus AckLock 或文件消费或超时） */
            /* Wait for the daemon to write ack into lock-state (D-Bus AckLock, file consumption, or timeout) */
            long deadline = now_ms() + cfg.ack_timeout_ms + 250;
            while (now_ms() < deadline) {
                uint32_t ep = 0;
                char ack[16] = "";
                lock_read_file_epoch_ack(&ep, ack, sizeof(ack));
                if (ep == epoch && ack[0] && strcmp(ack, "none") != 0)
                    break;
                usleep(10000);
            }
        }
    } else {
        /* daemon 不可用：直接写文件钩子并等待被 Taiji 消费（隐式 ack） */
        /* Daemon unavailable: write the file hook directly and wait for Taiji to consume it (implicit ack) */
        epoch = lock_request_new("sleep", 1);
        {
            long deadline = now_ms() + cfg.ack_timeout_ms;
            g_mutex_lock(&lock_mu);
            while (lockst.locked && lockst.epoch == epoch &&
                   strcmp(lockst.ack, "none") == 0 &&
                   now_ms() < deadline) {
                g_mutex_unlock(&lock_mu);
                usleep(10000);
                g_mutex_lock(&lock_mu);
                lock_poll_ack_locked(now_ms(), 1);
            }
            if (strcmp(lockst.ack, "none") == 0) {
                snprintf(lockst.ack, sizeof(lockst.ack), "timeout");
                snprintf(lockst.phase, sizeof(lockst.phase), "locked");
                lock_state_write_locked();
                logmsg("ack epoch=%u timeout", epoch);
            }
            g_mutex_unlock(&lock_mu);
        }
    }
    if (epoch)
        logmsg("sleep: lock handshake epoch=%u", epoch);
}

static void sleep_dispatch(void)
{
    char mode[16];
    int daemon_up = 0;
    int taiji_lock = sleep_taiji_lock_mode();
    int already_dozed = access(FROZEN, F_OK) == 0 ||
                        access(STATE, F_OK) == 0;

    if (!already_dozed) {
        sleep_lock_handshake(&daemon_up);
        if (taiji_lock && access(SLEEPING, F_OK) != 0) {
            /* 显式 sleep：在手势锁屏握手之后、进入 native/fake 之前先关 DPMS/背光，
             * Explicit sleep: after the gesture lock-screen handshake and before entering native/fake, turn off DPMS/backlight first,
             * 已锁定时对应的 AboutToSleep 在 ack 解决时（reason=sleep）或更早已发出。
             * when locked, the corresponding AboutToSleep was already emitted when ack resolved (reason=sleep) or earlier. */
            blank(1);
            light_enter();
        }
    } else {
        /* 自动 native idle 等场景：daemon 已息屏并冻结 user.slice，
         * Scenarios such as automatic native idle: the daemon has already turned off the screen and frozen user.slice,
         * 跳过新的锁屏握手和 runuser DPMS，避免冻结期间阻塞/改 epoch。
         * skip the new lock-screen handshake and runuser DPMS to avoid blocking or changing epoch during freeze. */
        daemon_up = 0;
        taiji_lock = 0;
    }
    if (!strcmp(cfg.backend, "fake-dozed")) {
        sleep_fake();
        return;
    }

    if (!strcmp(cfg.backend, "auto") || !strcmp(cfg.backend, "native")) {
        if (native_bad()) {
            logmsg("native: disabled by native-bad; fake-dozed");
            deep_log_write("blocked: native-bad marker present; guard=1; fake-dozed");
        } else if (table_native_mode(mode, sizeof(mode)) &&
                   mem_sleep_has(mode)) {
            int pre_dozed = 0;

            /* 显式/Steam 自动 sleep 也先进入 fake-dozed，等 WiFi/蓝牙
             * 无活动达到 NATIVE_IDLE_SEC 后再升级到 native deep/s2idle。
             * Explicit/Steam auto sleep also enters fake-dozed first and only
             * upgrades to native deep/s2idle after Wi-Fi/BT idle reaches
             * NATIVE_IDLE_SEC. */
            if (!already_dozed) {
                if (fake_doze_loop(1) != 0)
                    return; /* 等待期间已唤醒/终止 */
                pre_dozed = 1;
            }
            if (sleep_native(mode) == 0) {
                if (taiji_lock && !daemon_up) {
                    /* 没有 daemon 时由本进程恢复屏幕；daemon 在跑时它会在
                     * When there is no daemon, this process restores the screen; when the daemon is running, it does
                     * NATIVE_PENDING 消失后 wake_up + 发 Resumed。
                     * wake_up + emit Resumed after NATIVE_PENDING disappears. */
                    wake_up();
                    lock_handle_resume("sleep-native");
                } else if (!taiji_lock && pre_dozed) {
                    wake_up();
                }
                if (pre_dozed)
                    unlink(SLEEPING);
                return;
            }
        } else {
            logmsg("native: table mode %s, keeping fake-dozed", mode);
        }
    }

    sleep_fake();
}

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void read_lock_state_for_status(int *locked, uint32_t *epoch,
                                       char *mode, size_t modelen,
                                       int *wake_only, char *phase,
                                       size_t phaselen, char *ack,
                                       size_t acklen, int *awake)
{
    FILE *f = fopen(LOCK_STATE, "r");
    char line[256];

    *locked = 0;
    *epoch = 0;
    snprintf(mode, modelen, "%s", lock_mode_value());
    *wake_only = cfg.wake_only_power ? 1 : 0;
    snprintf(phase, phaselen, "idle");
    snprintf(ack, acklen, "none");
    *awake = 1;
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        char *v;
        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (!strcmp(line, "locked"))
            *locked = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "epoch"))
            *epoch = (uint32_t)strtoul(v, NULL, 10);
        else if (!strcmp(line, "mode"))
            snprintf(mode, modelen, "%s", v);
        else if (!strcmp(line, "wake_only_power"))
            *wake_only = atoi(v) ? 1 : 0;
        else if (!strcmp(line, "phase"))
            snprintf(phase, phaselen, "%s", v);
        else if (!strcmp(line, "ack"))
            snprintf(ack, acklen, "%s", v);
        else if (!strcmp(line, "awake"))
            *awake = atoi(v) ? 1 : 0;
    }
    fclose(f);
    if (!*locked) {
        *epoch = 0;
    }
}

static void print_status(void)
{
    struct session s;
    char mode[16], lmode[16], lphase[16], lack[16];
    int have = get_session(&s);
    int locked = 0, wake_only = 1, awake = 1;
    uint32_t epoch = 0;

    snprintf(mode, sizeof(mode), "fake");
    table_mode(mode, sizeof(mode));
    read_lock_state_for_status(&locked, &epoch, lmode, sizeof(lmode),
                               &wake_only, lphase, sizeof(lphase),
                               lack, sizeof(lack), &awake);
    printf("backend=%s\n", cfg.backend);
    printf("table=%s\n", mode);
    printf("native_bad=%d\n", native_bad());
    printf("native_guard=%d\n", cfg.native_guard);
    printf("session=%s\n", have ? s.kind : "unknown");
    printf("screen=%s\n", screen_off() ? "off" : "on");
    printf("state=%s\n", access(STATE, F_OK) == 0 ? "off" : "on");
    printf("frozen=%d\n", access(FROZEN, F_OK) == 0);
    printf("sleeping=%d\n", access(SLEEPING, F_OK) == 0);
    printf("lock=%s\n", locked ? "locked" : "unlocked");
    printf("epoch=%u\n", epoch);
    printf("mode=%s\n", lmode);
    printf("wake_only_power=%d\n", wake_only);
    printf("phase=%s\n", lphase);
    printf("ack=%s\n", lack);
    printf("awake=%d\n", awake);
    printf("boot_lock=%d\n", cfg.boot_lock);
}

static int cli_lock_cmd(void)
{
    GVariant *reply = NULL;
    uint32_t epoch = 0;

    if (cli_dbus_call("Lock", g_variant_new("(s)", "cli"), &reply) == 0) {
        g_variant_get(reply, "(u)", &epoch);
        g_variant_unref(reply);
        printf("lock epoch=%u\n", epoch);
        return 0;
    }
    logmsg("lock: daemon D-Bus unavailable; fallback file hook");
    epoch = lock_request_new("cli", 1);
    {
        long deadline = now_ms() + cfg.ack_timeout_ms;
        for (;;) {
            g_mutex_lock(&lock_mu);
            lock_poll_ack_locked(now_ms(), 1);
            if (strcmp(lockst.ack, "none") != 0 ||
                !lockst.locked || lockst.epoch != epoch) {
                g_mutex_unlock(&lock_mu);
                break;
            }
            if (now_ms() >= deadline) {
                snprintf(lockst.ack, sizeof(lockst.ack), "timeout");
                snprintf(lockst.phase, sizeof(lockst.phase), "locked");
                lock_state_write_locked();
                logmsg("ack epoch=%u timeout", epoch);
                g_mutex_unlock(&lock_mu);
                break;
            }
            g_mutex_unlock(&lock_mu);
            usleep(10000);
        }
    }
    printf("lock epoch=%u\n", epoch);
    return 0;
}

static int cli_unlock_cmd(void)
{
    GVariant *reply = NULL;
    uint32_t epoch = 0;

    if (cli_dbus_call("GetState", NULL, &reply) == 0) {
        gboolean locked = FALSE;
        gboolean awake = FALSE;
        gchar *mode = NULL, *phase = NULL, *ack = NULL;
        int was_asleep;
        uint32_t ep = 0;
        g_variant_get(reply, "(bussbs)", &locked, &ep, &mode, &phase,
                      &awake, &ack);
        was_asleep = locked && phase &&
                     (!strcmp(phase, "blanked") ||
                      !strcmp(phase, "sleeping"));
        g_free(mode); g_free(phase); g_free(ack);
        g_variant_unref(reply);
        epoch = locked ? ep : 0;
        if (cli_dbus_call("UnlockByGesture",
                          g_variant_new("(uu)", epoch, (uint32_t)3),
                          NULL) == 0) {
            printf("unlock epoch=%u\n", epoch);
            if (was_asleep) {
                /* 调试/恢复：若还处于黑屏/待机，顺带唤醒到已解锁桌面。 */
                /* Debug/recovery: if still in screen-off/standby, also wake to the unlocked desktop. */
                mkdir(RUNDIR, 0775);
                if (write_str(WAKE_REQUEST, "1\n") == 0) {
                    for (int i = 0; i < 200; i++) {
                        if (access(STATE, F_OK) != 0 &&
                            access(FROZEN, F_OK) != 0 &&
                            access(SLEEPING, F_OK) != 0)
                            break;
                        usleep(10000);
                    }
                }
            }
            return 0;
        }
        logmsg("unlock: D-Bus unlock rejected; fallback local");
    }
    {
        int was_asleep = lock_phase_asleep();
        lock_debug_unlock();
        if (was_asleep) {
            wake_up();
            unlink(WAKE_REQUEST);
        }
    }
    printf("unlock\n");
    return 0;
}

static int cli_wake_cmd(void)
{
    GVariant *reply = NULL;
    if (cli_dbus_call("GetState", NULL, &reply) == 0) {
        g_variant_unref(reply);
        mkdir(RUNDIR, 0775);
        if (write_str(WAKE_REQUEST, "1\n") == 0) {
            for (int i = 0; i < 200; i++) {
                if (access(STATE, F_OK) != 0 &&
                    access(FROZEN, F_OK) != 0)
                    break;
                usleep(10000);
            }
            printf("wake request sent\n");
            return 0;
        }
    }
    wake_up();
    lock_handle_resume("cli-wake");
    printf("woke\n");
    return 0;
}

int main(int argc, char **argv)
{
    load_conf();
    detect_backlight();
    logmsg("backlight: %s", bl_dir);
    native_check_previous();
    if (argc < 2 || !strcmp(argv[1], "daemon")) {
        deep_log_snapshot("boot", "-", "start", 0, 0.0);
        lock_state_init(1);
        signal(SIGTERM, on_signal);
        signal(SIGINT, on_signal);
        daemon_loop();
        return 0;
    }
    if (!strcmp(argv[1], "sleep")) {
        lock_state_init(0);
        signal(SIGTERM, on_signal);
        signal(SIGINT, on_signal);
        sleep_dispatch();
        return 0;
    }
    if (!strcmp(argv[1], "wake")) {
        lock_state_init(0);
        cli_wake_cmd();
        return 0;
    }
    if (!strcmp(argv[1], "lock")) {
        lock_state_init(0);
        return cli_lock_cmd();
    }
    if (!strcmp(argv[1], "unlock")) {
        lock_state_init(0);
        return cli_unlock_cmd();
    }
    if (!strcmp(argv[1], "status")) {
        print_status();
        return 0;
    }
    if (!strcmp(argv[1], "backend") && argc > 2) {
        char buf[1024], out[2048];
        int fd = open(CONF, O_RDONLY | O_CLOEXEC);
        ssize_t n = 0;
        size_t used = 0;
        if (fd >= 0) {
            n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
        }
        if (n > 0)
            buf[n] = 0;
        else
            buf[0] = 0;
        char *line, *save;
        for (line = strtok_r(buf, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            if (!strncmp(line, "BACKEND=", 8))
                continue;
            used += snprintf(out + used, sizeof(out) - used, "%s\n", line);
            if (used >= sizeof(out) - 1)
                break;
        }
        snprintf(out + used, sizeof(out) - used, "BACKEND=%s\n", argv[2]);
        int wfd = open(CONF, O_WRONLY | O_TRUNC | O_CREAT | O_CLOEXEC, 0644);
        if (wfd >= 0) {
            write(wfd, out, strlen(out));
            close(wfd);
        }
        run_ok("systemctl restart armdeck-powerd >/dev/null 2>&1");
        return 0;
    }
    fprintf(stderr,
            "usage: armdeck-powerd [daemon|sleep|wake|lock|unlock|status|backend NAME]\n");
    return 2;
}
