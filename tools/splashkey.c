/*
 * splashkey - initramfs 里监听 Start 键，在「开机画面」和「内核日志」之间切换。
 *
 * 用法:
 *   splashkey &
 *
 * 行为:
 *   按一下 Start  -> 绑定 fbcon，显示内核日志
 *   再按一下      -> 解绑 fbcon，重画开机画面（状态行从 /tmp/armdeck-stage 读）
 *
 * 键值不写死：运行时扫描 DTB 的 gpio-keys，找 label="KEY_START" 的节点，
 * 读它的 linux,code。Konkr 是 BTN_START(315)，Air Mini 是 BTN_SELECT(314)。
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS 16
#define DT_ROOT  "/proc/device-tree"
#define DT_ROOT2 "/sys/firmware/devicetree/base"
#define STAGE_FILE "/tmp/armdeck-stage"
#define ROTATE_FILE "/tmp/armdeck-rotate"

static int g_fds[MAX_DEVS];
static int g_nfds;
static int g_key = BTN_START;      /* 兜底值，找到 DTB 后覆盖 */
static int g_show_logs;

/* ---------------- DTB 里找 Start 键 ---------------- */

static int read_file(const char *path, unsigned char *buf, int len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int n = (int)read(fd, buf, (size_t)len);
    close(fd);
    return n;
}

/* label 比较：忽略大小写和 '_'，KEY_START / key_start 都算 */
static int label_is_start(const char *s, int len)
{
    static const char want[] = "keystart";
    char norm[32];
    int n = 0;

    for (int i = 0; i < len && n < (int)sizeof(norm) - 1; i++) {
        char c = s[i];
        if (c == '\0') break;
        if (c == '_' || c == '-' || c == ' ') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        norm[n++] = c;
    }
    norm[n] = '\0';
    return strcmp(norm, want) == 0;
}

/*
 * 递归扫描 /proc/device-tree，找 label=KEY_START 的节点，并读同目录的
 * linux,code（DT 里是大端 32 位）。只往下走 4 层，够覆盖
 * /gpio-keys/button-start 这种结构，又不会把整棵树走一遍。
 */
static int find_start_code(const char *dir, int depth)
{
    if (depth > 4) return -1;

    char path[512];
    char label[64];
    unsigned char codebuf[4];
    struct stat st;

    snprintf(path, sizeof(path), "%s/label", dir);
    int n = read_file(path, label, (int)sizeof(label));
    if (n > 0 && label_is_start(label, n)) {
        snprintf(path, sizeof(path), "%s/linux,code", dir);
        if (read_file(path, codebuf, 4) == 4) {
            unsigned int code = ((unsigned int)codebuf[0] << 24) |
                                ((unsigned int)codebuf[1] << 16) |
                                ((unsigned int)codebuf[2] << 8) |
                                (unsigned int)codebuf[3];
            return (int)code;
        }
    }

    DIR *d = opendir(dir);
    if (!d) return -1;

    struct dirent *e;
    int ret = -1;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        ret = find_start_code(path, depth + 1);
        if (ret >= 0) break;
    }
    closedir(d);
    return ret;
}

static int resolve_start_key(void)
{
    /* 用 Linux 标准的 BTN_START（315），不是按机型写死的值。
     * 之前按 DT label "KEY_START" 去查，结果 AYANEO 的 label 和物理按键
     * 是反的：label=KEY_START 的节点实际是 Select，物理 Start 的 code
     * 是 BTN_START。两个机型的物理 Start 都是 BTN_START，所以直接用标准码。
     */
    return BTN_START;
}

/* ---------------- 输入设备 ---------------- */

static void close_devs(void)
{
    for (int i = 0; i < g_nfds; i++) close(g_fds[i]);
    g_nfds = 0;
}

/* 打开 /dev/input/event*；每个都保留，后续 select 一起等 */
static void open_devs(void)
{
    DIR *d = opendir("/dev/input");
    if (!d) return;

    struct dirent *e;
    while ((e = readdir(d)) != NULL && g_nfds < MAX_DEVS) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[300];
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd >= 0) g_fds[g_nfds++] = fd;
    }
    closedir(d);
}

/* ---------------- 画面切换 ---------------- */

static void write_sys(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    ssize_t r = write(fd, val, strlen(val));
    (void)r;
    close(fd);
}

static void show_kernel_logs(void)
{
    /* 绑定 fbcon：内核控制台立刻接管屏幕，之前的内核日志会重绘出来 */
    write_sys("/sys/class/vtconsole/vtcon1/bind", "1");

    int fd = open("/dev/tty0", O_RDWR | O_NONBLOCK);
    if (fd >= 0) {
        ioctl(fd, VT_ACTIVATE, 1);
        ioctl(fd, VT_WAITACTIVE, 1);
        close(fd);
    }
}

static void show_splash(void)
{
    char rotate[8] = "1";
    char stage[256] = "";

    write_sys("/sys/class/vtconsole/vtcon1/bind", "0");

    FILE *f = fopen(ROTATE_FILE, "r");
    if (f) {
        if (fgets(rotate, sizeof(rotate), f)) {
            rotate[strcspn(rotate, "\r\n")] = 0;
        }
        fclose(f);
    }
    f = fopen(STAGE_FILE, "r");
    if (f) {
        if (fgets(stage, sizeof(stage), f)) {
            stage[strcspn(stage, "\r\n")] = 0;
        }
        fclose(f);
    }

    pid_t pid = fork();
    if (pid == 0) {
        if (stage[0])
            execl("/bin/splashdraw", "splashdraw", "--rotate", rotate,
                  "--line", stage, (char *)NULL);
        else
            execl("/bin/splashdraw", "splashdraw", "--rotate", rotate,
                  (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        int st;
        waitpid(pid, &st, 0);
        /* splashdraw opens /dev/fb0; on msmdrmfb that can trigger fbcon's
         * deferred takeover and cover the just-drawn splash.  Keep fbcon
         * unbound after returning to the splash (Start toggles it back on). */
        write_sys("/sys/class/vtconsole/vtcon1/bind", "0");
        write_sys("/sys/class/vtconsole/vtcon0/bind", "1");
    }
}

static void toggle(void)
{
    g_show_logs = !g_show_logs;
    if (g_show_logs) show_kernel_logs();
    else show_splash();
}

int main(void)
{
    g_key = resolve_start_key();
    open_devs();

    time_t last_scan = time(NULL);

    for (;;) {
        if (g_nfds == 0) {
            /* 输入设备还没出现（驱动可能晚一点 probe），1 秒后重扫 */
            usleep(1000 * 1000);
            open_devs();
            last_scan = time(NULL);
            continue;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;
        for (int i = 0; i < g_nfds; i++) {
            FD_SET(g_fds[i], &rfds);
            if (g_fds[i] > maxfd) maxfd = g_fds[i];
        }

        struct timeval tv = { 1, 0 };
        int rc = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (rc > 0) {
            for (int i = 0; i < g_nfds; i++) {
                if (!FD_ISSET(g_fds[i], &rfds)) continue;
                struct input_event ev;
                while (read(g_fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                    if (g_key >= 0 && ev.type == EV_KEY &&
                        ev.code == g_key && ev.value == 1) {
                        toggle();
                    }
                }
            }
        } else if (rc < 0 && errno != EINTR) {
            /* 设备被拔掉/重枚举：关掉重开 */
            close_devs();
        }

        /* 兜底：设备热插拔后重新扫描，最多 2 秒一次 */
        if (time(NULL) - last_scan >= 2) {
            close_devs();
            open_devs();
            last_scan = time(NULL);
        }
    }
    return 0;
}
