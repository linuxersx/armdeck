/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ArmDeck Recovery standalone runtime (included by armdeck-recovery.c).
 *
 * 该模块把原来由 initramfs init shell 控制的状态、挂载、动作、更新和完成
 * 确认页面全部搬进独立的 armdeck-recovery 程序；init 只负责 early bring-up
 * 后在需要 Recovery 时启动 `armdeck-recovery --run`。
 *
 * Mounts, slot state, menu actions, update orchestration and completion
 * prompts live here; init only boots hardware and invokes this program.
 */
#ifndef ARMDECK_RECOVERY_RUN_H
#define ARMDECK_RECOVERY_RUN_H

#define RR_ESP_MNT  "/mnt/esp"
#define RR_DATA_MNT "/mnt/btrfs"
#define RR_HOME_MNT "/home"
#define RR_USB_MNT  "/mnt/usb"
#define RR_PROGRESS_FILE "/tmp/update-progress"
#define RR_RESULT_FILE   "/tmp/update-result"
#define RR_LOG_FILE      "/tmp/update.log"

#define RR_BOOT 0
#define RR_STAY 1
#define RR_REBOOT 2
#define RR_POWEROFF 3

typedef struct {
    char esp_dev[PATH_MAX], data_dev[PATH_MAX], root_dev[PATH_MAX];
    char esp_mnt[PATH_MAX], data_mnt[PATH_MAX], home_mnt[PATH_MAX];
    char state_dir[PATH_MAX];
    char slot[8], prev_slot[8], pending[8], tries[8], language[8], system_mode[8];
    int esp_mounted, data_mounted, home_mounted;
    char reason[256];
} RRContext;

static RRContext RR;

static void rr_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static int rr_mkdir_p(const char *path, mode_t mode)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') tmp[len - 1] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, mode) < 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) < 0 && errno != EEXIST) return -1;
    return 0;
}

static int rr_is_mounted(const char *mp)
{
    FILE *f = fopen("/proc/mounts", "r");
    char dev[512], mnt[512], rest[1024];
    if (!f) return 0;
    while (fscanf(f, "%511s %511s %1023[^\n]\n", dev, mnt, rest) == 3) {
        if (!strcmp(mnt, mp)) { fclose(f); return 1; }
    }
    fclose(f);
    return 0;
}

static int rr_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return errno == ENOENT ? 0 : -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char child[PATH_MAX];
                snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
                rr_rm_rf(child);
            }
            closedir(d);
        }
        return rmdir(path);
    }
    return unlink(path);
}

static int rr_read_file(const char *path, char *buf, size_t cap)
{
    if (!cap) return -1;
    buf[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

static int rr_write_atomic(const char *path, const char *text)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(text), off = 0;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w <= 0) { close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    fsync(fd);
    close(fd);
    if (rename(tmp, path) < 0) { unlink(tmp); return -1; }
    return 0;
}

static void rr_trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ' || s[n-1] == '\t'))
        s[--n] = 0;
}

static int rr_part_to_disk(const char *part, char *out, size_t n)
{
    if (!part || !part[0]) return -1;
    const char *base = strrchr(part, '/');
    base = base ? base + 1 : part;
    char sysp[PATH_MAX], link[PATH_MAX];
    snprintf(sysp, sizeof(sysp), "/sys/class/block/%s", base);
    ssize_t l = readlink(sysp, link, sizeof(link) - 1);
    if (l <= 0) return -1;
    link[l] = 0;
    char *slash = strrchr(link, '/');
    if (!slash) return -1;
    *slash = 0;
    char *disk = strrchr(link, '/');
    disk = disk ? disk + 1 : link;
    if (!disk[0]) return -1;
    snprintf(out, n, "/dev/%s", disk);
    return 0;
}

static int rr_resolve_label_dev(const char *label, char *out, size_t n)
{
    char p[PATH_MAX], rp[PATH_MAX];
    snprintf(p, sizeof(p), "/dev/disk/by-label/%s", label);
    if (realpath(p, rp)) { snprintf(out, n, "%s", rp); return 0; }
    snprintf(p, sizeof(p), "/dev/disk/by-partlabel/%s", label);
    if (realpath(p, rp)) { snprintf(out, n, "%s", rp); return 0; }
    return -1;
}

static int rr_disk_class_is(const char *disk, const char *want)
{
    const char *base = strrchr(disk, '/');
    base = base ? base + 1 : disk;
    char p[PATH_MAX], buf[64] = "", real[PATH_MAX];
    int is_sd = 0;
    snprintf(p, sizeof(p), "/sys/class/block/%s/device/type", base);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (r > 0) {
            buf[r] = 0;
            while (r > 0 && (buf[r-1] == '\n' || buf[r-1] == '\r' || buf[r-1] == ' ')) buf[--r] = 0;
            if (!strcmp(buf, "SD")) is_sd = 1;
        }
    }
    if (!is_sd) {
        snprintf(p, sizeof(p), "/sys/class/block/%s/removable", base);
        fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t r = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (r > 0 && buf[0] == '1') is_sd = 1;
        }
    }
    if (!is_sd && strncmp(base, "mmcblk", 6) != 0) {
        snprintf(p, sizeof(p), "/sys/class/block/%s", base);
        ssize_t l = readlink(p, real, sizeof(real) - 1);
        if (l > 0) {
            real[l] = 0;
            if (strstr(real, "usb")) is_sd = 1;
        }
    }
    return !strcmp(is_sd ? "SD" : "INTERNAL", want);
}

static int rr_find_part_on_disk(const char *disk, const char *partname, char *out, size_t n)
{
    const char *base = strrchr(disk, '/');
    base = base ? base + 1 : disk;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "/sys/class/block/%s", base);
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char up[PATH_MAX], buf[512];
        snprintf(up, sizeof(up), "%s/%s/uevent", dir, e->d_name);
        int fd = open(up, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t r = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (r <= 0) continue;
        buf[r] = 0;
        char needle[128];
        snprintf(needle, sizeof(needle), "PARTNAME=%s\n", partname);
        if (strstr(buf, needle)) {
            snprintf(out, n, "/dev/%s", e->d_name);
            found = 0;
            break;
        }
    }
    closedir(d);
    return found;
}

static int rr_disk_has_armdeck_part(const char *disk)
{
    char tmp[PATH_MAX];
    return rr_find_part_on_disk(disk, "ARMDECK", tmp, sizeof(tmp)) == 0 ||
           rr_find_part_on_disk(disk, "ESP", tmp, sizeof(tmp)) == 0;
}

static void rr_cmdline_root_want(char *out, size_t n)
{
    out[0] = 0;
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[2048];
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0) return;
    buf[r] = 0;
    char padded[2200];
    snprintf(padded, sizeof(padded), " %s ", buf);
    if (strstr(padded, " armdeck.root=internal ")) snprintf(out, n, "INTERNAL");
    else if (strstr(padded, " armdeck.root=sd ")) snprintf(out, n, "SD");
}

static int rr_detect_boot_disk(char *disk, size_t n)
{
    const char *env = getenv("ARMDECK_ROOT_DEV");
    if (env && env[0] && rr_part_to_disk(env, disk, n) == 0) return 0;
    char want[16];
    rr_cmdline_root_want(want, sizeof(want));
    for (int pass = 0; pass < 2; pass++) {
        const char *cls = want[0] ? want : (pass == 0 ? "SD" : "INTERNAL");
        DIR *d = opendir("/sys/block");
        if (!d) break;
        struct dirent *e;
        int hit = 0;
        while ((e = readdir(d)) != NULL) {
            const char *b = e->d_name;
            if (!strncmp(b, "loop", 4) || !strncmp(b, "ram", 3) ||
                !strncmp(b, "zram", 4) || !strncmp(b, "dm-", 3) ||
                !strncmp(b, "md", 2) || !strncmp(b, "sr", 2) ||
                strstr(b, "boot") || strstr(b, "rpmb"))
                continue;
            if (!rr_disk_class_is(b, cls)) continue;
            char dev[PATH_MAX];
            snprintf(dev, sizeof(dev), "/dev/%.200s", b);
            if (!rr_disk_has_armdeck_part(dev)) continue;
            snprintf(disk, n, "%s", dev);
            hit = 1;
            break;
        }
        closedir(d);
        if (hit) return 0;
        if (want[0]) break;
    }
    FILE *f = fopen("/proc/mounts", "r");
    if (f) {
        char dev[512], mnt[512], rest[1024];
        while (fscanf(f, "%511s %511s %1023[^\n]\n", dev, mnt, rest) == 3) {
            if (!strcmp(mnt, "/home") || !strcmp(mnt, "/sysroot")) {
                if (rr_part_to_disk(dev, disk, n) == 0) { fclose(f); return 0; }
            }
        }
        fclose(f);
    }
    return -1;
}

static int rr_find_boot_part(const char *partname, char *out, size_t n)
{
    char disk[PATH_MAX];
    if (rr_detect_boot_disk(disk, sizeof(disk)) == 0 &&
        rr_find_part_on_disk(disk, partname, out, n) == 0)
        return 0;
    if (!strcmp(partname, "ESP")) {
        if (rr_resolve_label_dev("ARMDECK_ESP", out, n) == 0) return 0;
        if (rr_resolve_label_dev("ESP", out, n) == 0) return 0;
    } else {
        if (rr_resolve_label_dev("ARMDECK_DATA", out, n) == 0) return 0;
        if (rr_resolve_label_dev("ARMDECK", out, n) == 0) return 0;
    }
    return -1;
}

static int rr_mount_esp(int rw)
{
    rr_mkdir_p(RR_ESP_MNT, 0755);
    snprintf(RR.esp_mnt, sizeof(RR.esp_mnt), "%s", RR_ESP_MNT);
    if (rr_is_mounted(RR.esp_mnt)) { RR.esp_mounted = 0; return 0; }
    if (rr_find_boot_part("ESP", RR.esp_dev, sizeof(RR.esp_dev)) != 0) {
        rr_log("recovery: ESP partition not found");
        return -1;
    }
    unsigned long flags = rw ? 0 : MS_RDONLY;
    if (mount(RR.esp_dev, RR.esp_mnt, "vfat", flags, rw ? "rw" : "ro") < 0) {
        rr_log("recovery: mount ESP %s failed: %s", RR.esp_dev, strerror(errno));
        return -1;
    }
    RR.esp_mounted = 1;
    return 0;
}

static int rr_mount_data(int rw)
{
    rr_mkdir_p(RR_DATA_MNT, 0755);
    snprintf(RR.data_mnt, sizeof(RR.data_mnt), "%s", RR_DATA_MNT);
    if (rr_is_mounted(RR.data_mnt)) { RR.data_mounted = 0; return 0; }
    if (rr_find_boot_part("ARMDECK", RR.data_dev, sizeof(RR.data_dev)) != 0) {
        rr_log("recovery: ARMDECK partition not found");
        return -1;
    }
    unsigned long flags = rw ? 0 : MS_RDONLY;
    if (mount(RR.data_dev, RR.data_mnt, "btrfs", flags, "subvolid=5") < 0) {
        rr_log("recovery: mount ARMDECK data failed: %s", strerror(errno));
        return -1;
    }
    RR.data_mounted = 1;
    return 0;
}

static int rr_mount_home(void)
{
    if (rr_is_mounted(RR_HOME_MNT)) { RR.home_mounted = 0; return 0; }
    if (!RR.data_dev[0]) {
        if (rr_find_boot_part("ARMDECK", RR.data_dev, sizeof(RR.data_dev)) != 0) return -1;
    }
    rr_mkdir_p(RR_HOME_MNT, 0755);
    if (mount(RR.data_dev, RR_HOME_MNT, "btrfs", 0, "subvol=@home,compress=zstd") < 0) {
        rr_log("recovery: mount home failed: %s", strerror(errno));
        return -1;
    }
    RR.home_mounted = 1;
    return 0;
}

static void rr_unmount_all(void)
{
    sync();
    if (RR.home_mounted && RR_HOME_MNT[0]) { umount(RR_HOME_MNT); RR.home_mounted = 0; }
    if (RR.data_mounted && RR.data_mnt[0]) { umount(RR.data_mnt); RR.data_mounted = 0; }
    if (RR.esp_mounted && RR.esp_mnt[0]) { umount(RR.esp_mnt); RR.esp_mounted = 0; }
}

static void rr_state_read_raw(const char *key, char *out, size_t n)
{
    out[0] = 0;
    char p[PATH_MAX], b[PATH_MAX];
    snprintf(p, sizeof(p), "%s/%s", RR.state_dir, key);
    snprintf(b, sizeof(b), "%s.bak", p);
    for (int i = 0; i < 2; i++) {
        char buf[256];
        if (rr_read_file(i ? b : p, buf, sizeof(buf)) <= 0) continue;
        rr_trim(buf);
        if (buf[0]) { snprintf(out, n, "%s", buf); return; }
    }
}

static int rr_state_load(void)
{
    snprintf(RR.state_dir, sizeof(RR.state_dir), "%s/armdeck-state", RR.esp_mnt);
    rr_state_read_raw("slot", RR.slot, sizeof(RR.slot));
    if (strcmp(RR.slot, "A") && strcmp(RR.slot, "B")) snprintf(RR.slot, sizeof(RR.slot), "A");
    rr_state_read_raw("prev_slot", RR.prev_slot, sizeof(RR.prev_slot));
    rr_state_read_raw("pending", RR.pending, sizeof(RR.pending));
    if (strcmp(RR.pending, "1")) snprintf(RR.pending, sizeof(RR.pending), "0");
    rr_state_read_raw("tries", RR.tries, sizeof(RR.tries));
    if (!RR.tries[0]) snprintf(RR.tries, sizeof(RR.tries), "0");
    rr_state_read_raw("language", RR.language, sizeof(RR.language));
    if (strcmp(RR.language, "en")) snprintf(RR.language, sizeof(RR.language), "zh");
    g_lang = !strcmp(RR.language, "en") ? 1 : 0;
    rr_state_read_raw("system-mode", RR.system_mode, sizeof(RR.system_mode));
    if (strcmp(RR.system_mode, "rw")) snprintf(RR.system_mode, sizeof(RR.system_mode), "ro");
    return 0;
}

static int rr_state_write_file(const char *key, const char *val)
{
    char p[PATH_MAX], b[PATH_MAX], buf[512];
    rr_mkdir_p(RR.state_dir, 0755);
    snprintf(p, sizeof(p), "%s/%s", RR.state_dir, key);
    snprintf(b, sizeof(b), "%s.bak", p);
    snprintf(buf, sizeof(buf), "%s\n", val);
    if (rr_write_atomic(p, buf) < 0) return -1;
    rr_write_atomic(b, buf);
    return 0;
}

static int rr_slot_ready(char slot)
{
    char p[PATH_MAX];
    struct stat st;
    snprintf(p, sizeof(p), "%s/system/ARMDECKSYS.%c", RR.data_mnt, slot);
    if (stat(p, &st) < 0 || st.st_size <= 0) return 0;
    snprintf(p, sizeof(p), "%s/@overlay%c", RR.data_mnt, slot);
    if (stat(p, &st) < 0 || !S_ISDIR(st.st_mode)) return 0;
    return 1;
}

static char rr_active_slot(void)
{
    char cur = RR.slot[0] ? RR.slot[0] : 'A';
    char other = cur == 'A' ? 'B' : 'A';
    if (rr_slot_ready(cur)) return cur;
    if (rr_slot_ready(other)) return other;
    return 0;
}

static int rr_file_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0) return 0;
    return (int)(st.st_size / 1024);
}

static int rr_json_get_str(const char *buf, const char *key, char *out, size_t n)
{
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    size_t o = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && o + 1 < n) {
            if (*p == '\\' && p[1]) p++;
            out[o++] = *p++;
        }
    } else {
        while (*p && *p != ',' && *p != '}' && *p != '\n' && o + 1 < n)
            out[o++] = *p++;
    }
    out[o] = 0;
    rr_trim(out);
    return o ? 0 : -1;
}

static int rr_manifest_has_boot(const char *path)
{
    char *buf = malloc(512 * 1024);
    if (!buf) return 0;
    int n = rr_read_file(path, buf, 512 * 1024);
    int has = 0;
    if (n > 0) {
        if (strstr(buf, "\"boot\"") || strstr(buf, "boot/")) has = 1;
    }
    free(buf);
    return has;
}

/* ---------------- UI helpers (direct state, no spec/choice files) -------- */
static void rr_ui_reset(void)
{
    snprintf(g_title, sizeof(g_title), "%s", ui_t("ArmDeck 恢复模式", "ArmDeck Recovery"));
    g_nstatus = 0;
    g_nitems = 0;
    g_nnotice = 0;
    g_modal = 0;
    g_top = 0;
    g_sel = 0;
    g_last_key = -1;
    snprintf(g_hint, sizeof(g_hint), "%s",
             ui_t("方向键 / 音量键  上下选择    A / 回车  确认    B / Esc  取消",
                  "D-PAD / VOL  Up Down    A / Enter  Select    B / Esc  Cancel"));
}

static void rr_add_status(const char *fmt, ...)
{
    if (g_nstatus >= MAX_STATUS) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status[g_nstatus], sizeof(g_status[0]), fmt, ap);
    va_end(ap);
    g_nstatus++;
}

static void rr_add_item(const char *id, const char *label,
                        const char *confirm, const char *confirm2, int red)
{
    if (g_nitems >= MAX_ITEMS) return;
    Item *it = &g_items[g_nitems++];
    memset(it, 0, sizeof(*it));
    snprintf(it->id, sizeof(it->id), "%s", id);
    snprintf(it->label, sizeof(it->label), "%s", label);
    if (confirm) snprintf(it->confirm, sizeof(it->confirm), "%s", confirm);
    if (confirm2) snprintf(it->confirm2, sizeof(it->confirm2), "%s", confirm2);
    it->red = red;
}

static void rr_notice_text(const char *text)
{
    g_nnotice = 0;
    const char *p = text ? text : "";
    while (*p && g_nnotice < MAX_NOTICE) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof(g_notice[0])) len = sizeof(g_notice[0]) - 1;
        memcpy(g_notice[g_nnotice], p, len);
        g_notice[g_nnotice][len] = 0;
        if (len) g_nnotice++;
        if (!nl) break;
        p = nl + 1;
    }
}

static int rr_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* Touch state (evdev multitouch / single touch). */
static int rr_touch_raw_x, rr_touch_raw_y;
static int rr_touch_start_x, rr_touch_start_y;
static int rr_touch_x, rr_touch_y;
static int rr_touch_down, rr_touch_moved;
static int rr_touch_tracking = -1;
static int rr_touch_max_x = 1080, rr_touch_max_y = 1920;

static int rr_abs_max(int fd, int code, int fallback)
{
    struct input_absinfo ai;
    if (ioctl(fd, EVIOCGABS(code), &ai) == 0 && ai.maximum > ai.minimum)
        return ai.maximum;
    return fallback;
}

static void rr_map_touch_to_logical(int raw_x, int raw_y, int *lx, int *ly)
{
    int phy_w = g_fb_xres > 0 ? g_fb_xres : g_W;
    int phy_h = g_fb_yres > 0 ? g_fb_yres : g_H;
    int fx = raw_x * (phy_w - 1) / (rr_touch_max_x > 0 ? rr_touch_max_x : phy_w);
    int fy = raw_y * (phy_h - 1) / (rr_touch_max_y > 0 ? rr_touch_max_y : phy_h);
    if (fx < 0) fx = 0;
    if (fy < 0) fy = 0;
    if (fx >= phy_w) fx = phy_w - 1;
    if (fy >= phy_h) fy = phy_h - 1;
    switch (g_rotate) {
    case 0:
        *lx = fx; *ly = fy; break;
    case 2:
        *lx = g_W - 1 - fx; *ly = g_H - 1 - fy; break;
    case 3:
        *lx = g_W - 1 - fy; *ly = fx; break;
    default: /* rotate 1 */
        *lx = fy; *ly = g_H - 1 - fx; break;
    }
    if (*lx < 0) *lx = 0;
    if (*ly < 0) *ly = 0;
    if (*lx >= g_W) *lx = g_W - 1;
    if (*ly >= g_H) *ly = g_H - 1;
}

static void rr_tap(int lx, int ly, int *chosen)
{
    if (g_modal == 1) {
        g_modal = 0;
        render();
        return;
    }
    if (g_modal == 2 || g_modal == 3) {
        for (int i = 0; i < g_rr_nmodal_hit; i++) {
            if (lx >= g_rr_modal_hit[i].x && lx < g_rr_modal_hit[i].x + g_rr_modal_hit[i].w &&
                ly >= g_rr_modal_hit[i].y && ly < g_rr_modal_hit[i].y + g_rr_modal_hit[i].h) {
                int btn = g_rr_modal_hit[i].btn;
                if (btn == 1) {
                    if (g_modal == 2 && g_items[g_modal_item].red) {
                        g_modal = 3;
                        g_modal_sel = 0;
                    } else {
                        *chosen = g_modal_item;
                        g_modal = 0;
                    }
                } else {
                    if (g_modal == 2 || g_modal == 3) g_modal_item = -1;
                    g_modal = 0;
                }
                render();
                return;
            }
        }
        return;
    }
    for (int i = 0; i < g_rr_nrow_hit; i++) {
        if (lx >= g_rr_row_hit[i].x && lx < g_rr_row_hit[i].x + g_rr_row_hit[i].w &&
            ly >= g_rr_row_hit[i].y && ly < g_rr_row_hit[i].y + g_rr_row_hit[i].h) {
            g_sel = g_rr_row_hit[i].item;
            activate_item(g_sel, chosen);
            render();
            return;
        }
    }
}

static void rr_touch_set_moved(void)
{
    int dx = rr_touch_x - rr_touch_start_x;
    int dy = rr_touch_y - rr_touch_start_y;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > 34 || dy > 34) rr_touch_moved = 1;
}

static void rr_pump_events(int timeout_ms, int *chosen)
{
    if (g_ndevs == 0) open_devs();
    if (g_ndevs == 0) {
        usleep((useconds_t)timeout_ms * 1000);
        return;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    int maxfd = -1;
    for (int i = 0; i < g_ndevs; i++) {
        FD_SET(g_devs[i], &rfds);
        if (g_devs[i] > maxfd) maxfd = g_devs[i];
    }
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = select(maxfd + 1, &rfds, NULL, NULL, &tv);
    if (rc <= 0) return;
    for (int i = 0; i < g_ndevs; i++) {
        if (!FD_ISSET(g_devs[i], &rfds)) continue;
        int fd = g_devs[i];
        struct input_event ev;
        while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_KEY && ev.value == 1) {
                if (ev.code == BTN_TOUCH) {
                    rr_touch_down = 1;
                    rr_touch_moved = 0;
                    rr_touch_start_x = rr_touch_x;
                    rr_touch_start_y = rr_touch_y;
                } else {
                    handle_key(ev.code, chosen);
                }
            } else if (ev.type == EV_KEY && ev.value == 0 && ev.code == BTN_TOUCH) {
                if (rr_touch_down) {
                    rr_touch_down = 0;
                    if (!rr_touch_moved && chosen && *chosen < 0) {
                        int lx, ly;
                        rr_map_touch_to_logical(rr_touch_x, rr_touch_y, &lx, &ly);
                        rr_tap(lx, ly, chosen);
                    }
                }
            } else if (ev.type == EV_ABS) {
                if (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X) {
                    rr_touch_max_x = rr_abs_max(fd, ev.code, rr_touch_max_x);
                    rr_touch_raw_x = ev.value;
                    rr_touch_x = ev.value;
                } else if (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y) {
                    rr_touch_max_y = rr_abs_max(fd, ev.code, rr_touch_max_y);
                    rr_touch_raw_y = ev.value;
                    rr_touch_y = ev.value;
                } else if (ev.code == ABS_MT_TRACKING_ID) {
                    if (ev.value >= 0) {
                        rr_touch_tracking = ev.value;
                        rr_touch_down = 1;
                        rr_touch_moved = 0;
                        rr_touch_start_x = rr_touch_x;
                        rr_touch_start_y = rr_touch_y;
                    } else if (rr_touch_down) {
                        rr_touch_tracking = -1;
                        rr_touch_down = 0;
                        if (!rr_touch_moved && chosen && *chosen < 0) {
                            int lx, ly;
                            rr_map_touch_to_logical(rr_touch_x, rr_touch_y, &lx, &ly);
                            rr_tap(lx, ly, chosen);
                        }
                    }
                } else if (ev.code == ABS_HAT0Y) {
                    if (ev.value < 0) handle_key(KEY_UP, chosen);
                    else if (ev.value > 0) handle_key(KEY_DOWN, chosen);
                } else if (ev.code == ABS_HAT0X) {
                    if (ev.value < 0) handle_key(KEY_LEFT, chosen);
                    else if (ev.value > 0) handle_key(KEY_RIGHT, chosen);
                }
                if (rr_touch_down && (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X ||
                                      ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y))
                    rr_touch_set_moved();
            }
        }
    }
}

static void rr_wait_notice(void)
{
    render();
    open_devs();
    int guard = 0;
    while (g_modal == 1) {
        int c = -1;
        rr_pump_events(100, &c);
        if (g_ndevs == 0) {
            usleep(80 * 1000);
            if (++guard % 5 == 0) open_devs();
        }
    }
    close_devs();
    render();
}

static void rr_notice(const char *text)
{
    rr_notice_text(text);
    g_modal = 1;
    rr_wait_notice();
}

static int rr_wait_choice(void)
{
    int chosen = -1;
    render();
    open_devs();
    int guard = 0;
    while (chosen < 0) {
        rr_pump_events(100, &chosen);
        if (g_ndevs == 0) {
            usleep(80 * 1000);
            if (++guard % 5 == 0) open_devs();
        }
    }
    close_devs();
    return chosen;
}

static void rr_reboot_sys(int poweroff)
{
    rr_unmount_all();
    sync();
    if (poweroff) reboot(RB_POWER_OFF);
    else reboot(RB_AUTOBOOT);
    for (;;) pause();
}

/* ---------------- update progress ---------------- */
static void rr_draw_progress_once(void)
{
    char title[256] = "正在更新", phase[256] = "准备中", detail[512] = "";
    char state[32] = "running", error[512] = "";
    int percent = 0;
    read_progress_fields(RR_PROGRESS_FILE, title, sizeof(title), phase, sizeof(phase),
                         &percent, detail, sizeof(detail), state, sizeof(state),
                         error, sizeof(error));
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    draw_background();
    int th = ui_body_font();
    int title_th = th + 12;
    if (title_th > 52) title_th = 52;
    int mx = g_W / 8; if (mx < 48) mx = 48;
    int cw = g_W - mx * 2;
    int y = g_H / 5;
    draw_text(title, mx, y, title_th, col_rgb(230, 237, 245));
    y += title_th + th;
    draw_text(phase, mx, y, th, col_rgb(154, 166, 184));
    y += th * 2;
    int panel_h = th * 10;
    fill_round_rect(mx - 1, y - 1, cw + 2, panel_h + 2, 18, col_rgb(42, 48, 66));
    fill_round_rect(mx, y, cw, panel_h, 17, col_rgb(26, 30, 42));
    int pad = th;
    int bar_x = mx + pad, bar_y = y + pad + th;
    int bar_w = cw - pad * 2, bar_h = th < 24 ? 24 : th;
    fill_round_rect(bar_x, bar_y, bar_w, bar_h, bar_h / 2, col_rgb(35, 40, 56));
    int fill_w = bar_w * percent / 100;
    if (fill_w > 0) {
        if (fill_w < bar_h) fill_w = bar_h;
        fill_round_rect(bar_x, bar_y, fill_w, bar_h, bar_h / 2, col_rgb(77, 139, 255));
    }
    char pctxt[32];
    snprintf(pctxt, sizeof(pctxt), "%d%%", percent);
    draw_text_centered(pctxt, g_W / 2, bar_y + bar_h + th / 2, th + 8, col_rgb(230, 237, 245));
    if (!strcmp(state, "error") && error[0])
        draw_text_clipped(error, mx, y + panel_h + th, th, cw, col_rgb(255, 107, 107));
    else if (detail[0])
        draw_text_clipped(detail, mx, y + panel_h + th, th, cw, col_rgb(154, 166, 184));
    draw_text_centered(ui_t("请勿断电或拔出存储设备", "Do not power off"),
                       g_W / 2, g_H - th * 3, th, col_rgb(154, 166, 184));
    flush_fb();
}

/* ---------------- state/UI model builders ---------------- */
static const char *rr_size_str(int kib, char *buf, size_t n)
{
    if (kib >= 1048576) snprintf(buf, n, "%d.%d GiB", kib / 1048576, (kib % 1048576) * 10 / 1048576);
    else if (kib >= 1024) snprintf(buf, n, "%d MiB", (kib + 1023) / 1024);
    else snprintf(buf, n, "%d KiB", kib);
    return buf;
}

static void rr_reason_text(char *out, size_t n)
{
    const char *raw = RR.reason[0] ? RR.reason : "user request";
    if (!strcmp(raw, "user request")) snprintf(out, n, "%s", ui_t("用户请求", "user request"));
    else if (strstr(raw, "update-request")) snprintf(out, n, "%s", ui_t("系统更新请求", "update request"));
    else if (strstr(raw, "mount failed")) {
        const char *p = strstr(raw, ": ");
        snprintf(out, n, "%s%s", ui_t("挂载失败：", "mount failed: "), p ? p + 2 : raw);
    } else if (strstr(raw, "boot-failed")) snprintf(out, n, "%s", ui_t("连续启动失败", "boot failed"));
    else snprintf(out, n, "%s", raw);
}

static int rr_has_update_request(void)
{
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/update-request.json", RR.state_dir);
    return access(p, F_OK) == 0;
}

static void rr_build_menu(void)
{
    rr_ui_reset();
    char active = rr_active_slot();
    char size_a[64], size_b[64], other_size[64], tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s/system/ARMDECKSYS.A", RR.data_mnt);
    rr_size_str(rr_file_size(tmp), size_a, sizeof(size_a));
    snprintf(tmp, sizeof(tmp), "%s/system/ARMDECKSYS.B", RR.data_mnt);
    rr_size_str(rr_file_size(tmp), size_b, sizeof(size_b));
    int has_a = rr_slot_ready('A'), has_b = rr_slot_ready('B');
    char esp_path[PATH_MAX];
    snprintf(esp_path, sizeof(esp_path), "%s/ARMDECK", RR.esp_mnt);
    int esp_cur = access(esp_path, F_OK) == 0;
    snprintf(esp_path, sizeof(esp_path), "%s/ARMDECK.prev", RR.esp_mnt);
    int esp_prev = access(esp_path, F_OK) == 0;
    char reason_txt[256];
    rr_reason_text(reason_txt, sizeof(reason_txt));
    if (has_a && has_b)
        rr_add_status("%s A/B · %s @overlay%c · %s %s · %s %s/%s", ui_t("系统层", "overlay"),
                      ui_t("当前", "current"), active ? active : 'A',
                      ui_t("槽位", "slot"), rr_active_slot() ? (char[]){rr_active_slot(),0} : "?",
                      ui_t("待确认/尝试", "pending/tries"), RR.pending, RR.tries);
    else if (has_a)
        rr_add_status("%s %s · %s @overlayA · %s %s · %s %s/%s", ui_t("系统层", "overlay"),
                      ui_t("仅 A 槽可用", "single slot A"), ui_t("当前", "current"),
                      ui_t("槽位", "slot"), "A",
                      ui_t("待确认/尝试", "pending/tries"), RR.pending, RR.tries);
    else if (has_b)
        rr_add_status("%s %s · %s @overlayB · %s %s · %s %s/%s", ui_t("系统层", "overlay"),
                      ui_t("仅 B 槽可用", "single slot B"), ui_t("当前", "current"),
                      ui_t("槽位", "slot"), "B",
                      ui_t("待确认/尝试", "pending/tries"), RR.pending, RR.tries);
    else
        rr_add_status("%s: %s", ui_t("系统层", "overlay"), ui_t("无可用槽位", "no usable slot"));
    rr_add_status("%s: %s=%s, %s=%s · ADB %s", ui_t("启动分区", "esp"),
                  ui_t("当前", "current"), esp_cur ? ui_t("有", "yes") : ui_t("无", "no"),
                  ui_t("上一版", "previous"), esp_prev ? ui_t("有", "yes") : ui_t("无", "no"),
                  ui_t("可用", "available"));
    rr_add_status("%s: %s", ui_t("原因", "reason"), reason_txt);
    (void)size_a; (void)size_b;

    rr_add_item("continue", ui_t("继续启动", "Continue boot"), NULL, NULL, 0);
    rr_add_item("slot", ui_t("切换系统层槽位（A / B）", "Switch overlay slot (A / B)"), NULL, NULL, 0);
    char confirm_roll[768];
    snprintf(confirm_roll, sizeof(confirm_roll), "%s",
             ui_t("将交换 ESP 的 ARMDECK.prev 并切换到另一个系统层槽位，然后重启。",
                  "Roll back ESP ARMDECK.prev and active overlay slot, then reboot."));
    rr_add_item("rollback", ui_t("回滚到上一版（启动文件 + 系统层）", "Roll back last update (boot + overlay)"),
                confirm_roll, NULL, 0);
    rr_add_item("offline", ui_t("扫描离线更新（home 目录 / USB / SD）", "Scan offline update (home dirs / USB / SD)"),
                NULL, NULL, 0);
    char confirm_reset[768];
    snprintf(confirm_reset, sizeof(confirm_reset), "%s",
             ui_t("将清空当前系统层的 upper/work。/home 和另一个系统层槽位会保留，同时清除启动待确认计数。",
                  "Erase active overlay upper/work. /home and the other overlay slot are preserved. Boot pending/tries will be cleared."));
    rr_add_item("reset_overlay", ui_t("重置当前系统层（保留 /home）", "Reset active overlay (keep /home)"),
                confirm_reset, NULL, 0);
    char other = active == 'A' ? 'B' : (active == 'B' ? 'A' : (rr_slot_ready('A') ? 'A' : 'B'));
    snprintf(tmp, sizeof(tmp), "%s/system/ARMDECKSYS.%c", RR.data_mnt, other);
    int other_kib = rr_file_size(tmp);
    rr_size_str(other_kib, other_size, sizeof(other_size));
    char confirm_del[1024], confirm_del2[1024];
    if (rr_has_update_request() || !strcmp(RR.pending, "1")) {
        snprintf(confirm_del, sizeof(confirm_del), "%s",
                 ui_t("有未完成的更新请求，请先清除/取消更新后再删除。",
                      "An update request is pending; clear/cancel the update before deleting."));
        snprintf(confirm_del2, sizeof(confirm_del2), "%s", confirm_del);
    } else if (active) {
        snprintf(confirm_del, sizeof(confirm_del), "%s %c%s",
                 ui_t("已确认当前正常使用槽位", "Confirmed active healthy slot"), active,
                 ui_t("。将删除另一槽的系统镜像与持久层文件，删除后无法回滚或切换；/home、/var、/etc 共享数据保留。",
                      ". This deletes the other slot's system/persistent layer; /home, /var and /etc are preserved."));
        snprintf(confirm_del2, sizeof(confirm_del2), "%s %c：%s",
                 ui_t("再次确认：永久删除槽", "Confirm again: permanently delete slot"), other,
                 ui_t("删除后无法回滚。", "No rollback after deletion."));
    } else {
        snprintf(confirm_del, sizeof(confirm_del), "%s",
                 ui_t("无法确认当前正常使用的槽位，删除操作将被拒绝。",
                      "Cannot confirm the active healthy slot; deletion refused."));
        snprintf(confirm_del2, sizeof(confirm_del2), "%s", confirm_del);
    }
    rr_add_item("delete_other_slot", ui_t("删除另一槽的系统和持久层文件", "Delete other slot's system + persistent layer files"),
                confirm_del, confirm_del2, 1);
    rr_add_item("clear_pending", ui_t("清除启动待确认 / 尝试计数", "Clear boot pending / tries"), NULL, NULL, 0);
    rr_add_item("logs", ui_t("导出恢复日志到 ESP / USB", "Export recovery logs to ESP / USB"), NULL, NULL, 0);
    rr_add_item("shell", ui_t("打开 USB 串口终端（ADB 保持可用）", "Open USB serial shell (ADB stays on)"), NULL, NULL, 0);
    rr_add_item("language", !strcmp(RR.language, "zh") ? "切换语言：English" : "Switch language: 中文",
                NULL, NULL, 0);
    rr_add_item("reboot", ui_t("重启", "Reboot"), NULL, NULL, 0);
    rr_add_item("poweroff", ui_t("关机", "Power off"), NULL, NULL, 0);

    int default_idx = 0;
    if (strstr(RR.reason, "boot-failed") || strstr(RR.reason, "pending") || strstr(RR.reason, "mount failed"))
        default_idx = 2; /* rollback */
    g_sel = default_idx;
}

static void rr_build_complete_menu(const char *kind, const char *version, const char *slot)
{
    rr_ui_reset();
    snprintf(g_title, sizeof(g_title), "%s", ui_t("更新完成", "Update Complete"));
    rr_add_status("%s: %s", ui_t("更新版本", "Version"), version && *version ? version : "unknown");
    rr_add_status("%s: %s", ui_t("目标槽位", "Target slot"), slot && *slot ? slot : (rr_active_slot() ? (char[]){rr_active_slot(),0} : "?"));
    if (!strcmp(kind, "boot")) {
        rr_add_status("%s", ui_t("更新包含 boot/initramfs 组件，必须重启才能生效。",
                                 "Update includes boot/initramfs components; a restart is required."));
        rr_add_status("%s", ui_t("请按 A / 回车确认重启；当前不会自动重启。",
                                 "Press A / Enter to confirm restart; auto-reboot is disabled."));
        rr_add_item("reboot", ui_t("立即重启", "Restart now"), NULL, NULL, 0);
        snprintf(g_hint, sizeof(g_hint), "%s", ui_t("A / 回车  确认重启（必须重启）", "A / Enter  Confirm restart (required)"));
        g_sel = 0;
    } else if (!strcmp(kind, "image")) {
        rr_add_status("%s", ui_t("整卡镜像已写入；需要重启进入新镜像。",
                                 "Full-card image written; a restart is required to boot the new image."));
        rr_add_status("%s", ui_t("请选择：立即重启，或返回 Recovery；当前不会自动重启。",
                                 "Choose: restart now, or return to Recovery (no auto-reboot)."));
        rr_add_item("reboot", ui_t("立即重启", "Restart now"), NULL, NULL, 0);
        rr_add_item("stay_recovery", ui_t("返回 Recovery", "Return to Recovery"), NULL, NULL, 0);
        snprintf(g_hint, sizeof(g_hint), "%s", ui_t("方向键选择   A / 回车 确认", "D-PAD Select    A / Enter Confirm"));
        g_sel = 0;
    } else {
        rr_add_status("%s", ui_t("仅系统镜像（ARMDECKSYS）已写入并通过校验。",
                                 "System image (ARMDECKSYS) written and verified."));
        rr_add_status("%s", ui_t("请选择：立刻启动新系统，或返回 Recovery；当前不会自动重启。",
                                 "Choose: boot the new system now, or return to Recovery (no auto-reboot)."));
        rr_add_item("continue_boot", ui_t("立刻启动新系统", "Boot new system now"), NULL, NULL, 0);
        rr_add_item("stay_recovery", ui_t("返回 Recovery", "Return to Recovery"), NULL, NULL, 0);
        snprintf(g_hint, sizeof(g_hint), "%s", ui_t("方向键选择   A / 回车 确认", "D-PAD Select    A / Enter Confirm"));
        g_sel = 0;
    }
}

/* ---------------- actions ---------------- */
static void rr_action_slot(void)
{
    rr_state_load();
    char active = rr_active_slot();
    if (!active) { rr_notice(ui_t("无法确认当前正常使用的槽位。", "Cannot confirm active slot.")); return; }
    char target = active == 'A' ? 'B' : 'A';
    if (!rr_slot_ready(target)) { rr_notice(ui_t("目标槽的系统镜像不存在。", "Target slot rootfs missing.")); return; }
    char val[2] = { target, 0 };
    rr_state_write_file("slot", val);
    rr_state_write_file("pending", "0");
    rr_state_write_file("tries", "0");
    sync();
    rr_state_load();
    rr_notice(ui_t("已在内存中切换槽位；重启后生效。", "Slot switched; takes effect on next boot."));
}

static void rr_action_rollback(void)
{
    rr_state_load();
    char active = rr_active_slot();
    if (!active) { rr_notice(ui_t("无法确认当前正常使用的槽位，已取消回滚。", "Cannot confirm active slot; rollback cancelled.")); return; }
    char target = active == 'A' ? 'B' : 'A';
    if (!rr_slot_ready(target)) { rr_notice(ui_t("目标槽的系统镜像不存在，无法回滚。", "Target slot rootfs missing; cannot roll back.")); return; }
    char ar[PATH_MAX], prev[PATH_MAX], tmp[PATH_MAX];
    snprintf(ar, sizeof(ar), "%s/ARMDECK", RR.esp_mnt);
    snprintf(prev, sizeof(prev), "%s/ARMDECK.prev", RR.esp_mnt);
    snprintf(tmp, sizeof(tmp), "%s/ARMDECK.rollback-tmp", RR.esp_mnt);
    int esp_ok = 1;
    if (access(ar, F_OK) == 0 && access(prev, F_OK) == 0) {
        rr_rm_rf(tmp);
        if (rename(ar, tmp) < 0 || rename(prev, ar) < 0) {
            rr_notice(ui_t("切换 ESP 启动文件失败。", "Failed to swap ESP boot files."));
            rename(tmp, ar);
            return;
        }
        rename(tmp, prev);
        sync();
    } else if (access(prev, F_OK) != 0) {
        esp_ok = 0;
    }
    (void)esp_ok;
    char tgt[2] = { target, 0 }, act[2] = { active, 0 };
    rr_state_write_file("slot", tgt);
    rr_state_write_file("prev_slot", act);
    rr_state_write_file("pending", "0");
    rr_state_write_file("tries", "0");
    sync();
    rr_reboot_sys(0);
}

static void rr_action_reset_overlay(void)
{
    rr_state_load();
    char active = rr_active_slot();
    if (!active) { rr_notice(ui_t("无法确认当前正常使用的槽位，已取消重置。", "Cannot confirm active slot; reset cancelled.")); return; }
    char up[PATH_MAX], wk[PATH_MAX];
    snprintf(up, sizeof(up), "%s/@overlay%c/upper", RR.data_mnt, active);
    snprintf(wk, sizeof(wk), "%s/@overlay%c/work", RR.data_mnt, active);
    if (rr_rm_rf(up) < 0 || rr_rm_rf(wk) < 0 || rr_mkdir_p(up, 0755) < 0 || rr_mkdir_p(wk, 0755) < 0) {
        rr_notice(ui_t("清空当前 overlay 失败。", "Failed to reset active overlay."));
        return;
    }
    rr_state_write_file("pending", "0");
    rr_state_write_file("tries", "0");
    sync();
    rr_state_load();
    rr_notice(ui_t("已重置当前 overlay，/home 已保留。", "Active overlay reset; /home preserved."));
}

static void rr_action_delete_other_slot(void)
{
    rr_state_load();
    if (rr_has_update_request() || !strcmp(RR.pending, "1")) {
        rr_notice(ui_t("有未完成的更新请求，请先清除/取消更新后再删除。",
                       "An update request is pending; clear it first."));
        return;
    }
    char active = rr_active_slot();
    if (!active) { rr_notice(ui_t("无法确认当前正常使用的槽位，已取消删除。", "Cannot confirm active slot; delete cancelled.")); return; }
    char other = active == 'A' ? 'B' : 'A';
    char img[PATH_MAX], up[PATH_MAX], wk[PATH_MAX];
    snprintf(img, sizeof(img), "%s/system/ARMDECKSYS.%c", RR.data_mnt, other);
    snprintf(up, sizeof(up), "%s/@overlay%c/upper", RR.data_mnt, other);
    snprintf(wk, sizeof(wk), "%s/@overlay%c/work", RR.data_mnt, other);
    int freed = rr_file_size(img);
    unlink(img);
    rr_rm_rf(up); rr_rm_rf(wk);
    rr_mkdir_p(up, 0755); rr_mkdir_p(wk, 0755);
    rr_state_load();
    if (!strcmp(RR.prev_slot, (char[]){other, 0})) {
        rr_state_write_file("prev_slot", "none");
    }
    if (strcmp(RR.slot, (char[]){active, 0})) {
        rr_state_write_file("slot", (char[]){active, 0});
    }
    sync();
    rr_state_load();
    char msg[256];
    snprintf(msg, sizeof(msg), "%s %c (%d MiB). %s",
             ui_t("已删除另一槽的系统与持久层文件：槽", "Deleted other slot system/persistent files: slot"), other,
             freed / 1024,
             ui_t("/home、/var、/etc 共享数据保留。", "/home, /var, /etc preserved."));
    rr_notice(msg);
}

static void rr_action_clear_pending(void)
{
    rr_state_load();
    rr_state_write_file("pending", "0");
    rr_state_write_file("tries", "0");
    sync();
    rr_state_load();
    rr_notice(ui_t("启动待确认 / 尝试计数已清除。", "Boot pending / tries cleared."));
}

static void rr_action_offline(void)
{
    rr_mount_home();
    char msg[4096];
    size_t used = 0;
    int found = 0;
    DIR *hd = opendir("/home");
    if (hd) {
        struct dirent *e;
        while ((e = readdir(hd)) != NULL) {
            if (e->d_name[0] == '.') continue;
            char dir[PATH_MAX];
            snprintf(dir, sizeof(dir), "/home/%s/armdeckupd", e->d_name);
            DIR *ud = opendir(dir);
            if (!ud) continue;
            struct dirent *ue;
            while ((ue = readdir(ud)) != NULL) {
                if (strncmp(ue->d_name, "armdeck-offline-", 16) &&
                    strcmp(ue->d_name, "manifest.json")) continue;
                if (used + 200 < sizeof(msg)) {
                    used += (size_t)snprintf(msg + used, sizeof(msg) - used,
                                             "%s\n/home/%s/armdeckupd/%s", found ? "" : "",
                                             e->d_name, ue->d_name);
                }
                found++;
            }
            closedir(ud);
        }
        closedir(hd);
    }
    char out[4400];
    if (found) {
        snprintf(out, sizeof(out), "%s (%d)\n%s", ui_t("发现离线更新源：", "Found offline sources:"), found, msg);
    } else {
        snprintf(out, sizeof(out), "%s\n%s",
                 ui_t("未发现离线更新包。", "No offline update bundle found."),
                 ui_t("请将离线包放到 /home/<用户>/armdeckupd 或插入 U 盘后重试。",
                      "Place bundles in /home/<user>/armdeckupd or insert USB, then retry."));
    }
    rr_notice(out);
}

static void rr_action_logs(void)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/ARMDECK/RECOVERY.log", RR.esp_mnt);
    char buf[8192];
    char reason_txt[256];
    rr_reason_text(reason_txt, sizeof(reason_txt));
    int n = snprintf(buf, sizeof(buf),
                     "ArmDeck Recovery log\nreason: %s\nslot: %s\nprev_slot: %s\npending: %s\ntries: %s\nlanguage: %s\nsystem-mode: %s\n",
                     reason_txt, RR.slot, RR.prev_slot, RR.pending, RR.tries,
                     RR.language, RR.system_mode);
    FILE *upd = fopen("/tmp/update.log", "rb");
    if (upd) {
        size_t r = fread(buf + n, 1, sizeof(buf) - (size_t)n - 1, upd);
        n += (int)r;
        fclose(upd);
    }
    buf[n] = 0;
    if (rr_write_atomic(path, buf) == 0) {
        rr_notice(ui_t("已导出恢复日志：ESP 的 ARMDECK/RECOVERY.log", "Recovery log saved to ESP ARMDECK/RECOVERY.log"));
    } else {
        rr_notice(ui_t("写入恢复日志失败。", "Failed to write recovery log."));
    }
}

static void rr_action_shell(void)
{
    int tty = open("/dev/ttyGS0", O_RDWR | O_CLOEXEC);
    if (tty < 0) {
        rr_notice(ui_t("未找到 /dev/ttyGS0 串口终端；仍可通过 ADB 使用 shell。",
                       "No /dev/ttyGS0 serial terminal; ADB shell remains available."));
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(tty, 0); dup2(tty, 1); dup2(tty, 2);
        close(tty);
        execl("/bin/busybox", "busybox", "sh", "-i", (char *)NULL);
        execl("/bin/sh", "sh", "-i", (char *)NULL);
        _exit(127);
    }
    close(tty);
    if (pid > 0) waitpid(pid, NULL, 0);
    g_modal = 0;
}

static void rr_action_language(void)
{
    snprintf(RR.language, sizeof(RR.language), "%s", !strcmp(RR.language, "zh") ? "en" : "zh");
    g_lang = !strcmp(RR.language, "en") ? 1 : 0;
    rr_state_write_file("language", RR.language);
    sync();
}

/* ---------------- update orchestration ---------------- */
static void rr_setenv(const char *k, const char *v)
{
    if (v && *v) setenv(k, v, 1);
}

static int rr_run_update_flow(void)
{
    char req_path[PATH_MAX], req[8192];
    snprintf(req_path, sizeof(req_path), "%s/update-request.json", RR.state_dir);
    if (rr_read_file(req_path, req, sizeof(req)) <= 0) {
        rr_notice(ui_t("未找到更新请求。", "Update request not found."));
        return RR_STAY;
    }
    char mode[32] = "", version[64] = "", target[8] = "", source_dir[PATH_MAX] = "", source_name[256] = "";
    rr_json_get_str(req, "mode", mode, sizeof(mode));
    rr_json_get_str(req, "version", version, sizeof(version));
    rr_json_get_str(req, "target_slot", target, sizeof(target));
    rr_json_get_str(req, "source_dir", source_dir, sizeof(source_dir));
    rr_json_get_str(req, "source_name", source_name, sizeof(source_name));
    char manifest[PATH_MAX];
    snprintf(manifest, sizeof(manifest), "%s/%s/manifest.json", RR.data_mnt, source_dir);
    if (!mode[0] || access(manifest, R_OK) != 0) {
        rr_notice(ui_t("找不到已暂存的更新包。", "Staged update package not found."));
        return RR_STAY;
    }
    rr_state_load();
    unlink(RR_PROGRESS_FILE);
    unlink(RR_RESULT_FILE);
    pid_t pid = fork();
    if (pid == 0) {
        int log = open(RR_LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (log >= 0) { dup2(log, 1); dup2(log, 2); close(log); }
        rr_setenv("ARMDECK_UPDATE_SCHEMA", "1");
        rr_setenv("ARMDECK_UPDATE_STAGE", "recovery");
        rr_setenv("ARMDECK_UPDATE_MODE", mode);
        rr_setenv("ARMDECK_UPDATE_VERSION", version);
        rr_setenv("ARMDECK_HELPER", "/bin/armdeck-update");
        rr_setenv("ARMDECK_ESP_MNT", RR.esp_mnt);
        rr_setenv("ARMDECK_STATE_DIR", RR.state_dir);
        rr_setenv("ARMDECK_DATA_TOP", RR.data_mnt);
        rr_setenv("ARMDECK_USB_MNT", RR_USB_MNT);
        rr_setenv("ARMDECK_SLOT", RR.slot);
        rr_setenv("ARMDECK_TARGET_SLOT", target);
        char updir[PATH_MAX];
        snprintf(updir, sizeof(updir), "%s/%s", RR.data_mnt, source_dir);
        rr_setenv("ARMDECK_UPDATE_DIR", updir);
        rr_setenv("ARMDECK_UPDATE_MANIFEST", manifest);
        rr_setenv("ARMDECK_PROGRESS_FILE", RR_PROGRESS_FILE);
        rr_setenv("ARMDECK_RESULT_FILE", RR_RESULT_FILE);
        rr_setenv("ARMDECK_LOG_FILE", RR_LOG_FILE);
        execl("/bin/armdeck-update", "armdeck-update", "apply", manifest, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        rr_notice(ui_t("无法启动更新执行器。", "Failed to start update engine."));
        return RR_STAY;
    }
    int status = 0;
    for (;;) {
        rr_draw_progress_once();
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0) break;
        usleep(100000);
    }
    char res[4096];
    if (rr_read_file(RR_RESULT_FILE, res, sizeof(res)) <= 0) res[0] = 0;
    char rstatus[32] = "", rerr[512] = "", rslot[16] = "";
    rr_json_get_str(res, "status", rstatus, sizeof(rstatus));
    if (!rstatus[0]) {
        /* result file is key=value format, not JSON: copy only the value
         * on that line, not the rest of the multi-line file. */
        const char *p = strstr(res, "status=");
        if (p) {
            p += 7;
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < sizeof(rstatus))
                rstatus[i] = p[i], i++;
            rstatus[i] = 0;
            rr_trim(rstatus);
        }
        p = strstr(res, "error=");
        if (p) {
            p += 6;
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < sizeof(rerr))
                rerr[i] = p[i], i++;
            rerr[i] = 0;
            rr_trim(rerr);
        }
        p = strstr(res, "next_slot=");
        if (!p) p = strstr(res, "slot=");
        if (p) {
            p += strstr(res, "next_slot=") == p ? 10 : 5;
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < sizeof(rslot))
                rslot[i] = p[i], i++;
            rslot[i] = 0;
            rr_trim(rslot);
        }
    } else {
        rr_json_get_str(res, "error", rerr, sizeof(rerr));
        rr_json_get_str(res, "slot", rslot, sizeof(rslot));
    }
    int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (rc != 0 || strcmp(rstatus, "ok")) {
        char msg[768];
        snprintf(msg, sizeof(msg), "%s:\n%s", ui_t("系统更新失败", "System update failed"),
                 rerr[0] ? rerr : ui_t("更新执行失败", "Update failed"));
        unlink(req_path);
        char bak[PATH_MAX];
        snprintf(bak, sizeof(bak), "%s.bak", req_path);
        unlink(bak);
        rr_notice(msg);
        return RR_STAY;
    }
    unlink(req_path);
    char bak[PATH_MAX];
    snprintf(bak, sizeof(bak), "%s.bak", req_path);
    unlink(bak);
    sync();
    char kind[16] = "armdecksys";
    if (!strcmp(mode, "esp")) snprintf(kind, sizeof(kind), "boot");
    else if (!strcmp(mode, "image")) snprintf(kind, sizeof(kind), "image");
    else if (rr_manifest_has_boot(manifest)) snprintf(kind, sizeof(kind), "boot");
    rr_state_load();
    rr_build_complete_menu(kind, version, target[0] ? target : RR.slot);
    int choice = rr_wait_choice();
    const char *id = (choice >= 0 && choice < g_nitems) ? g_items[choice].id : "reboot";
    if (!strcmp(kind, "boot")) return RR_REBOOT;
    if (!strcmp(kind, "image")) {
        if (!strcmp(id, "stay_recovery")) return RR_STAY;
        return RR_REBOOT;
    }
    if (!strcmp(id, "continue_boot")) return RR_BOOT;
    return RR_STAY;
}

static int rr_menu_loop(void)
{
    for (;;) {
        rr_state_load();
        rr_build_menu();
        int choice = rr_wait_choice();
        if (choice < 0 || choice >= g_nitems) continue;
        const char *id = g_items[choice].id;
        if (!strcmp(id, "continue")) return RR_BOOT;
        if (!strcmp(id, "slot")) rr_action_slot();
        else if (!strcmp(id, "rollback")) rr_action_rollback();
        else if (!strcmp(id, "offline")) rr_action_offline();
        else if (!strcmp(id, "reset_overlay")) rr_action_reset_overlay();
        else if (!strcmp(id, "delete_other_slot")) rr_action_delete_other_slot();
        else if (!strcmp(id, "clear_pending")) rr_action_clear_pending();
        else if (!strcmp(id, "logs")) rr_action_logs();
        else if (!strcmp(id, "shell")) rr_action_shell();
        else if (!strcmp(id, "language")) rr_action_language();
        else if (!strcmp(id, "reboot")) { rr_unmount_all(); rr_reboot_sys(0); }
        else if (!strcmp(id, "poweroff")) { rr_unmount_all(); rr_reboot_sys(1); }
        if (!RR.esp_mounted && !RR.data_mounted) {
            if (rr_mount_esp(1) < 0 || rr_mount_data(1) < 0) return RR_BOOT;
        }
    }
}

static int rr_run_main(const char *reason, int rotate)
{
    memset(&RR, 0, sizeof(RR));
    snprintf(RR.reason, sizeof(RR.reason), "%s", reason ? reason : "user request");
    if (load_font("/") != 0) {
        rr_log("recovery: failed to load font");
        return 1;
    }
    g_rotate = rotate;
    if (init_fb() != 0) {
        rr_log("recovery: failed to init framebuffer");
        return 1;
    }
    if (rr_mount_esp(1) < 0 || rr_mount_data(1) < 0) {
        rr_log("recovery: failed to mount ESP/data");
        return 1;
    }
    rr_state_load();
    rr_mount_home();
    int rc;
    if (rr_has_update_request()) {
        rc = rr_run_update_flow();
        if (rc == RR_BOOT) { rr_unmount_all(); return 0; }
        if (rc == RR_REBOOT) rr_reboot_sys(0);
        if (rc == RR_POWEROFF) rr_reboot_sys(1);
    }
    rc = rr_menu_loop();
    rr_unmount_all();
    return rc == RR_BOOT ? 0 : 0;
}

#endif /* ARMDECK_RECOVERY_RUN_H */
