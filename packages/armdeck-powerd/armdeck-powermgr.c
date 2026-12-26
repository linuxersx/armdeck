// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 ArmDeck
/*
 * armdeck-powermgr — ArmDeck 多机型电源与性能调节后端。
 * armdeck-powermgr — ArmDeck multi-device power and performance tuning backend.
 *
 * 两部分：
 * Two parts:
 *   --system   root 常驻服务，独占 CPU/GPU/TDP 控制，在系统总线暴露
 *   --system   root daemon service, exclusively owns CPU/GPU/TDP control, exposes on the system bus
 *              org.armdeck.PowerManager1；
 *              org.armdeck.PowerManager1;
 *   --session  以桌面用户运行，在会话总线冒充 SteamOS 的
 *   --session  runs as the desktop user, impersonates SteamOS's
 *              com.steampowered.SteamOSManager1，把 Steam QAM 的
 *              com.steampowered.SteamOSManager1 on the session bus, forwarding Steam QAM's
 *              PerformanceProfile/CpuScaling/GpuPerformanceLevel/TdpLimit
 *              请求转发给 --system。
 *              requests to --system.
 *
 * 硬件路径全部运行时探测，不假定某一台机器：
 * All hardware paths are probed at runtime without assuming a specific machine:
 *   CPU：/sys/devices/system/cpu/cpufreq/policyN
 *   CPU: /sys/devices/system/cpu/cpufreq/policyN
 *   GPU：/sys/class/devfreq/* 或 /sys/class/kgsl/kgsl-3d0/devfreq
 *   GPU: /sys/class/devfreq/* or /sys/class/kgsl/kgsl-3d0/devfreq
 *   TDP：没有硬件 powercap 的机型用 CPU/GPU 频率上限折算成功耗包络。
 *   TDP: models without hardware powercap derive a power envelope from CPU/GPU frequency caps.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib-unix.h>
#include <gio/gunixsocketaddress.h>
#include <limits.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROOT_BUS_NAME "org.armdeck.PowerManager"
#define ROOT_PATH     "/org/armdeck/PowerManager"
#define ROOT_IFACE    "org.armdeck.PowerManager1"
#define SESSION_BUS_NAME "com.steampowered.SteamOSManager1"
#define SESSION_PATH     "/com/steampowered/SteamOSManager1"
#define STATE_FILE       "/var/lib/armdeck/powermgr.state"
#define PPD_BUS_NAME     "org.freedesktop.UPower.PowerProfiles"
#define PPD_PATH         "/org/freedesktop/UPower/PowerProfiles"
#define PPD_IFACE        "org.freedesktop.UPower.PowerProfiles"
#define FAN_OFF_MARK     "/run/armdeck/fan-off"
#define FAN_OFF_MAX_TEMP 45

static const char *SYSFS_CPU = "/sys/devices/system/cpu/cpufreq";

static gboolean log_verbose;

static void log_err(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void log_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "armdeck-powermgr: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static int read_text(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = 0;
    return 0;
}

static long read_long(const char *path, long fallback)
{
    char buf[64];
    long value;
    char *end = NULL;

    if (read_text(path, buf, sizeof(buf)) < 0 || !buf[0])
        return fallback;
    errno = 0;
    value = strtol(buf, &end, 10);
    if (errno || end == buf)
        return fallback;
    return value;
}

static int write_text(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    size_t len = strlen(value);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = write(fd, value, len);
    close(fd);
    return n == (ssize_t)len ? 0 : -1;
}

static int write_long(const char *path, long value)
{
    char buf[32];

    snprintf(buf, sizeof(buf), "%ld", value);
    return write_text(path, buf);
}

static GPtrArray *split_ints(const char *text)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    char **parts = g_strsplit_set(text, " \t\r\n", -1);

    for (int i = 0; parts && parts[i]; i++) {
        char *end = NULL;
        long v;
        long *p;

        if (!parts[i][0])
            continue;
        errno = 0;
        v = strtol(parts[i], &end, 10);
        if (errno || end == parts[i])
            continue;
        p = g_new(long, 1);
        *p = v;
        g_ptr_array_add(out, p);
    }
    if (parts)
        g_strfreev(parts);
    return out;
}

static int cmp_long(gconstpointer a, gconstpointer b)
{
    /* g_ptr_array_sort 传入的是元素槽位的地址，不是元素本身。 */
    /* g_ptr_array_sort passes the address of the element slot, not the element itself. */
    long va = **(const long * const *)a;
    long vb = **(const long * const *)b;

    return (va > vb) - (va < vb);
}

static void sort_ints(GPtrArray *arr)
{
    if (arr && arr->len > 1)
        g_ptr_array_sort(arr, cmp_long);
}

static long choose_freq(GPtrArray *freqs, double frac)
{
    long best = 0;
    double target;

    if (!freqs || freqs->len == 0)
        return 0;
    target = (double)*(long *)g_ptr_array_index(freqs, freqs->len - 1) * frac;
    for (guint i = 0; i < freqs->len; i++) {
        long f = *(long *)g_ptr_array_index(freqs, i);
        if ((double)f <= target + 0.5)
            best = f;
    }
    if (!best)
        best = *(long *)g_ptr_array_index(freqs, 0);
    return best;
}

static long nearest_freq(GPtrArray *freqs, long wanted)
{
    long best = 0;
    long best_diff = LONG_MAX;

    if (!freqs || freqs->len == 0)
        return 0;
    for (guint i = 0; i < freqs->len; i++) {
        long f = *(long *)g_ptr_array_index(freqs, i);
        long diff = labs(f - wanted);
        if (diff < best_diff) {
            best = f;
            best_diff = diff;
        }
    }
    return best;
}

static gboolean list_contains(GPtrArray *arr, const char *value)
{
    if (!arr || !value)
        return false;
    for (guint i = 0; i < arr->len; i++) {
        if (!strcmp((const char *)g_ptr_array_index(arr, i), value))
            return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* 按机型的真实频率表：TDP 瓦数 -> CPU 各簇/GPU 上限（单位 kHz，运行时再吸附到  */
/* Per-device real frequency table: TDP watts -> CPU cluster/GPU caps (unit kHz, snapped at runtime to */
/* 该机型实际可用的 OPP 频率；数值取自主线 DTS OPP 与实测可用频率表）。         */
/* the OPP frequencies actually available on that model; values come from mainline DTS OPP and measured available frequency tables). */
/* ------------------------------------------------------------------------- */
struct tdp_point {
    int watts;
    long cpu[3]; /* 按 CPU 簇最大频率升序：小核 -> 中核 -> 大核 */
    // CPU clusters in ascending max frequency: little -> mid -> big
    long gpu;    /* GPU 上限（kHz） */
    // GPU cap (kHz)
};

struct device_profile {
    const char *key;       /* DTB compatible 中的机型 token */
    // Device token in DTB compatible
    const char *name;
    int cpu_clusters;      /* 本表覆盖的 CPU 簇数量 */
    // Number of CPU clusters covered by this table
    int tdp_min;
    int tdp_max;
    int tdp_default;
    const struct tdp_point *points;
    int npoints;
};

/* SM8750 (Dragonwing Q8 / 8 Elite)：2 簇 Oryon（3.53GHz + 4.09GHz） */
/* SM8750 (Dragonwing Q8 / 8 Elite): 2 Oryon clusters (3.53GHz + 4.09GHz) */
static const struct tdp_point SM8750_TDP[] = {
    { 3,  { 960000,  1017600, 0 },  160000 },
    { 4,  { 1363200, 1401600, 0 },  222000 },
    { 5,  { 1785600, 1958400, 0 },  342000 },
    { 8,  { 2227200, 2246400, 0 },  525000 },
    { 10, { 2400000, 2649600, 0 },  660000 },
    { 12, { 2745600, 3072000, 0 },  832000 },
    { 15, { 3072000, 3513600, 0 },  967000 },
    { 18, { 3321600, 3801600, 0 }, 1050000 },
    { 20, { 3532800, 4089600, 0 }, 1100000 },
};

/* SM8550/QCS8550 (8 Gen 2)：3 簇（2.02GHz + 2.80GHz + 3.19GHz），GPU 220..680MHz */
/* SM8550/QCS8550 (8 Gen 2): 3 clusters (2.02GHz + 2.80GHz + 3.19GHz), GPU 220..680MHz */
static const struct tdp_point SM8550_TDP[] = {
    { 3,  { 1017600, 1171200, 1248000 }, 220000 },
    { 4,  { 1228800, 1536000, 1593600 }, 220000 },
    { 5,  { 1459200, 1785600, 1843200 }, 295000 },
    { 8,  { 1555200, 2054400, 2092800 }, 401000 },
    { 10, { 1670400, 2188800, 2227200 }, 475000 },
    { 12, { 1785600, 2323200, 2476800 }, 550000 },
    { 14, { 1900800, 2592000, 2841600 }, 615000 },
    { 15, { 2016000, 2803200, 3187200 }, 680000 },
};

/* MT6785 (Helio G90T)：6xA55 2.0GHz + 2xA76 2.05GHz，Mali-G76 270..900MHz */
/* MT6785 (Helio G90T): 6xA55 2.0GHz + 2xA76 2.05GHz, Mali-G76 270..900MHz */
static const struct tdp_point MT6785_TDP[] = {
    { 3, { 875000, 919000, 0 }, 270000 },
    { 4, { 1275000, 1308000, 0 }, 420000 },
    { 5, { 1500000, 1530000, 0 }, 520000 },
    { 6, { 1618000, 1670000, 0 }, 620000 },
    { 7, { 1800000, 1860000, 0 }, 735000 },
    { 8, { 2000000, 2050000, 0 }, 900000 },
};

static const struct device_profile DEVICE_PROFILES[] = {
    { "ayn,odin3portal", "Odin 3 Portal", 2, 3, 20, 15,
      SM8750_TDP, G_N_ELEMENTS(SM8750_TDP) },
    { "ayn,odin3", "Odin 3", 2, 3, 20, 15,
      SM8750_TDP, G_N_ELEMENTS(SM8750_TDP) },
    { "ayn,odin2portal", "Odin 2 Portal", 3, 3, 15, 15,
      SM8550_TDP, G_N_ELEMENTS(SM8550_TDP) },
    { "ayn,odin2mini", "Odin 2 Mini", 3, 3, 15, 15,
      SM8550_TDP, G_N_ELEMENTS(SM8550_TDP) },
    { "ayn,odin2", "Odin 2", 3, 3, 15, 15,
      SM8550_TDP, G_N_ELEMENTS(SM8550_TDP) },
    { "ayaneo,pocketace", "Pocket ACE", 3, 3, 15, 15,
      SM8550_TDP, G_N_ELEMENTS(SM8550_TDP) },
    { "ayaneo,pocketair-mini", "Pocket Air Mini", 2, 3, 8, 8,
      MT6785_TDP, G_N_ELEMENTS(MT6785_TDP) },
    { "konkr,pocket-advance", "KONKR Pocket Advance", 2, 3, 8, 8,
      MT6785_TDP, G_N_ELEMENTS(MT6785_TDP) },
};

static const struct device_profile *match_device_profile(const char *compatible)
{
    for (size_t i = 0; i < G_N_ELEMENTS(DEVICE_PROFILES); i++) {
        const struct device_profile *p = &DEVICE_PROFILES[i];
        size_t klen = strlen(p->key);
        const char *s = compatible;

        while ((s = strstr(s, p->key))) {
            char prev = s == compatible ? ' ' : s[-1];
            char next = s[klen];
            if ((prev == ' ' || prev == ',') &&
                (next == ' ' || next == '\0' || next == ','))
                return p;
            s += klen;
        }
    }
    return NULL;
}

static long cap_freq(GPtrArray *freqs, long target)
{
    long best = 0;

    if (!freqs || freqs->len == 0)
        return 0;
    for (guint i = 0; i < freqs->len; i++) {
        long f = *(long *)g_ptr_array_index(freqs, i);
        if (f <= target && f > best)
            best = f;
    }
    if (!best)
        best = *(long *)g_ptr_array_index(freqs, 0);
    return best;
}

static long interp_tdp_cap(const struct device_profile *p, int tdp,
                           int col, gboolean gpu)
{
    const struct tdp_point *pts = p->points;
    int n = p->npoints;
    double a, b, f;

    if (!pts || n <= 0)
        return 0;
    if (col < 0)
        col = 0;
    if (col >= p->cpu_clusters)
        col = p->cpu_clusters - 1;
    if (tdp <= pts[0].watts)
        return gpu ? pts[0].gpu : pts[0].cpu[col];
    if (tdp >= pts[n - 1].watts)
        return gpu ? pts[n - 1].gpu : pts[n - 1].cpu[col];
    for (int i = 0; i < n - 1; i++) {
        if (tdp <= pts[i + 1].watts) {
            a = gpu ? (double)pts[i].gpu : (double)pts[i].cpu[col];
            b = gpu ? (double)pts[i + 1].gpu : (double)pts[i + 1].cpu[col];
            f = (double)(tdp - pts[i].watts) /
                (double)(pts[i + 1].watts - pts[i].watts);
            return (long)(a + (b - a) * f + 0.5);
        }
    }
    return gpu ? pts[n - 1].gpu : pts[n - 1].cpu[col];
}

/* ------------------------------------------------------------------------- */
/* 硬件状态                                                                  */
/* Hardware state */
/* ------------------------------------------------------------------------- */
struct cpu_policy {
    char dir[PATH_MAX];
    GPtrArray *freqs;
    long base_max;
    long min_freq;
};

struct gpu_dev {
    char dir[PATH_MAX];
    GPtrArray *freqs;
    GPtrArray *governors;
    char default_gov[64];
    long base_max;
    long min_freq;
};

struct probe_state {
    char compatible[512];
    char model[256];

    GPtrArray *cpu_policies; /* struct cpu_policy* */
    GPtrArray *cpu_governors; /* char* intersection */

    gboolean have_gpu;
    struct gpu_dev gpu;

    const struct device_profile *dev_profile;
    int tdp_min;
    int tdp_max;
    int tdp_default;
};

static void cpu_policy_free(gpointer data)
{
    struct cpu_policy *p = data;
    if (!p)
        return;
    if (p->freqs)
        g_ptr_array_unref(p->freqs);
    g_free(p);
}

static int cmp_cpu_policy(gconstpointer a, gconstpointer b)
{
    const struct cpu_policy *pa = *(const struct cpu_policy * const *)a;
    const struct cpu_policy *pb = *(const struct cpu_policy * const *)b;

    return (pa->base_max > pb->base_max) - (pa->base_max < pb->base_max);
}

static void probe_cpu(struct probe_state *st)
{
    DIR *dir;
    struct dirent *de;
    GPtrArray *gov_union = g_ptr_array_new_with_free_func(g_free);

    st->cpu_policies = g_ptr_array_new_with_free_func(cpu_policy_free);
    st->cpu_governors = gov_union;
    dir = opendir(SYSFS_CPU);
    if (!dir) {
        log_err("cannot open %s: %s", SYSFS_CPU, strerror(errno));
        return;
    }

    while ((de = readdir(dir))) {
        char path[PATH_MAX], buf[4096];
        struct cpu_policy *p;
        GPtrArray *freqs;
        long base, minf, maxf;

        if (strncmp(de->d_name, "policy", 6) || !isdigit((unsigned char)de->d_name[6]))
            continue;
        snprintf(path, sizeof(path), "%s/%s/scaling_available_frequencies", SYSFS_CPU, de->d_name);
        if (read_text(path, buf, sizeof(buf)) < 0)
            continue;
        freqs = split_ints(buf);
        sort_ints(freqs);
        if (!freqs->len) {
            g_ptr_array_unref(freqs);
            continue;
        }
        /* 用 OPP 表的最高/最低频率作为硬件基线：不能读 scaling_max_freq，
         * Use the highest/lowest frequencies in the OPP table as the hardware baseline: do not read scaling_max_freq,
         * 否则服务重启时会把上一次 TDP 限制当成硬件上限越缩越小。
         * otherwise on service restart the previous TDP limit would be treated as the hardware cap and shrink further each time. */
        base = *(long *)g_ptr_array_index(freqs, freqs->len - 1);
        minf = *(long *)g_ptr_array_index(freqs, 0);
        (void)maxf;

        p = g_new0(struct cpu_policy, 1);
        snprintf(p->dir, sizeof(p->dir), "%s/%s", SYSFS_CPU, de->d_name);
        p->freqs = freqs;
        p->base_max = base;
        p->min_freq = minf;
        g_ptr_array_add(st->cpu_policies, p);

        snprintf(path, sizeof(path), "%s/%s/scaling_available_governors", SYSFS_CPU, de->d_name);
        if (read_text(path, buf, sizeof(buf)) == 0) {
            char **parts = g_strsplit_set(buf, " \t", -1);
            for (int i = 0; parts && parts[i]; i++) {
                if (parts[i][0] && !list_contains(gov_union, parts[i]))
                    g_ptr_array_add(gov_union, g_strdup(parts[i]));
            }
            g_strfreev(parts);
        }
    }
    closedir(dir);
    g_ptr_array_sort(st->cpu_policies, cmp_cpu_policy);

    /* Keep governors common to every policy so a write never fails halfway. */
    if (st->cpu_policies->len > 1) {
        for (int i = (int)gov_union->len - 1; i >= 0; i--) {
            const char *gov = g_ptr_array_index(gov_union, i);
            gboolean ok = TRUE;
            for (guint j = 0; j < st->cpu_policies->len && ok; j++) {
                struct cpu_policy *p = g_ptr_array_index(st->cpu_policies, j);
                char path[PATH_MAX], buf[512];
                gboolean found = FALSE;

                snprintf(path, sizeof(path), "%s/scaling_available_governors", p->dir);
                if (read_text(path, buf, sizeof(buf)) < 0) {
                    ok = FALSE;
                    break;
                }
                char **parts = g_strsplit_set(buf, " \t", -1);
                for (int k = 0; parts && parts[k]; k++) {
                    if (parts[k][0] && !strcmp(parts[k], gov))
                        found = TRUE;
                }
                g_strfreev(parts);
                if (!found)
                    ok = FALSE;
            }
            if (!ok)
                g_ptr_array_remove_index(gov_union, i);
        }
    }
    if (log_verbose)
        log_err("found %u CPU policies, %u common governors",
                st->cpu_policies->len, st->cpu_governors->len);
}

static gboolean gpu_dir_candidate(const char *dir)
{
    char name[256], path[PATH_MAX];
    const char *base;

    snprintf(path, sizeof(path), "%s/available_frequencies", dir);
    if (access(path, R_OK) != 0)
        return FALSE;
    base = strrchr(dir, '/');
    base = base ? base + 1 : dir;
    if (read_text(path, name, sizeof(name)) == 0) {
        /* probe name file separately below; avoid using freqs buffer */
    }
    snprintf(path, sizeof(path), "%s/name", dir);
    name[0] = 0;
    read_text(path, name, sizeof(name));
    if (strstr(base, "gpu") || strstr(base, "mali") ||
        strstr(base, "kgsl") || strstr(base, "3d") ||
        strstr(name, "gpu") || strstr(name, "mali") ||
        strstr(name, "kgsl") || strstr(name, "3d"))
        return TRUE;
    return FALSE;
}

static void probe_gpu(struct probe_state *st)
{
    const char *dirs[] = { "/sys/class/devfreq", "/sys/class/kgsl/kgsl-3d0/devfreq" };
    char found[PATH_MAX] = {0};

    for (size_t d = 0; d < G_N_ELEMENTS(dirs) && !found[0]; d++) {
        DIR *dir = opendir(dirs[d]);
        struct dirent *de;

        if (!dir)
            continue;
        while ((de = readdir(dir))) {
            char path[PATH_MAX];
            if (de->d_name[0] == '.')
                continue;
            snprintf(path, sizeof(path), "%s/%s", dirs[d], de->d_name);
            if (gpu_dir_candidate(path)) {
                g_strlcpy(found, path, sizeof(found));
                break;
            }
        }
        closedir(dir);
    }
    if (!found[0]) {
        if (log_verbose)
            log_err("no GPU devfreq device found");
        return;
    }

    char path[PATH_MAX], buf[4096];
    snprintf(path, sizeof(path), "%s/available_frequencies", found);
    if (read_text(path, buf, sizeof(buf)) < 0)
        return;
    st->gpu.freqs = split_ints(buf);
    sort_ints(st->gpu.freqs);
    if (!st->gpu.freqs->len) {
        g_ptr_array_unref(st->gpu.freqs);
        st->gpu.freqs = NULL;
        return;
    }
    g_strlcpy(st->gpu.dir, found, sizeof(st->gpu.dir));
    st->gpu.base_max = *(long *)g_ptr_array_index(st->gpu.freqs, st->gpu.freqs->len - 1);
    st->gpu.min_freq = *(long *)g_ptr_array_index(st->gpu.freqs, 0);
    snprintf(path, sizeof(path), "%s/available_governors", found);
    st->gpu.governors = g_ptr_array_new_with_free_func(g_free);
    if (read_text(path, buf, sizeof(buf)) == 0) {
        char **parts = g_strsplit_set(buf, " \t", -1);
        for (int i = 0; parts && parts[i]; i++) {
            if (parts[i][0])
                g_ptr_array_add(st->gpu.governors, g_strdup(parts[i]));
        }
        g_strfreev(parts);
    }
    /* auto 模式不能继承上次遗留的 userspace，否则会把手动频率当成默认状态。 */
    /* auto mode must not inherit a leftover userspace governor from last time, otherwise manual frequency would be treated as the default state. */
    if (list_contains(st->gpu.governors, "simple_ondemand"))
        g_strlcpy(st->gpu.default_gov, "simple_ondemand", sizeof(st->gpu.default_gov));
    else if (list_contains(st->gpu.governors, "performance"))
        g_strlcpy(st->gpu.default_gov, "performance", sizeof(st->gpu.default_gov));
    else if (st->gpu.governors->len)
        g_strlcpy(st->gpu.default_gov, g_ptr_array_index(st->gpu.governors, 0),
                  sizeof(st->gpu.default_gov));
    else
        g_strlcpy(st->gpu.default_gov, "simple_ondemand", sizeof(st->gpu.default_gov));
    st->have_gpu = TRUE;
    if (log_verbose)
        log_err("GPU devfreq: %s (%u freqs, gov=%s)",
                st->gpu.dir, st->gpu.freqs->len, st->gpu.default_gov);
}

static void detect_device_profile(struct probe_state *st)
{
    char buf[512];
    char *compat_lower;

    /* compatible 是 NUL 分隔列表；保留成空格串方便子串匹配 */
    /* compatible is a NUL-separated list; keep as a space-separated string for easier substring matching */
    {
        char tmp[512];
        size_t n = 0;
        int fd = open("/sys/firmware/devicetree/base/compatible", O_RDONLY | O_CLOEXEC);
        buf[0] = 0;
        if (fd >= 0) {
            ssize_t r = read(fd, tmp, sizeof(tmp) - 1);
            close(fd);
            if (r > 0) {
                for (ssize_t i = 0; i < r && n < sizeof(buf) - 1; i++)
                    buf[n++] = tmp[i] ? tmp[i] : ' ';
                buf[n] = 0;
            }
        }
    }
    read_text("/sys/firmware/devicetree/base/model", st->model, sizeof(st->model));
    g_strlcpy(st->compatible, buf, sizeof(st->compatible));
    compat_lower = g_ascii_strdown(st->compatible, -1);
    g_strlcpy(st->compatible, compat_lower, sizeof(st->compatible));
    g_free(compat_lower);

    st->dev_profile = match_device_profile(st->compatible);
    if (st->dev_profile) {
        st->tdp_min = st->dev_profile->tdp_min;
        st->tdp_max = st->dev_profile->tdp_max;
        st->tdp_default = st->dev_profile->tdp_default;
    } else if (strstr(st->compatible, "sm8750")) {
        st->tdp_min = 3;
        st->tdp_max = 20;
        st->tdp_default = 15;
    } else if (strstr(st->compatible, "sm8550") ||
               strstr(st->compatible, "qcs8550")) {
        st->tdp_min = 3;
        st->tdp_max = 15;
        st->tdp_default = 15;
    } else if (strstr(st->compatible, "mt6785")) {
        st->tdp_min = 3;
        st->tdp_max = 8;
        st->tdp_default = 8;
    } else {
        st->tdp_min = 4;
        st->tdp_max = 12;
        st->tdp_default = 12;
    }
    if (log_verbose)
        log_err("device: %s [%s] profile=%s TDP %d..%dW default %dW",
                st->model, st->compatible,
                st->dev_profile ? st->dev_profile->name : "generic",
                st->tdp_min, st->tdp_max, st->tdp_default);
}

/* ------------------------------------------------------------------------- */
/* root 后端状态和硬件写入                                                    */
/* Root backend state and hardware writes */
/* ------------------------------------------------------------------------- */
static const char *PROFILES[] = { "low-power", "balanced", "performance" };

struct fan_state {
    gboolean present;
    char dir[PATH_MAX];
    char pwm_path[PATH_MAX];
    char enable_path[PATH_MAX];
    char recalc_path[PATH_MAX];
    char name[64];
    gboolean is_pwmfan;
    gboolean off;         /* fake-dozed 低温停扇状态 */
    // fake-dozed low-temperature fan-off state
    int last_pwm;
    double smooth_temp;
};

struct ppd_hold {
    guint32 cookie;
    char profile[32];
    char reason[128];
    char app_id[128];
    char sender[128];
};

struct backend {
    GDBusConnection *conn;
    struct probe_state hw;

    char profile[32];
    char cpu_governor[64];
    char gpu_level[16];
    int manual_gpu_mhz;
    int manual_gpu_min_mhz;
    int manual_gpu_max_mhz;
    int tdp_limit;
    gboolean applying;

    char battery_dir[PATH_MAX];
    gboolean have_battery;
    char charge_limit_path[PATH_MAX];
    gboolean have_charge_limit;
    int charge_limit_min;
    struct fan_state fan;

    /* 按电源来源保存 profile/TDP，并持久化到 STATE_FILE。 */
    /* Save profile/TDP per power source and persist to STATE_FILE. */
    char ac_profile[32];
    char battery_profile[32];
    int ac_tdp;
    int battery_tdp;
    gboolean ac_online;
    gboolean ac_known;

    /* 系统总线上的 org.freedesktop.UPower.PowerProfiles 兼容接口。 */
    /* org.freedesktop.UPower.PowerProfiles compatible interface on the system bus. */
    GDBusConnection *ppd_conn;
    guint ppd_owner_id;
    gulong ppd_signal_id;
    GPtrArray *ppd_holds;
    guint32 ppd_next_cookie;
};

static struct backend g_backend;

static GVariant *root_get_prop(struct backend *b, const char *prop);
static void root_emit_prop(struct backend *b, const char *prop, GVariant *value);
static gboolean apply_all(struct backend *b);
static void fan_tick(struct backend *b);
static void vpower_publish(struct backend *b);
static void update_ac_state(struct backend *b, gboolean online);
static void update_effective_profile(struct backend *b, gboolean reset_gov);
static void ppd_emit_active(struct backend *b);
static void ppd_emit_holds(struct backend *b);
static void ppd_setup(struct backend *b);

static void emit_prop_changed(GDBusConnection *conn, const char *path,
                              const char *iface, const char *prop,
                              GVariant *value)
{
    GVariantBuilder changed, invalidated;
    GVariant *params;

    if (!conn || !value)
        return;
    g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&changed, "{sv}", prop, value);
    g_variant_builder_init(&invalidated, G_VARIANT_TYPE("as"));
    params = g_variant_new("(sa{sv}as)", iface, &changed, &invalidated);
    g_dbus_connection_emit_signal(conn, NULL, path,
                                  "org.freedesktop.DBus.Properties",
                                  "PropertiesChanged", params, NULL);
}

static void root_emit_prop(struct backend *b, const char *prop, GVariant *value)
{
    emit_prop_changed(b->conn, ROOT_PATH, ROOT_IFACE, prop, value);
}

static void probe_battery(struct backend *b)
{
    char path[PATH_MAX];

    snprintf(b->battery_dir, sizeof(b->battery_dir), "/sys/class/power_supply/battery");
    snprintf(path, sizeof(path), "%s/status", b->battery_dir);
    b->have_battery = access(path, R_OK) == 0;
    snprintf(b->charge_limit_path, sizeof(b->charge_limit_path),
             "%s/charge_control_end_threshold", b->battery_dir);
    b->have_charge_limit = access(b->charge_limit_path, R_OK | W_OK) == 0;
    b->charge_limit_min = 10;
    if (strstr(b->hw.compatible, "qcom") || strstr(b->hw.compatible, "sm8750") ||
        strstr(b->hw.compatible, "sm8550") || strstr(b->hw.compatible, "qcs8550") ||
        strstr(b->hw.compatible, "cq8725s"))
        b->charge_limit_min = 55;
    if (log_verbose)
        log_err("battery: %s charge_limit=%s (min=%d)",
                b->have_battery ? "yes" : "no",
                b->have_charge_limit ? b->charge_limit_path : "none",
                b->charge_limit_min);
}

static void probe_fan_dir(const char *dir, const char *name, struct fan_state *out)
{
    char pwm[PATH_MAX];

    snprintf(pwm, sizeof(pwm), "%s/pwm1", dir);
    if (access(pwm, R_OK | W_OK) != 0)
        return;
    if (out->present && out->is_pwmfan)
        return;
    memset(out, 0, sizeof(*out));
    out->present = TRUE;
    g_strlcpy(out->dir, dir, sizeof(out->dir));
    g_strlcpy(out->name, name, sizeof(out->name));
    g_strlcpy(out->pwm_path, pwm, sizeof(out->pwm_path));
    snprintf(out->enable_path, sizeof(out->enable_path), "%s/pwm1_enable", dir);
    snprintf(out->recalc_path, sizeof(out->recalc_path), "%s/recalculate", dir);
    if (access(out->recalc_path, R_OK) != 0)
        out->recalc_path[0] = 0;
    out->is_pwmfan = !strcmp(name, "pwmfan");
    out->last_pwm = (int)read_long(out->pwm_path, 70);
    if (out->last_pwm <= 0)
        out->last_pwm = 70;
}

static void probe_fan(struct backend *b)
{
    DIR *dir = opendir("/sys/class/hwmon");
    struct dirent *de;

    memset(&b->fan, 0, sizeof(b->fan));
    if (!dir)
        return;
    while ((de = readdir(dir))) {
        char dirpath[PATH_MAX], namepath[PATH_MAX], name[64];

        if (strncmp(de->d_name, "hwmon", 5))
            continue;
        snprintf(dirpath, sizeof(dirpath), "/sys/class/hwmon/%s", de->d_name);
        snprintf(namepath, sizeof(namepath), "%s/name", dirpath);
        name[0] = 0;
        if (read_text(namepath, name, sizeof(name)) < 0)
            continue;
        probe_fan_dir(dirpath, name, &b->fan);
    }
    closedir(dir);
    if (b->fan.present) {
        /* pwmfan 驱动使用 enable mode 3（PWM/regulator 可关闭），
         * The pwmfan driver uses enable mode 3 (PWM/regulator can be disabled),
         * 其它 hwmon 风扇驱动使用 mode 1（手动 PWM）。
         * other hwmon fan drivers use mode 1 (manual PWM). */
        if (b->fan.enable_path[0])
            write_text(b->fan.enable_path, b->fan.is_pwmfan ? "3" : "1");
        if (log_verbose)
            log_err("fan: %s (%s) pwm=%d enable=%s", b->fan.dir, b->fan.name,
                    b->fan.last_pwm, b->fan.enable_path[0] ? b->fan.enable_path : "none");
    }
}

static int cmp_int_desc(const void *a, const void *b)
{
    int va = *(const int *)a;
    int vb = *(const int *)b;
    return (va < vb) - (va > vb);
}

static int fan_read_temp(struct backend *b)
{
    DIR *dir = opendir("/sys/class/thermal");
    struct dirent *de;
    int temps[128];
    int n = 0;
    int sum = 0, cnt = 0;

    (void)b;
    if (!dir)
        return 0;
    while ((de = readdir(dir)) && n < (int)G_N_ELEMENTS(temps)) {
        char type_path[PATH_MAX], temp_path[PATH_MAX], type[128];
        char *lp;
        long temp;

        if (strncmp(de->d_name, "thermal_zone", 12))
            continue;
        snprintf(type_path, sizeof(type_path), "/sys/class/thermal/%s/type", de->d_name);
        if (read_text(type_path, type, sizeof(type)) < 0 || !type[0])
            continue;
        lp = g_ascii_strdown(type, -1);
        gboolean use = !strncmp(lp, "cpu", 3) || !strncmp(lp, "gpu", 3) ||
                       !strncmp(lp, "gpuss", 5) || !strncmp(lp, "video", 5) ||
                       !strncmp(lp, "mem", 3);
        g_free(lp);
        if (!use)
            continue;
        snprintf(temp_path, sizeof(temp_path), "/sys/class/thermal/%s/temp", de->d_name);
        temp = read_long(temp_path, -1);
        if (temp > 0)
            temps[n++] = (int)(temp / 1000);
    }
    closedir(dir);
    if (n == 0)
        return 0;
    qsort(temps, n, sizeof(temps[0]), cmp_int_desc);
    for (int i = 0; i < n && i < 3; i++) {
        sum += temps[i];
        cnt++;
    }
    return cnt ? sum / cnt : 0;
}

/* 风扇曲线点按温度升序。温源仍是 cpu/gpu/video/mem 热点 top3 平均，
 * Fan curve points are in ascending temperature order. Temperature source is still the average of the top3 cpu/gpu/video/mem hotspots,
 * 但曲线整体比旧版温和：更晚起转、同温度段 PWM 更低、高温才快速拉满。
 * but the curve overall is gentler than the old version: starts later, lower PWM at the same temperature, and only ramps up quickly at high temperatures. */
struct fan_curve_point { int temp; int pwm; };
static const struct fan_curve_point FAN_CURVE_RELAXED[] = {
    { 0, 51 }, { 68, 51 }, { 78, 64 }, { 84, 88 }, { 90, 128 }, { 95, 184 }, { 100, 255 },
};
static const struct fan_curve_point FAN_CURVE_MODERATE[] = {
    { 0, 51 }, { 62, 51 }, { 74, 64 }, { 81, 88 }, { 87, 120 }, { 93, 184 }, { 99, 255 },
};
static const struct fan_curve_point FAN_CURVE_AGGRESSIVE[] = {
    { 0, 51 }, { 48, 51 }, { 66, 64 }, { 74, 88 }, { 80, 128 }, { 86, 184 }, { 92, 255 },
};

static int fan_curve_target(const struct fan_curve_point *curve, int n, int temp)
{
    if (n <= 0)
        return 128;
    if (temp <= curve[0].temp)
        return curve[0].pwm;
    if (temp >= curve[n - 1].temp)
        return curve[n - 1].pwm;
    for (int i = 0; i < n - 1; i++) {
        if (temp <= curve[i + 1].temp) {
            int span = curve[i + 1].temp - curve[i].temp;
            if (span <= 0)
                return curve[i + 1].pwm;
            return curve[i].pwm + (curve[i + 1].pwm - curve[i].pwm) *
                                  (temp - curve[i].temp) / span;
        }
    }
    return curve[n - 1].pwm;
}

static void fan_tick(struct backend *b)
{
    const struct fan_curve_point *curve;
    int n_points, temp, target, next;

    if (!b->fan.present)
        return;
    /* Fantastic 通过 recalculate=1 让内核接管风扇闭环，此时暂停写 pwm1。 */
    /* Fantastic sets recalculate=1 to let the kernel take over the fan closed loop; pause writing pwm1 in that case. */
    if (b->fan.recalc_path[0] && read_long(b->fan.recalc_path, 0) > 0)
        return;
    temp = fan_read_temp(b);
    /* fake-dozed 期间且温度安全时停扇（pwm1_enable=0 同时关 5V 供电）；温度
     * Stop the fan during fake-dozed when the temperature is safe (pwm1_enable=0 also cuts 5V power); if the temperature
     * 超阈值或 wake 删除 marker 后自动恢复正常曲线。仅对 pwmfan 生效。
     * exceeds the threshold or wake removes the marker, automatically return to the normal curve. Only applies to pwmfan. */
    if (b->fan.is_pwmfan && b->fan.enable_path[0] &&
        access(FAN_OFF_MARK, F_OK) == 0 &&
        temp > 0 && temp <= FAN_OFF_MAX_TEMP) {
        if (!b->fan.off) {
            write_text(b->fan.enable_path, "0");
            write_long(b->fan.pwm_path, 0);
            b->fan.off = TRUE;
            b->fan.last_pwm = 0;
            log_err("fan: off for fake-dozed (temp=%d)", temp);
        }
        return;
    }
    if (b->fan.off) {
        b->fan.off = FALSE;
        b->fan.last_pwm = 0;
        log_err("fan: restore (temp=%d)", temp);
    }
    if (!strcmp(b->profile, "performance")) {
        curve = FAN_CURVE_AGGRESSIVE;
        n_points = G_N_ELEMENTS(FAN_CURVE_AGGRESSIVE);
    } else if (!strcmp(b->profile, "low-power")) {
        curve = FAN_CURVE_RELAXED;
        n_points = G_N_ELEMENTS(FAN_CURVE_RELAXED);
    } else {
        curve = FAN_CURVE_MODERATE;
        n_points = G_N_ELEMENTS(FAN_CURVE_MODERATE);
    }
    if (temp <= 0) {
        target = 128;
    } else {
        if (b->fan.smooth_temp <= 0.0)
            b->fan.smooth_temp = temp;
        else
            b->fan.smooth_temp = b->fan.smooth_temp * 0.65 + temp * 0.35;
        target = fan_curve_target(curve, n_points, (int)(b->fan.smooth_temp + 0.5));
    }
    /* 量化到 8，并限制在 [51,255]。 */
    /* Quantize to 8 and clamp to [51,255]. */
    target = ((target + 4) / 8) * 8;
    if (target < 51)
        target = 51;
    if (target > 255)
        target = 255;
    if (target > b->fan.last_pwm)
        next = b->fan.last_pwm + 20;
    else
        next = b->fan.last_pwm - 6;
    if (target > b->fan.last_pwm && next > target)
        next = target;
    if (target < b->fan.last_pwm && next < target)
        next = target;
    if (next < 51)
        next = 51;
    if (next > 255)
        next = 255;
    if (b->fan.enable_path[0])
        write_text(b->fan.enable_path, b->fan.is_pwmfan ? "3" : "1");
    if (write_long(b->fan.pwm_path, next) == 0)
        b->fan.last_pwm = next;
}

static gboolean atomic_write_text(const char *dir, const char *name, const char *text)
{
    char path[PATH_MAX], tmp[PATH_MAX];
    int fd;
    size_t len = strlen(text);
    ssize_t n;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    snprintf(tmp, sizeof(tmp), "%s/.%s.%d", dir, name, (int)getpid());
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return FALSE;
    n = write(fd, text, len);
    fchmod(fd, 0644);
    close(fd);
    if (n != (ssize_t)len) {
        unlink(tmp);
        return FALSE;
    }
    return rename(tmp, path) == 0;
}

static gboolean battery_ac_online(void)
{
    DIR *dir = opendir("/sys/class/power_supply");
    struct dirent *de;
    gboolean found_supply = FALSE;
    gboolean online = FALSE;

    if (!dir)
        return TRUE;
    while ((de = readdir(dir))) {
        char spath[PATH_MAX], stype[64], online_path[PATH_MAX];
        if (de->d_name[0] == '.')
            continue;
        snprintf(spath, sizeof(spath), "/sys/class/power_supply/%s/type", de->d_name);
        stype[0] = 0;
        if (read_text(spath, stype, sizeof(stype)) < 0)
            continue;
        if (!g_ascii_strcasecmp(stype, "Battery") ||
            !g_ascii_strcasecmp(stype, "Device"))
            continue;
        found_supply = TRUE;
        snprintf(online_path, sizeof(online_path),
                 "/sys/class/power_supply/%s/online", de->d_name);
        if (read_long(online_path, 0) > 0) {
            online = TRUE;
            break;
        }
    }
    closedir(dir);
    return found_supply ? online : TRUE;
}

static long battery_time_fallback(struct backend *b, gboolean charging)
{
    char path[PATH_MAX];
    long full, now, cur, remaining, secs;

    snprintf(path, sizeof(path), "%s/charge_full", b->battery_dir);
    full = read_long(path, -1);
    snprintf(path, sizeof(path), "%s/charge_now", b->battery_dir);
    now = read_long(path, -1);
    snprintf(path, sizeof(path), "%s/current_now", b->battery_dir);
    cur = read_long(path, 0);
    if (full <= 0 || now < 0 || cur == 0)
        return -1;
    if (cur < 0)
        cur = -cur;
    remaining = charging ? full - now : now;
    if (remaining <= 0 || cur <= 0)
        return -1;
    secs = remaining * 3600 / cur;
    if (secs <= 0 || secs > 172800)
        return -1;
    return secs;
}

static void vpower_publish(struct backend *b)
{
    char path[PATH_MAX], status[64], text[64];
    long capacity, tfull, tempty, secs_full = -1, secs_empty = -1;
    gboolean ac_online;
    const char *bst = "Not charging";

    if (!b->have_battery)
        return;
    if (g_mkdir_with_parents("/run/vpower", 0755) != 0)
        return;
    chmod("/run/vpower", 0755);

    snprintf(path, sizeof(path), "%s/status", b->battery_dir);
    status[0] = 0;
    read_text(path, status, sizeof(status));
    snprintf(path, sizeof(path), "%s/capacity", b->battery_dir);
    capacity = read_long(path, -1);
    snprintf(path, sizeof(path), "%s/time_to_full_avg", b->battery_dir);
    tfull = read_long(path, -1);
    snprintf(path, sizeof(path), "%s/time_to_empty_avg", b->battery_dir);
    tempty = read_long(path, -1);

    ac_online = battery_ac_online();
    update_ac_state(b, ac_online);

    if (!g_ascii_strcasecmp(status, "Charging"))
        bst = "Charging";
    else if (!g_ascii_strcasecmp(status, "Discharging"))
        bst = "Discharging";
    else if (!g_ascii_strcasecmp(status, "Full"))
        bst = "Full";

    if (!strcmp(bst, "Charging")) {
        if (tfull > 0)
            secs_full = tfull;
        else if (capacity >= 0 && capacity < 100)
            secs_full = battery_time_fallback(b, TRUE);
    } else if (!strcmp(bst, "Discharging")) {
        if (tempty > 0)
            secs_empty = tempty;
        else
            secs_empty = battery_time_fallback(b, FALSE);
    }

    atomic_write_text("/run/vpower", "ac_status",
                      ac_online ? "Connected" : "Disconnected");
    snprintf(text, sizeof(text), "%.2f", capacity >= 0 ? (double)capacity : 0.0);
    atomic_write_text("/run/vpower", "battery_percent", text);
    atomic_write_text("/run/vpower", "battery_status", bst);
    snprintf(text, sizeof(text), "%ld", secs_full);
    atomic_write_text("/run/vpower", "secs_until_battery_full", text);
    snprintf(text, sizeof(text), "%ld", secs_empty);
    atomic_write_text("/run/vpower", "secs_until_shutdown_request", text);
}

static gboolean on_fan_timer(gpointer data)
{
    fan_tick(data);
    return G_SOURCE_CONTINUE;
}

static gboolean on_vpower_timer(gpointer data)
{
    vpower_publish(data);
    return G_SOURCE_CONTINUE;
}

static const char *profile_default_governor(struct backend *b, const char *profile)
{
    static const char *low[] = { "powersave", "conservative", "ondemand", "schedutil", NULL };
    static const char *bal[] = { "schedutil", "ondemand", "interactive", "performance", NULL };
    static const char *perf[] = { "performance", "schedutil", NULL };
    const char **cands = bal;

    if (!strcmp(profile, "low-power"))
        cands = low;
    else if (!strcmp(profile, "performance"))
        cands = perf;
    for (size_t i = 0; cands[i]; i++) {
        if (list_contains(b->hw.cpu_governors, cands[i]))
            return cands[i];
    }
    if (b->hw.cpu_governors->len)
        return g_ptr_array_index(b->hw.cpu_governors, 0);
    return "schedutil";
}

static void apply_cpu_caps(struct backend *b, const long *caps)
{
    for (guint i = 0; i < b->hw.cpu_policies->len; i++) {
        struct cpu_policy *p = g_ptr_array_index(b->hw.cpu_policies, i);
        char path[PATH_MAX];
        long target = cap_freq(p->freqs, caps[i]);
        long cur_min, cur_max;

        snprintf(path, sizeof(path), "%s/scaling_min_freq", p->dir);
        cur_min = read_long(path, p->min_freq);
        if (cur_min > target) {
            if (write_long(path, *(long *)g_ptr_array_index(p->freqs, 0)) < 0)
                log_err("write %s failed: %s", path, strerror(errno));
        }
        snprintf(path, sizeof(path), "%s/scaling_max_freq", p->dir);
        cur_max = read_long(path, -1);
        if (cur_max != target) {
            if (write_long(path, target) < 0)
                log_err("write %s (%ld) failed: %s", path, target, strerror(errno));
        }
        if (b->cpu_governor[0]) {
            snprintf(path, sizeof(path), "%s/scaling_governor", p->dir);
            write_text(path, b->cpu_governor);
        }
    }
}

static void apply_gpu_cap(struct backend *b, long target_max)
{
    char path[PATH_MAX];
    long target_min;
    const char *gov;

    if (!b->hw.have_gpu)
        return;
    if (!strcmp(b->gpu_level, "manual")) {
        long wanted = (long)b->manual_gpu_mhz * 1000000L;
        long target = nearest_freq(b->hw.gpu.freqs, wanted);
        if (target <= 0)
            return;
        gov = list_contains(b->hw.gpu.governors, "userspace") ? "userspace" : b->hw.gpu.default_gov;
        snprintf(path, sizeof(path), "%s/governor", b->hw.gpu.dir);
        write_text(path, gov);
        if (target < b->hw.gpu.min_freq) {
            snprintf(path, sizeof(path), "%s/min_freq", b->hw.gpu.dir);
            write_long(path, target);
            snprintf(path, sizeof(path), "%s/max_freq", b->hw.gpu.dir);
            write_long(path, target);
        } else {
            snprintf(path, sizeof(path), "%s/max_freq", b->hw.gpu.dir);
            write_long(path, target);
            snprintf(path, sizeof(path), "%s/min_freq", b->hw.gpu.dir);
            write_long(path, target);
        }
        snprintf(path, sizeof(path), "%s/target_freq", b->hw.gpu.dir);
        write_long(path, target);
        return;
    }

    target_max = cap_freq(b->hw.gpu.freqs, target_max);
    target_min = *(long *)g_ptr_array_index(b->hw.gpu.freqs, 0);
    if (!strcmp(b->profile, "performance") &&
        list_contains(b->hw.gpu.governors, "performance"))
        gov = "performance";
    else if (list_contains(b->hw.gpu.governors, b->hw.gpu.default_gov))
        gov = b->hw.gpu.default_gov;
    else if (list_contains(b->hw.gpu.governors, "simple_ondemand"))
        gov = "simple_ondemand";
    else
        gov = "performance";

    snprintf(path, sizeof(path), "%s/governor", b->hw.gpu.dir);
    write_text(path, gov);
    snprintf(path, sizeof(path), "%s/min_freq", b->hw.gpu.dir);
    write_long(path, target_min);
    snprintf(path, sizeof(path), "%s/max_freq", b->hw.gpu.dir);
    write_long(path, target_max);
}

static gboolean apply_all(struct backend *b)
{
    double prof_cpu = 1.0, prof_gpu = 1.0;
    double t = 1.0;
    const struct device_profile *dp = b->hw.dev_profile;
    gboolean have_table = dp && dp->points && dp->npoints > 0 && dp->cpu_clusters > 0;
    int tdp = b->tdp_limit;
    guint np = b->hw.cpu_policies->len;
    long *caps = g_new0(long, np ? np : 1);
    long gpu_target = 0;

    if (b->applying) {
        g_free(caps);
        return TRUE;
    }
    b->applying = TRUE;

    if (tdp < b->hw.tdp_min)
        tdp = b->hw.tdp_min;
    if (tdp > b->hw.tdp_max)
        tdp = b->hw.tdp_max;
    if (b->hw.tdp_max > b->hw.tdp_min)
        t = (double)(tdp - b->hw.tdp_min) /
            (double)(b->hw.tdp_max - b->hw.tdp_min);

    if (!strcmp(b->profile, "low-power")) {
        prof_cpu = 0.72;
        prof_gpu = 0.72;
    }

    for (guint i = 0; i < np; i++) {
        struct cpu_policy *p = g_ptr_array_index(b->hw.cpu_policies, i);
        double base;

        if (have_table) {
            long khz = interp_tdp_cap(dp, tdp, (int)i, FALSE);
            caps[i] = (long)((double)khz * prof_cpu + 0.5);
        } else {
            double frac = (0.55 + 0.45 * t) * prof_cpu;
            if (frac > 1.0)
                frac = 1.0;
            base = (double)p->base_max * frac;
            caps[i] = (long)base;
        }
    }

    if (b->hw.have_gpu) {
        if (have_table) {
            long khz = interp_tdp_cap(dp, tdp, 0, TRUE);
            gpu_target = (long)((double)khz * prof_gpu + 0.5) * 1000L;
        } else {
            double frac = (0.50 + 0.50 * t) * prof_gpu;
            if (frac > 1.0)
                frac = 1.0;
            gpu_target = (long)((double)b->hw.gpu.base_max * frac);
        }
    }

    apply_cpu_caps(b, caps);
    apply_gpu_cap(b, gpu_target);
    if (log_verbose)
        log_err("apply profile=%s tdp=%dW cpu0=%ldkHz cpuN=%ldkHz gpu=%ldkHz gov=%s",
                b->profile, tdp, np ? caps[0] : 0,
                np ? caps[np - 1] : 0, gpu_target / 1000L, b->cpu_governor);
    g_free(caps);
    b->applying = FALSE;
    return TRUE;
}

static gboolean valid_profile(const char *p)
{
    return p && (!strcmp(p, "low-power") || !strcmp(p, "balanced") ||
                 !strcmp(p, "performance"));
}

static const char *source_profile(struct backend *b)
{
    const char *p = b->ac_online ? b->ac_profile : b->battery_profile;
    return valid_profile(p) ? p : "balanced";
}

static int source_tdp(struct backend *b)
{
    int t = b->ac_online ? b->ac_tdp : b->battery_tdp;
    if (t <= 0)
        t = b->hw.tdp_default;
    if (t < b->hw.tdp_min)
        t = b->hw.tdp_min;
    if (t > b->hw.tdp_max)
        t = b->hw.tdp_max;
    return t;
}

static void save_state(struct backend *b)
{
    GString *out = g_string_new(NULL);

    g_string_append_printf(out, "ac_profile=%s\n", b->ac_profile);
    g_string_append_printf(out, "battery_profile=%s\n", b->battery_profile);
    g_string_append_printf(out, "ac_tdp=%d\n", b->ac_tdp);
    g_string_append_printf(out, "battery_tdp=%d\n", b->battery_tdp);
    g_string_append_printf(out, "gpu_level=%s\n", b->gpu_level);
    g_string_append_printf(out, "manual_gpu_clock=%d\n", b->manual_gpu_mhz);
    g_string_append_printf(out, "cpu_governor=%s\n", b->cpu_governor);
    g_mkdir_with_parents("/var/lib/armdeck", 0755);
    atomic_write_text("/var/lib/armdeck", "powermgr.state", out->str);
    g_string_free(out, TRUE);
}

static void load_state(struct backend *b)
{
    gchar *text = NULL;
    gsize len = 0;
    gchar **lines;
    const char *legacy_profile = NULL;
    int legacy_tdp = -1;
    gboolean have_ac_profile = FALSE, have_bat_profile = FALSE;
    gboolean have_ac_tdp = FALSE, have_bat_tdp = FALSE;

    if (!g_file_get_contents(STATE_FILE, &text, &len, NULL))
        return;
    lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines && lines[i]; i++) {
        char *line = lines[i];
        char *eq;
        const char *key, *val;
        int t;

        if (!line[0] || line[0] == '#')
            continue;
        eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        key = line;
        val = eq + 1;
        if (!strcmp(key, "legacy_profile") || !strcmp(key, "profile")) {
            if (valid_profile(val))
                legacy_profile = val;
        } else if (!strcmp(key, "ac_profile")) {
            if (valid_profile(val)) {
                g_strlcpy(b->ac_profile, val, sizeof(b->ac_profile));
                have_ac_profile = TRUE;
            }
        } else if (!strcmp(key, "battery_profile")) {
            if (valid_profile(val)) {
                g_strlcpy(b->battery_profile, val, sizeof(b->battery_profile));
                have_bat_profile = TRUE;
            }
        } else if (!strcmp(key, "ac_tdp")) {
            t = atoi(val);
            if (t < b->hw.tdp_min) t = b->hw.tdp_min;
            if (t > b->hw.tdp_max) t = b->hw.tdp_max;
            b->ac_tdp = t;
            have_ac_tdp = TRUE;
        } else if (!strcmp(key, "battery_tdp")) {
            t = atoi(val);
            if (t < b->hw.tdp_min) t = b->hw.tdp_min;
            if (t > b->hw.tdp_max) t = b->hw.tdp_max;
            b->battery_tdp = t;
            have_bat_tdp = TRUE;
        } else if (!strcmp(key, "tdp_limit")) {
            legacy_tdp = atoi(val);
        } else if (!strcmp(key, "gpu_level")) {
            if (!strcmp(val, "auto") || !strcmp(val, "manual"))
                g_strlcpy(b->gpu_level, val, sizeof(b->gpu_level));
        } else if (!strcmp(key, "manual_gpu_clock")) {
            if (b->hw.have_gpu) {
                t = atoi(val);
                if (t < b->manual_gpu_min_mhz) t = b->manual_gpu_min_mhz;
                if (t > b->manual_gpu_max_mhz) t = b->manual_gpu_max_mhz;
                b->manual_gpu_mhz = t;
            }
        } else if (!strcmp(key, "cpu_governor")) {
            if (val[0] && list_contains(b->hw.cpu_governors, val))
                g_strlcpy(b->cpu_governor, val, sizeof(b->cpu_governor));
        }
    }
    g_strfreev(lines);
    g_free(text);

    /* 兼容旧状态文件：只有单 profile/tdp 时同时填到两个电源来源。 */
    /* Compatible with legacy state files: when only a single profile/tdp exists, fill both power sources. */
    if (legacy_profile) {
        if (!have_ac_profile)
            g_strlcpy(b->ac_profile, legacy_profile, sizeof(b->ac_profile));
        if (!have_bat_profile)
            g_strlcpy(b->battery_profile, legacy_profile, sizeof(b->battery_profile));
    }
    if (legacy_tdp > 0) {
        if (legacy_tdp < b->hw.tdp_min) legacy_tdp = b->hw.tdp_min;
        if (legacy_tdp > b->hw.tdp_max) legacy_tdp = b->hw.tdp_max;
        if (!have_ac_tdp)
            b->ac_tdp = legacy_tdp;
        if (!have_bat_tdp)
            b->battery_tdp = legacy_tdp;
    }
}

static const char *effective_profile(struct backend *b)
{
    gboolean have_saver = FALSE, have_perf = FALSE;

    if (b->ppd_holds) {
        for (guint i = 0; i < b->ppd_holds->len; i++) {
            struct ppd_hold *h = g_ptr_array_index(b->ppd_holds, i);
            if (!strcmp(h->profile, "power-saver"))
                have_saver = TRUE;
            else if (!strcmp(h->profile, "performance"))
                have_perf = TRUE;
        }
    }
    if (have_saver)
        return "low-power";
    if (have_perf)
        return "performance";
    return source_profile(b);
}

static void update_effective_profile(struct backend *b, gboolean reset_gov)
{
    const char *target = effective_profile(b);
    gboolean changed = strcmp(target, b->profile) != 0;

    if (!changed && !reset_gov)
        return;
    g_strlcpy(b->profile, target, sizeof(b->profile));
    g_strlcpy(b->cpu_governor, profile_default_governor(b, b->profile),
              sizeof(b->cpu_governor));
    apply_all(b);
    fan_tick(b);
    ppd_emit_active(b);
}

static void update_ac_state(struct backend *b, gboolean online)
{
    gboolean changed_profile;
    const char *target;

    if (b->ac_known && b->ac_online == online)
        return;
    b->ac_online = online;
    b->ac_known = TRUE;
    b->tdp_limit = source_tdp(b);
    target = effective_profile(b);
    changed_profile = strcmp(target, b->profile) != 0;
    if (changed_profile) {
        g_strlcpy(b->profile, target, sizeof(b->profile));
        g_strlcpy(b->cpu_governor, profile_default_governor(b, b->profile),
                  sizeof(b->cpu_governor));
    }
    apply_all(b);
    fan_tick(b);
    if (changed_profile)
        ppd_emit_active(b);
    if (log_verbose)
        log_err("power source: %s profile=%s tdp=%dW",
                online ? "AC" : "battery", b->profile, b->tdp_limit);
}

/* ------------------------------------------------------------------------- */
/* UPower PowerProfiles 兼容接口（替代 power-profiles-daemon）                  */
/* UPower PowerProfiles compatible interface (replaces power-profiles-daemon) */
/* ------------------------------------------------------------------------- */
static const char *PPD_XML =
    "<node>"
    " <interface name='org.freedesktop.UPower.PowerProfiles'>"
    "  <method name='HoldProfile'>"
    "   <arg type='s' name='profile' direction='in'/>"
    "   <arg type='s' name='reason' direction='in'/>"
    "   <arg type='s' name='application_id' direction='in'/>"
    "   <arg type='u' name='cookie' direction='out'/>"
    "  </method>"
    "  <method name='ReleaseProfile'>"
    "   <arg type='u' name='cookie' direction='in'/>"
    "  </method>"
    "  <signal name='ProfileReleased'>"
    "   <arg type='u' name='cookie'/>"
    "  </signal>"
    "  <property name='ActiveProfile' type='s' access='readwrite'/>"
    "  <property name='PerformanceInhibited' type='s' access='read'/>"
    "  <property name='PerformanceDegraded' type='s' access='read'/>"
    "  <property name='Profiles' type='aa{sv}' access='read'/>"
    "  <property name='Actions' type='as' access='read'/>"
    "  <property name='ActiveProfileHolds' type='aa{sv}' access='read'/>"
    "  <property name='Version' type='s' access='read'/>"
    " </interface>"
    "</node>";

static const char *ppd_name_for_profile(const char *profile)
{
    if (!strcmp(profile, "low-power"))
        return "power-saver";
    if (!strcmp(profile, "balanced"))
        return "balanced";
    return "performance";
}

static const char *ppd_profile_for_name(const char *name)
{
    if (!name)
        return NULL;
    if (!strcmp(name, "power-saver"))
        return "low-power";
    if (!strcmp(name, "balanced"))
        return "balanced";
    if (!strcmp(name, "performance"))
        return "performance";
    return NULL;
}

static void ppd_emit_prop(struct backend *b, const char *prop, GVariant *value)
{
    if (b->ppd_conn && value)
        emit_prop_changed(b->ppd_conn, PPD_PATH, PPD_IFACE, prop, value);
}

static void ppd_emit_active(struct backend *b)
{
    ppd_emit_prop(b, "ActiveProfile",
                  g_variant_new_string(ppd_name_for_profile(b->profile)));
}

static GVariant *ppd_profiles_value(void)
{
    static const char *names[] = { "power-saver", "balanced", "performance" };
    GVariantBuilder arr;

    g_variant_builder_init(&arr, G_VARIANT_TYPE("aa{sv}"));
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        GVariantBuilder dict;
        g_variant_builder_init(&dict, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&dict, "{sv}", "Profile",
                              g_variant_new_string(names[i]));
        g_variant_builder_add(&dict, "{sv}", "Driver",
                              g_variant_new_string("armdeck-powermgr"));
        g_variant_builder_add_value(&arr, g_variant_builder_end(&dict));
    }
    return g_variant_ref_sink(g_variant_builder_end(&arr));
}

static GVariant *ppd_holds_value(struct backend *b)
{
    GVariantBuilder arr;

    g_variant_builder_init(&arr, G_VARIANT_TYPE("aa{sv}"));
    if (b->ppd_holds) {
        for (guint i = 0; i < b->ppd_holds->len; i++) {
            struct ppd_hold *h = g_ptr_array_index(b->ppd_holds, i);
            GVariantBuilder dict;
            g_variant_builder_init(&dict, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&dict, "{sv}", "Profile",
                                  g_variant_new_string(h->profile));
            g_variant_builder_add(&dict, "{sv}", "Reason",
                                  g_variant_new_string(h->reason));
            g_variant_builder_add(&dict, "{sv}", "ApplicationId",
                                  g_variant_new_string(h->app_id));
            g_variant_builder_add_value(&arr, g_variant_builder_end(&dict));
        }
    }
    return g_variant_ref_sink(g_variant_builder_end(&arr));
}

static void ppd_emit_holds(struct backend *b)
{
    ppd_emit_prop(b, "ActiveProfileHolds", ppd_holds_value(b));
}

static void ppd_release_hold_at(struct backend *b, guint idx, gboolean emit_signal)
{
    struct ppd_hold *h;

    if (!b->ppd_holds || idx >= b->ppd_holds->len)
        return;
    h = g_ptr_array_index(b->ppd_holds, idx);
    if (emit_signal && b->ppd_conn)
        g_dbus_connection_emit_signal(b->ppd_conn, NULL, PPD_PATH, PPD_IFACE,
                                      "ProfileReleased",
                                      g_variant_new("(u)", h->cookie), NULL);
    g_ptr_array_remove_index(b->ppd_holds, idx);
}

static void ppd_release_all_holds(struct backend *b, gboolean emit_signal)
{
    if (!b->ppd_holds || b->ppd_holds->len == 0)
        return;
    while (b->ppd_holds->len > 0)
        ppd_release_hold_at(b, b->ppd_holds->len - 1, emit_signal);
    ppd_emit_holds(b);
}

static void select_base_profile(struct backend *b, const char *profile,
                                gboolean clear_holds)
{
    if (clear_holds)
        ppd_release_all_holds(b, TRUE);
    if (b->ac_online)
        g_strlcpy(b->ac_profile, profile, sizeof(b->ac_profile));
    else
        g_strlcpy(b->battery_profile, profile, sizeof(b->battery_profile));
    g_strlcpy(b->profile, profile, sizeof(b->profile));
    g_strlcpy(b->cpu_governor, profile_default_governor(b, profile),
              sizeof(b->cpu_governor));
    apply_all(b);
    fan_tick(b);
    save_state(b);
    ppd_emit_active(b);
}

static GVariant *ppd_get_property(GDBusConnection *connection,
                                  const gchar *sender,
                                  const gchar *object_path,
                                  const gchar *interface_name,
                                  const gchar *property_name,
                                  GError **error,
                                  gpointer user_data)
{
    struct backend *b = user_data;
    (void)connection; (void)sender; (void)object_path; (void)interface_name;

    if (!strcmp(property_name, "ActiveProfile"))
        return g_variant_ref_sink(g_variant_new_string(ppd_name_for_profile(b->profile)));
    if (!strcmp(property_name, "PerformanceInhibited") ||
        !strcmp(property_name, "PerformanceDegraded"))
        return g_variant_ref_sink(g_variant_new_string(""));
    if (!strcmp(property_name, "Profiles"))
        return ppd_profiles_value();
    if (!strcmp(property_name, "Actions")) {
        const gchar *empty[] = { NULL };
        return g_variant_ref_sink(g_variant_new_strv(empty, 0));
    }
    if (!strcmp(property_name, "ActiveProfileHolds"))
        return ppd_holds_value(b);
    if (!strcmp(property_name, "Version"))
        return g_variant_ref_sink(g_variant_new_string("armdeck-powermgr"));
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                "unknown property %s", property_name);
    return NULL;
}

static gboolean ppd_set_property(GDBusConnection *connection,
                                 const gchar *sender,
                                 const gchar *object_path,
                                 const gchar *interface_name,
                                 const gchar *property_name,
                                 GVariant *value,
                                 GError **error,
                                 gpointer user_data)
{
    struct backend *b = user_data;
    (void)connection; (void)sender; (void)object_path; (void)interface_name;

    if (strcmp(property_name, "ActiveProfile")) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_PROPERTY_READ_ONLY,
                    "property %s is read-only", property_name);
        return FALSE;
    }
    const char *p = ppd_profile_for_name(g_variant_get_string(value, NULL));
    if (!p) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                    "unsupported profile");
        return FALSE;
    }
    select_base_profile(b, p, TRUE);
    return TRUE;
}

static void ppd_method_call(GDBusConnection *connection,
                            const gchar *sender,
                            const gchar *object_path,
                            const gchar *interface_name,
                            const gchar *method_name,
                            GVariant *parameters,
                            GDBusMethodInvocation *invocation,
                            gpointer user_data)
{
    struct backend *b = user_data;
    (void)connection; (void)sender; (void)object_path; (void)interface_name;

    if (!strcmp(method_name, "HoldProfile")) {
        const char *profile, *reason, *app_id;
        struct ppd_hold *h;

        g_variant_get(parameters, "(&s&s&s)", &profile, &reason, &app_id);
        if (strcmp(profile, "power-saver") && strcmp(profile, "performance")) {
            g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                G_DBUS_ERROR_INVALID_ARGS, "profile %s cannot be held", profile);
            return;
        }
        if (!b->ppd_holds)
            b->ppd_holds = g_ptr_array_new_with_free_func(g_free);
        if (b->ppd_holds->len >= 32) {
            g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                G_DBUS_ERROR_LIMITS_EXCEEDED, "too many profile holds");
            return;
        }
        h = g_new0(struct ppd_hold, 1);
        h->cookie = b->ppd_next_cookie++;
        g_strlcpy(h->profile, profile, sizeof(h->profile));
        g_strlcpy(h->reason, reason ? reason : "", sizeof(h->reason));
        g_strlcpy(h->app_id, app_id ? app_id : "", sizeof(h->app_id));
        const char *s = g_dbus_method_invocation_get_sender(invocation);
        g_strlcpy(h->sender, s ? s : "", sizeof(h->sender));
        g_ptr_array_add(b->ppd_holds, h);
        update_effective_profile(b, TRUE);
        ppd_emit_holds(b);
        g_dbus_method_invocation_return_value(invocation,
                                              g_variant_new("(u)", h->cookie));
        return;
    }
    if (!strcmp(method_name, "ReleaseProfile")) {
        guint32 cookie;
        gboolean found = FALSE;
        g_variant_get(parameters, "(u)", &cookie);
        if (b->ppd_holds) {
            for (guint i = 0; i < b->ppd_holds->len; i++) {
                struct ppd_hold *h = g_ptr_array_index(b->ppd_holds, i);
                if (h->cookie == cookie) {
                    ppd_release_hold_at(b, i, TRUE);
                    found = TRUE;
                    break;
                }
            }
        }
        if (!found) {
            g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                G_DBUS_ERROR_INVALID_ARGS, "unknown cookie %u", cookie);
            return;
        }
        update_effective_profile(b, TRUE);
        ppd_emit_holds(b);
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
        G_DBUS_ERROR_UNKNOWN_METHOD, "unknown method %s", method_name);
}

static void ppd_name_owner_changed(GDBusConnection *connection,
                                   const gchar *sender_name,
                                   const gchar *object_path,
                                   const gchar *interface_name,
                                   const gchar *signal_name,
                                   GVariant *parameters,
                                   gpointer user_data)
{
    const char *name, *old_owner, *new_owner;
    struct backend *b = user_data;
    gboolean changed = FALSE;

    (void)connection; (void)sender_name; (void)object_path;
    (void)interface_name; (void)signal_name;
    g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
    if (!old_owner[0] || !b->ppd_holds)
        return;
    for (guint i = b->ppd_holds->len; i > 0; i--) {
        struct ppd_hold *h = g_ptr_array_index(b->ppd_holds, i - 1);
        if (!strcmp(h->sender, old_owner)) {
            ppd_release_hold_at(b, i - 1, TRUE);
            changed = TRUE;
        }
    }
    if (changed) {
        update_effective_profile(b, TRUE);
        ppd_emit_holds(b);
    }
}

static const GDBusInterfaceVTable ppd_vtable = {
    .method_call = ppd_method_call,
    .get_property = ppd_get_property,
    .set_property = ppd_set_property,
};

static void ppd_setup(struct backend *b)
{
    GError *error = NULL;
    GDBusNodeInfo *node;

    if (!b->ppd_holds)
        b->ppd_holds = g_ptr_array_new_with_free_func(g_free);
    b->ppd_next_cookie = 1;
    b->ppd_conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &error);
    if (!b->ppd_conn) {
        log_err("PPD: cannot connect system bus: %s",
                error ? error->message : "unknown");
        if (error)
            g_clear_error(&error);
        return;
    }
    node = g_dbus_node_info_new_for_xml(PPD_XML, &error);
    if (!node) {
        log_err("PPD: XML error: %s", error ? error->message : "unknown");
        if (error)
            g_clear_error(&error);
        return;
    }
    guint reg = g_dbus_connection_register_object(b->ppd_conn, PPD_PATH,
        node->interfaces[0], &ppd_vtable, b, NULL, &error);
    g_dbus_node_info_unref(node);
    if (!reg) {
        log_err("PPD: register failed: %s", error ? error->message : "unknown");
        if (error)
            g_clear_error(&error);
        return;
    }
    b->ppd_signal_id = g_dbus_connection_signal_subscribe(b->ppd_conn,
        "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged",
        "/org/freedesktop/DBus", NULL, G_DBUS_SIGNAL_FLAGS_NONE,
        ppd_name_owner_changed, b, NULL);
    b->ppd_owner_id = g_bus_own_name_on_connection(b->ppd_conn, PPD_BUS_NAME,
        G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
    if (log_verbose)
        log_err("PPD: registered %s at %s", PPD_BUS_NAME, PPD_PATH);
}

/* ------------------------------------------------------------------------- */
/* 会话管理：picker / 桌面会话 / Steam SessionManagement1                     */
/* Session management: picker / desktop sessions / Steam SessionManagement1 */
/* ------------------------------------------------------------------------- */
#define PICKER_DEFAULT_FILE "/etc/armdeck-picker/default-session"
#define DEFAULT_DESKTOP_FILE "/var/lib/armdeck/default-desktop-session"

static gboolean valid_session_id_token(const char *id)
{
    if (!id || !id[0] || strlen(id) > 96)
        return FALSE;
    if (strstr(id, ".."))
        return FALSE;
    for (const char *p = id; *p; p++) {
        if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_' && *p != '.')
            return FALSE;
    }
    return TRUE;
}

static char *strip_desktop_suffix(const char *name)
{
    if (!name)
        return g_strdup("");
    if (g_str_has_suffix(name, ".desktop"))
        return g_strndup(name, strlen(name) - strlen(".desktop"));
    return g_strdup(name);
}

static gboolean session_desktop_file_exists(const char *id)
{
    char path[PATH_MAX];

    if (!valid_session_id_token(id))
        return FALSE;
    snprintf(path, sizeof(path), "/usr/share/wayland-sessions/%s.desktop", id);
    if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
        return TRUE;
    snprintf(path, sizeof(path), "/usr/share/xsessions/%s.desktop", id);
    return g_file_test(path, G_FILE_TEST_IS_REGULAR);
}

static gboolean is_valid_desktop_session_id(const char *id)
{
    if (!id || !id[0] || !strcmp(id, "armdeck-steam"))
        return FALSE;
    return session_desktop_file_exists(id);
}

static gint session_id_compare(gconstpointer a, gconstpointer b)
{
    const char *sa = *(const char * const *)a;
    const char *sb = *(const char * const *)b;
    return g_strcmp0(sa, sb);
}

static GPtrArray *collect_desktop_session_ids(void)
{
    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    const char *dirs[] = { "/usr/share/wayland-sessions",
                           "/usr/share/xsessions" };
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    for (size_t i = 0; i < G_N_ELEMENTS(dirs); i++) {
        GDir *dir = g_dir_open(dirs[i], 0, NULL);
        const char *name;
        if (!dir)
            continue;
        while ((name = g_dir_read_name(dir))) {
            if (!g_str_has_suffix(name, ".desktop"))
                continue;
            char *id = strip_desktop_suffix(name);
            if (!is_valid_desktop_session_id(id) ||
                g_hash_table_contains(seen, id)) {
                g_free(id);
                continue;
            }
            g_hash_table_add(seen, g_strdup(id));
            g_ptr_array_add(out, id);
        }
        g_dir_close(dir);
    }
    g_hash_table_destroy(seen);
    g_ptr_array_sort(out, session_id_compare);
    return out;
}

static gboolean write_root_text_file(const char *path, const char *text)
{
    char dir[PATH_MAX], tmp[PATH_MAX];
    char *slash;
    int fd;
    size_t len;
    ssize_t n;

    g_strlcpy(dir, path, sizeof(dir));
    slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        if (dir[0] && g_mkdir_with_parents(dir, 0755) != 0)
            return FALSE;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return FALSE;
    len = strlen(text);
    n = write(fd, text, len);
    close(fd);
    if (n != (ssize_t)len) {
        unlink(tmp);
        return FALSE;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return FALSE;
    }
    return TRUE;
}

static char *read_default_desktop_id(void)
{
    char buf[256];
    GPtrArray *sessions;
    char *fallback;

    if (read_text(DEFAULT_DESKTOP_FILE, buf, sizeof(buf)) == 0 && buf[0]) {
        char *id = strip_desktop_suffix(buf);
        if (is_valid_desktop_session_id(id))
            return id;
        g_free(id);
    }
    if (read_text(PICKER_DEFAULT_FILE, buf, sizeof(buf)) == 0 && buf[0]) {
        char *id = strip_desktop_suffix(buf);
        if (is_valid_desktop_session_id(id))
            return id;
        g_free(id);
    }
    if (session_desktop_file_exists("taiji-compositor"))
        return g_strdup("taiji-compositor");
    sessions = collect_desktop_session_ids();
    fallback = sessions->len ? g_strdup(g_ptr_array_index(sessions, 0)) : NULL;
    g_ptr_array_free(sessions, TRUE);
    return fallback;
}

static char *read_picker_default_id(void)
{
    char buf[256];

    if (read_text(PICKER_DEFAULT_FILE, buf, sizeof(buf)) == 0 && buf[0]) {
        char *id = strip_desktop_suffix(buf);
        if (!strcmp(id, "armdeck-steam") || is_valid_desktop_session_id(id))
            return id;
        g_free(id);
    }
    return g_strdup("armdeck-steam");
}

static gboolean write_picker_default_id(const char *id)
{
    char *text;
    gboolean ok;

    if (!id || !id[0])
        return FALSE;
    if (strcmp(id, "armdeck-steam") != 0 && !is_valid_desktop_session_id(id))
        return FALSE;
    text = g_strdup_printf("%s\n", id);
    ok = write_root_text_file(PICKER_DEFAULT_FILE, text);
    g_free(text);
    return ok;
}

static GVariant *root_get_prop(struct backend *b, const char *prop)
{
    if (!strcmp(prop, "Profile"))
        return g_variant_new_string(b->profile);
    if (!strcmp(prop, "SuggestedDefaultProfile"))
        return g_variant_new_string("balanced");
    if (!strcmp(prop, "AvailablePerformanceProfiles")) {
        const char *vals[] = { "low-power", "balanced", "performance", NULL };
        return g_variant_new_strv(vals, -1);
    }
    if (!strcmp(prop, "CpuScalingGovernor"))
        return g_variant_new_string(b->cpu_governor);
    if (!strcmp(prop, "AvailableCpuScalingGovernors")) {
        const char **vals = g_new0(const char *, b->hw.cpu_governors->len + 1);
        for (guint i = 0; i < b->hw.cpu_governors->len; i++)
            vals[i] = g_ptr_array_index(b->hw.cpu_governors, i);
        GVariant *v = g_variant_new_strv(vals, b->hw.cpu_governors->len);
        g_free(vals);
        return v;
    }
    if (!strcmp(prop, "GpuPerformanceLevel"))
        return g_variant_new_string(b->gpu_level);
    if (!strcmp(prop, "AvailableGpuPerformanceLevels")) {
        const char *vals[] = { "auto", "manual", NULL };
        if (!b->hw.have_gpu)
            return g_variant_new_strv(NULL, 0);
        return g_variant_new_strv(vals, -1);
    }
    if (!strcmp(prop, "ManualGpuClock"))
        return g_variant_new_uint32((guint32)b->manual_gpu_mhz);
    if (!strcmp(prop, "ManualGpuClockMin"))
        return g_variant_new_uint32((guint32)b->manual_gpu_min_mhz);
    if (!strcmp(prop, "ManualGpuClockMax"))
        return g_variant_new_uint32((guint32)b->manual_gpu_max_mhz);
    if (!strcmp(prop, "TdpLimit"))
        return g_variant_new_uint32((guint32)b->tdp_limit);
    if (!strcmp(prop, "TdpLimitMin"))
        return g_variant_new_uint32((guint32)b->hw.tdp_min);
    if (!strcmp(prop, "TdpLimitMax"))
        return g_variant_new_uint32((guint32)b->hw.tdp_max);
    if (!strcmp(prop, "MaxChargeLevel")) {
        long v;
        if (!b->have_charge_limit)
            return NULL;
        v = read_long(b->charge_limit_path, -1);
        if (v < 0)
            return NULL;
        return g_variant_new_int32((gint32)v);
    }
    if (!strcmp(prop, "SuggestedMinimumLimit")) {
        if (!b->have_charge_limit)
            return NULL;
        return g_variant_new_int32((gint32)b->charge_limit_min);
    }
    if (!strcmp(prop, "DefaultDesktopSession")) {
        char *id = read_default_desktop_id();
        char *name = id ? g_strdup_printf("%s.desktop", id) : g_strdup("");
        GVariant *v = g_variant_new_string(name ? name : "");
        g_free(name);
        g_free(id);
        return v;
    }
    if (!strcmp(prop, "DefaultLoginMode")) {
        char *id = read_picker_default_id();
        const char *mode = (!strcmp(id, "armdeck-steam")) ? "game" : "desktop";
        g_free(id);
        return g_variant_new_string(mode);
    }
    return NULL;
}

static gboolean root_set_prop(struct backend *b, const char *prop,
                              GVariant *value, GError **error)
{
    if (!strcmp(prop, "Profile")) {
        const char *profile = g_variant_get_string(value, NULL);
        if (!valid_profile(profile)) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "unsupported profile: %s", profile);
            return FALSE;
        }
        select_base_profile(b, profile, TRUE);
        return TRUE;
    }
    if (!strcmp(prop, "CpuScalingGovernor")) {
        const char *gov = g_variant_get_string(value, NULL);
        if (!list_contains(b->hw.cpu_governors, gov)) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "unsupported governor: %s", gov);
            return FALSE;
        }
        g_strlcpy(b->cpu_governor, gov, sizeof(b->cpu_governor));
        apply_all(b);
        save_state(b);
        root_emit_prop(b, "CpuScalingGovernor", g_variant_new_string(b->cpu_governor));
        return TRUE;
    }
    if (!strcmp(prop, "GpuPerformanceLevel")) {
        const char *level = g_variant_get_string(value, NULL);
        if (strcmp(level, "auto") && strcmp(level, "manual")) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "unsupported GPU level: %s", level);
            return FALSE;
        }
        if (!strcmp(level, "manual") && !b->hw.have_gpu) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_NOT_SUPPORTED,
                        "GPU clock control unavailable");
            return FALSE;
        }
        g_strlcpy(b->gpu_level, level, sizeof(b->gpu_level));
        apply_all(b);
        save_state(b);
        root_emit_prop(b, "GpuPerformanceLevel", g_variant_new_string(b->gpu_level));
        return TRUE;
    }
    if (!strcmp(prop, "ManualGpuClock")) {
        guint32 mhz = g_variant_get_uint32(value);
        if (mhz < (guint32)b->manual_gpu_min_mhz)
            mhz = (guint32)b->manual_gpu_min_mhz;
        if (mhz > (guint32)b->manual_gpu_max_mhz)
            mhz = (guint32)b->manual_gpu_max_mhz;
        b->manual_gpu_mhz = (int)mhz;
        apply_all(b);
        save_state(b);
        root_emit_prop(b, "ManualGpuClock", g_variant_new_uint32((guint32)b->manual_gpu_mhz));
        return TRUE;
    }
    if (!strcmp(prop, "TdpLimit")) {
        guint32 tdp = g_variant_get_uint32(value);
        if (tdp < (guint32)b->hw.tdp_min)
            tdp = (guint32)b->hw.tdp_min;
        if (tdp > (guint32)b->hw.tdp_max)
            tdp = (guint32)b->hw.tdp_max;
        b->tdp_limit = (int)tdp;
        if (b->ac_online)
            b->ac_tdp = b->tdp_limit;
        else
            b->battery_tdp = b->tdp_limit;
        apply_all(b);
        save_state(b);
        root_emit_prop(b, "TdpLimit", g_variant_new_uint32((guint32)b->tdp_limit));
        return TRUE;
    }
    if (!strcmp(prop, "MaxChargeLevel")) {
        gint32 level;
        char text[32];
        if (!b->have_charge_limit) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_NOT_SUPPORTED,
                        "battery charge limit unavailable");
            return FALSE;
        }
        level = g_variant_get_int32(value);
        if (level <= 0)
            level = 100;
        if (level < b->charge_limit_min)
            level = b->charge_limit_min;
        if (level > 100)
            level = 100;
        snprintf(text, sizeof(text), "%d", level);
        if (write_text(b->charge_limit_path, text) < 0) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                        "write %s failed: %s", b->charge_limit_path,
                        strerror(errno));
            return FALSE;
        }
        root_emit_prop(b, "MaxChargeLevel", g_variant_new_int32(level));
        return TRUE;
    }
    if (!strcmp(prop, "DefaultDesktopSession")) {
        const char *raw = g_variant_get_string(value, NULL);
        char *id = strip_desktop_suffix(raw);
        char *text;
        char *cur;

        if (!is_valid_desktop_session_id(id)) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "invalid desktop session: %s", raw);
            g_free(id);
            return FALSE;
        }
        text = g_strdup_printf("%s\n", id);
        if (!write_root_text_file(DEFAULT_DESKTOP_FILE, text)) {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                        "cannot write %s", DEFAULT_DESKTOP_FILE);
            g_free(text);
            g_free(id);
            return FALSE;
        }
        g_free(text);
        cur = read_picker_default_id();
        if (strcmp(cur, "armdeck-steam") != 0)
            write_picker_default_id(id);
        g_free(cur);
        g_free(id);
        root_emit_prop(b, "DefaultDesktopSession",
                       root_get_prop(b, "DefaultDesktopSession"));
        return TRUE;
    }
    if (!strcmp(prop, "DefaultLoginMode")) {
        const char *mode = g_variant_get_string(value, NULL);
        if (!strcmp(mode, "game")) {
            if (!write_picker_default_id("armdeck-steam")) {
                g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                            "cannot write %s", PICKER_DEFAULT_FILE);
                return FALSE;
            }
        } else if (!strcmp(mode, "desktop")) {
            char *id = read_default_desktop_id();
            if (!id || !write_picker_default_id(id)) {
                g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                            "no valid desktop session");
                g_free(id);
                return FALSE;
            }
            g_free(id);
        } else {
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "unsupported login mode: %s", mode);
            return FALSE;
        }
        root_emit_prop(b, "DefaultLoginMode", root_get_prop(b, "DefaultLoginMode"));
        root_emit_prop(b, "DefaultDesktopSession",
                       root_get_prop(b, "DefaultDesktopSession"));
        return TRUE;
    }
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                "unknown property: %s", prop);
    return FALSE;
}

/* ------------------------------------------------------------------------- */
/* 本地 root <-> session 通信（Unix socket，避免系统总线策略依赖）              */
/* Local root <-> session communication (Unix socket, avoids system bus policy dependency) */
/* ------------------------------------------------------------------------- */
#define BACKEND_SOCKET "/run/armdeck/powermgr.sock"

static const char *ROOT_PROPS[] = {
    "Profile", "SuggestedDefaultProfile", "AvailablePerformanceProfiles",
    "CpuScalingGovernor", "AvailableCpuScalingGovernors",
    "GpuPerformanceLevel", "AvailableGpuPerformanceLevels",
    "ManualGpuClock", "ManualGpuClockMin", "ManualGpuClockMax",
    "TdpLimit", "TdpLimitMin", "TdpLimitMax",
    "MaxChargeLevel", "SuggestedMinimumLimit",
    "DefaultDesktopSession", "DefaultLoginMode",
};

static const char *variant_type_code(GVariant *v)
{
    const GVariantType *t = g_variant_get_type(v);
    if (g_variant_type_equal(t, G_VARIANT_TYPE_STRING))
        return "s";
    if (g_variant_type_equal(t, G_VARIANT_TYPE_UINT32))
        return "u";
    if (g_variant_type_equal(t, G_VARIANT_TYPE_INT32))
        return "i";
    if (g_variant_type_equal(t, G_VARIANT_TYPE_STRING_ARRAY))
        return "as";
    return "?";
}

static gchar *variant_to_wire(GVariant *v)
{
    const GVariantType *t = g_variant_get_type(v);
    if (g_variant_type_equal(t, G_VARIANT_TYPE_STRING))
        return g_strdup(g_variant_get_string(v, NULL));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_UINT32))
        return g_strdup_printf("%u", g_variant_get_uint32(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_INT32))
        return g_strdup_printf("%d", g_variant_get_int32(v));
    if (g_variant_type_equal(t, G_VARIANT_TYPE_STRING_ARRAY)) {
        gsize len = 0;
        const gchar * const *strv = g_variant_get_strv(v, &len);
        GString *out = g_string_new(NULL);
        for (gsize i = 0; i < len; i++) {
            if (i)
                g_string_append_c(out, ',');
            g_string_append(out, strv[i]);
        }
        g_free((gpointer)strv);
        return g_string_free(out, FALSE);
    }
    return g_strdup("");
}

static GVariant *wire_to_variant(const char *type, const char *value)
{
    if (!strcmp(type, "s"))
        return g_variant_new_string(value ? value : "");
    if (!strcmp(type, "u"))
        return g_variant_new_uint32((guint32)strtoul(value ? value : "0", NULL, 10));
    if (!strcmp(type, "i"))
        return g_variant_new_int32((gint32)strtol(value ? value : "0", NULL, 10));
    if (!strcmp(type, "as")) {
        if (!value || !value[0]) {
            const gchar *empty[] = { NULL };
            return g_variant_new_strv(empty, 0);
        }
        gchar **parts = g_strsplit(value, ",", -1);
        GVariant *v = g_variant_new_strv((const gchar * const *)parts,
                                         (gssize)g_strv_length(parts));
        g_strfreev(parts);
        return v;
    }
    return NULL;
}

static gchar *backend_get_all_wire(struct backend *b)
{
    GString *out = g_string_new("BEGIN\n");

    for (size_t i = 0; i < G_N_ELEMENTS(ROOT_PROPS); i++) {
        GVariant *v = root_get_prop(b, ROOT_PROPS[i]);
        gchar *text;
        if (!v)
            continue;
        text = variant_to_wire(v);
        g_string_append_printf(out, "%s\t%s\t%s\n", ROOT_PROPS[i],
                               variant_type_code(v), text);
        g_free(text);
        g_variant_unref(g_variant_ref_sink(v));
    }
    g_string_append(out, "END\n");
    return g_string_free(out, FALSE);
}

static gboolean root_set_wire(struct backend *b, const char *prop,
                              const char *type, const char *text,
                              GString *reply)
{
    GVariant *value = wire_to_variant(type, text);
    GError *error = NULL;

    if (!value) {
        g_string_append_printf(reply, "ERR\tunsupported type %s\n", type);
        return FALSE;
    }
    if (!root_set_prop(b, prop, value, &error)) {
        g_string_append_printf(reply, "ERR\t%s\n",
                               error ? error->message : "set failed");
        if (error)
            g_clear_error(&error);
        g_variant_unref(g_variant_ref_sink(value));
        return FALSE;
    }
    g_variant_unref(g_variant_ref_sink(value));
    g_string_append(reply, "OK\n");
    return TRUE;
}

static gboolean root_session_action(const char *target, const char *arg,
                                    GString *reply)
{
    char unit[160];
    char *id = NULL;
    char *argv[5];
    gint status = 0;
    GError *error = NULL;
    gchar *out = NULL;
    gchar *errout = NULL;
    gboolean spawned;

    if (!target || !target[0]) {
        g_string_append(reply, "ERR\tbad request\n");
        return FALSE;
    }
    if (!strcmp(target, "picker") || !strcmp(target, "gamescope")) {
        snprintf(unit, sizeof(unit), "armdeck-session-select@%s.service", target);
    } else if (!strcmp(target, "session") && arg && arg[0]) {
        id = strip_desktop_suffix(arg);
        if (!is_valid_desktop_session_id(id) || strlen(id) > 96) {
            g_string_append(reply, "ERR\tinvalid desktop session\n");
            g_free(id);
            return FALSE;
        }
        snprintf(unit, sizeof(unit), "armdeck-session-select@%s.service", id);
    } else if (!strcmp(target, "clean-temp")) {
        unlink("/etc/sddm.conf.d/30-armdeck-session.conf");
        g_string_append(reply, "OK\n");
        return TRUE;
    } else {
        g_string_append(reply, "ERR\tunknown action\n");
        return FALSE;
    }

    /* 会话切换动作放到 system.slice 的模板 unit 中执行，避免被当前会话退出杀掉。 */
    /* Run session switch actions in a template unit under system.slice so they are not killed when the current session exits. */
    argv[0] = "/usr/bin/systemctl";
    argv[1] = "start";
    argv[2] = "--no-block";
    argv[3] = unit;
    argv[4] = NULL;
    spawned = g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                           &out, &errout, &status, &error);
    g_free(out);
    g_free(errout);
    if (!spawned) {
        g_string_append_printf(reply, "ERR\tcannot run systemctl: %s\n",
                               error ? error->message : "unknown");
        if (error)
            g_clear_error(&error);
        g_free(id);
        return FALSE;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        log_err("session action %s failed (status=%d)", unit, status);
        g_string_append(reply, "ERR\tsystemctl start failed\n");
        g_free(id);
        return FALSE;
    }
    log_err("session action queued: %s", unit);
    g_string_append(reply, "OK\n");
    g_free(id);
    return TRUE;
}

static gchar *root_handle_line(struct backend *b, const char *line)
{
    GString *reply = g_string_new(NULL);
    gchar **fields = g_strsplit(line, "\t", 3);

    if (fields[0] && !strcmp(fields[0], "GETALL") && !fields[1]) {
        g_strfreev(fields);
        g_free(reply);
        return backend_get_all_wire(b);
    }
    if (fields[0] && !strcmp(fields[0], "GET") && fields[1]) {
        GVariant *v = root_get_prop(b, fields[1]);
        if (!v) {
            g_string_append_printf(reply, "ERR\tunknown property %s\n", fields[1]);
        } else {
            gchar *text = variant_to_wire(v);
            g_string_append_printf(reply, "OK\t%s\t%s\n",
                                   variant_type_code(v), text);
            g_free(text);
            g_variant_unref(g_variant_ref_sink(v));
        }
    } else if (fields[0] && !strcmp(fields[0], "SET") && fields[1] && fields[2]) {
        const char *type = "s";
        if (!strcmp(fields[1], "ManualGpuClock") ||
            !strcmp(fields[1], "TdpLimit"))
            type = "u";
        else if (!strcmp(fields[1], "MaxChargeLevel"))
            type = "i";
        root_set_wire(b, fields[1], type, fields[2], reply);
    } else if (fields[0] && !strcmp(fields[0], "ACTION") && fields[1]) {
        root_session_action(fields[1], fields[2], reply);
    } else {
        g_string_append(reply, "ERR\tbad request\n");
    }
    g_strfreev(fields);
    return g_string_free(reply, FALSE);
}

static gboolean on_socket_incoming(GSocketService *service,
                                   GSocketConnection *connection,
                                   GObject *source_object, gpointer user_data)
{
    struct backend *b = user_data;
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    GDataInputStream *din = g_data_input_stream_new(in);
    gchar *line = NULL;
    gsize len = 0;
    GError *error = NULL;
    gchar *reply;

    (void)service; (void)source_object;
    g_data_input_stream_set_newline_type(din, G_DATA_STREAM_NEWLINE_TYPE_LF);
    line = g_data_input_stream_read_line(din, &len, NULL, &error);
    if (!line) {
        if (error)
            g_clear_error(&error);
        g_object_unref(din);
        return TRUE;
    }
    reply = root_handle_line(b, line);
    g_free(line);
    if (!g_output_stream_write_all(out, reply, strlen(reply), NULL, NULL, &error)) {
        if (error) {
            log_err("socket write failed: %s", error->message);
            g_clear_error(&error);
        }
    }
    g_output_stream_flush(out, NULL, NULL);
    g_free(reply);
    g_object_unref(din);
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

static gboolean on_quit_signal(gpointer user_data)
{
    GMainLoop *loop = user_data;
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

static int run_system(void)
{
    struct backend *b = &g_backend;
    GError *error = NULL;
    GMainLoop *loop;
    GSocketService *service;
    GSocketAddress *addr;
    struct passwd *pw;
    char sockdir[PATH_MAX];

    memset(b, 0, sizeof(*b));
    g_strlcpy(b->profile, "balanced", sizeof(b->profile));
    g_strlcpy(b->ac_profile, "balanced", sizeof(b->ac_profile));
    g_strlcpy(b->battery_profile, "balanced", sizeof(b->battery_profile));
    g_strlcpy(b->gpu_level, "auto", sizeof(b->gpu_level));

    detect_device_profile(&b->hw);
    probe_cpu(&b->hw);
    probe_gpu(&b->hw);
    probe_battery(b);
    probe_fan(b);

    if (b->hw.cpu_policies->len == 0) {
        log_err("no CPU cpufreq policies found; power control unavailable");
        return 1;
    }
    b->ac_tdp = b->hw.tdp_default;
    b->battery_tdp = b->hw.tdp_default;
    b->tdp_limit = b->hw.tdp_default;
    if (b->hw.have_gpu) {
        b->manual_gpu_min_mhz = (int)(*(long *)g_ptr_array_index(b->hw.gpu.freqs, 0) / 1000000L);
        b->manual_gpu_max_mhz = (int)(b->hw.gpu.base_max / 1000000L);
        b->manual_gpu_mhz = b->manual_gpu_max_mhz;
    }
    b->cpu_governor[0] = 0;
    load_state(b);
    b->ac_online = battery_ac_online();
    b->ac_known = TRUE;
    {
        const char *sp = source_profile(b);
        g_strlcpy(b->profile, sp, sizeof(b->profile));
        b->tdp_limit = source_tdp(b);
    }
    if (!b->cpu_governor[0] || !list_contains(b->hw.cpu_governors, b->cpu_governor))
        g_strlcpy(b->cpu_governor, profile_default_governor(b, b->profile),
                  sizeof(b->cpu_governor));
    if (b->hw.have_gpu && !strcmp(b->gpu_level, "manual") &&
        (b->manual_gpu_mhz < b->manual_gpu_min_mhz ||
         b->manual_gpu_mhz > b->manual_gpu_max_mhz))
        b->manual_gpu_mhz = b->manual_gpu_max_mhz;

    g_strlcpy(sockdir, BACKEND_SOCKET, sizeof(sockdir));
    char *slash = strrchr(sockdir, '/');
    if (slash) {
        *slash = 0;
        g_mkdir_with_parents(sockdir, 0775);
    }
    unlink(BACKEND_SOCKET);

    loop = g_main_loop_new(NULL, FALSE);
    service = g_socket_service_new();
    addr = g_unix_socket_address_new(BACKEND_SOCKET);
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(service), addr,
                                       G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_DEFAULT,
                                       NULL, NULL, &error)) {
        log_err("cannot listen on %s: %s", BACKEND_SOCKET, error->message);
        g_clear_error(&error);
        g_object_unref(addr);
        g_object_unref(service);
        g_main_loop_unref(loop);
        return 1;
    }
    g_object_unref(addr);
    pw = getpwnam("armdeck");
    if (pw)
        chown(BACKEND_SOCKET, 0, pw->pw_gid);
    chmod(BACKEND_SOCKET, pw ? 0660 : 0666);
    g_signal_connect(service, "incoming", G_CALLBACK(on_socket_incoming), b);
    g_socket_service_start(service);

    ppd_setup(b);
    apply_all(b);
    fan_tick(b);
    vpower_publish(b);
    g_timeout_add_seconds(3, on_fan_timer, b);
    g_timeout_add_seconds(2, on_vpower_timer, b);
    g_unix_signal_add(SIGTERM, on_quit_signal, loop);
    g_unix_signal_add(SIGINT, on_quit_signal, loop);
    log_err("started: %s [%s] TDP %d..%dW context=%s",
            b->hw.model, b->hw.compatible, b->hw.tdp_min, b->hw.tdp_max,
            b->hw.have_gpu ? "cpu+gpu" : "cpu");
    g_main_loop_run(loop);

    g_socket_service_stop(service);
    unlink(BACKEND_SOCKET);
    g_object_unref(service);
    g_main_loop_unref(loop);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* session 桥接：SteamOSManager1                                               */
/* Session bridge: SteamOSManager1 */
/* ------------------------------------------------------------------------- */
struct prop_map {
    const char *sess_iface;
    const char *sess_prop;
    const char *root_prop;
    gboolean writable;
};

static const struct prop_map PROP_MAP[] = {
    { "com.steampowered.SteamOSManager1.PerformanceProfile1",
      "AvailablePerformanceProfiles", "AvailablePerformanceProfiles", FALSE },
    { "com.steampowered.SteamOSManager1.PerformanceProfile1",
      "PerformanceProfile", "Profile", TRUE },
    { "com.steampowered.SteamOSManager1.PerformanceProfile1",
      "SuggestedDefaultPerformanceProfile", "SuggestedDefaultProfile", FALSE },
    { "com.steampowered.SteamOSManager1.CpuScaling1",
      "AvailableCpuScalingGovernors", "AvailableCpuScalingGovernors", FALSE },
    { "com.steampowered.SteamOSManager1.CpuScaling1",
      "CpuScalingGovernor", "CpuScalingGovernor", TRUE },
    { "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
      "AvailableGpuPerformanceLevels", "AvailableGpuPerformanceLevels", FALSE },
    { "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
      "GpuPerformanceLevel", "GpuPerformanceLevel", TRUE },
    { "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
      "ManualGpuClock", "ManualGpuClock", TRUE },
    { "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
      "ManualGpuClockMin", "ManualGpuClockMin", FALSE },
    { "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
      "ManualGpuClockMax", "ManualGpuClockMax", FALSE },
    { "com.steampowered.SteamOSManager1.TdpLimit1",
      "TdpLimit", "TdpLimit", TRUE },
    { "com.steampowered.SteamOSManager1.TdpLimit1",
      "TdpLimitMin", "TdpLimitMin", FALSE },
    { "com.steampowered.SteamOSManager1.TdpLimit1",
      "TdpLimitMax", "TdpLimitMax", FALSE },
    { "com.steampowered.SteamOSManager1.BatteryChargeLimit1",
      "MaxChargeLevel", "MaxChargeLevel", TRUE },
    { "com.steampowered.SteamOSManager1.BatteryChargeLimit1",
      "SuggestedMinimumLimit", "SuggestedMinimumLimit", FALSE },
    { "com.steampowered.SteamOSManager1.SessionManagement1",
      "DefaultDesktopSession", "DefaultDesktopSession", TRUE },
    { "com.steampowered.SteamOSManager1.SessionManagement1",
      "DefaultLoginMode", "DefaultLoginMode", TRUE },
};

static const char *SESSION_XML =
    "<node>"
    " <interface name='com.steampowered.SteamOSManager1.Manager2'>"
    "  <method name='ReloadConfig'/>"
    "  <property name='DeviceModel' type='(ss)' access='read'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.PerformanceProfile1'>"
    "  <property name='AvailablePerformanceProfiles' type='as' access='read'/>"
    "  <property name='PerformanceProfile' type='s' access='readwrite'/>"
    "  <property name='SuggestedDefaultPerformanceProfile' type='s' access='read'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.CpuScaling1'>"
    "  <property name='AvailableCpuScalingGovernors' type='as' access='read'/>"
    "  <property name='CpuScalingGovernor' type='s' access='readwrite'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.GpuPerformanceLevel1'>"
    "  <property name='AvailableGpuPerformanceLevels' type='as' access='read'/>"
    "  <property name='GpuPerformanceLevel' type='s' access='readwrite'/>"
    "  <property name='ManualGpuClock' type='u' access='readwrite'/>"
    "  <property name='ManualGpuClockMin' type='u' access='read'/>"
    "  <property name='ManualGpuClockMax' type='u' access='read'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.TdpLimit1'>"
    "  <property name='TdpLimit' type='u' access='readwrite'/>"
    "  <property name='TdpLimitMin' type='u' access='read'/>"
    "  <property name='TdpLimitMax' type='u' access='read'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.BatteryChargeLimit1'>"
    "  <property name='MaxChargeLevel' type='i' access='readwrite'/>"
    "  <property name='SuggestedMinimumLimit' type='i' access='read'/>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.LowPowerMode1'>"
    "  <method name='EnterDownloadMode'>"
    "   <arg type='s' name='identifier' direction='in'/>"
    "   <arg type='h' name='handle' direction='out'/>"
    "  </method>"
    "  <method name='ListDownloadModeHandles'>"
    "   <arg type='a{su}' name='identifiers' direction='out'/>"
    "  </method>"
    " </interface>"
    " <interface name='com.steampowered.SteamOSManager1.SessionManagement1'>"
    "  <method name='SwitchToDesktopMode'/>"
    "  <method name='SwitchToGameMode'/>"
    "  <method name='SwitchToLoginMode'>"
    "   <arg type='s' name='type' direction='in'/>"
    "  </method>"
    "  <method name='SwitchToDesktopSession'>"
    "   <arg type='s' name='sessions' direction='in'/>"
    "  </method>"
    "  <property name='DefaultDesktopSession' type='s' access='readwrite'/>"
    "  <property name='DefaultLoginMode' type='s' access='readwrite'/>"
    "  <method name='ValidDesktopSessions'>"
    "   <arg type='as' name='sessions' direction='out'/>"
    "  </method>"
    "  <method name='CleanTemporarySessions'/>"
    " </interface>"
    "</node>";

static const char *OBJECT_MANAGER_XML =
    "<node>"
    " <interface name='org.freedesktop.DBus.ObjectManager'>"
    "  <method name='GetManagedObjects'>"
    "   <arg type='a{oa{sa{sv}}}' name='objects' direction='out'/>"
    "  </method>"
    "  <signal name='InterfacesAdded'>"
    "   <arg type='o'/><arg type='a{sa{sv}}'/>"
    "  </signal>"
    "  <signal name='InterfacesRemoved'>"
    "   <arg type='o'/><arg type='as'/>"
    "  </signal>"
    " </interface>"
    "</node>";

struct session_state {
    GDBusConnection *session_conn;
    GHashTable *cache; /* root_prop -> GVariant* */
    GMainLoop *loop;
    GHashTable *dl_counts; /* identifier -> GUINT_TO_POINTER(count) */
};

struct dl_handle {
    struct session_state *st;
    char *identifier;
    int rfd;
};

static gboolean dl_watch_cb(GIOChannel *channel, GIOCondition cond, gpointer data)
{
    struct dl_handle *h = data;

    (void)channel;
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        guint count = GPOINTER_TO_UINT(g_hash_table_lookup(h->st->dl_counts,
                                                           h->identifier));
        if (count > 1)
            g_hash_table_replace(h->st->dl_counts, g_strdup(h->identifier),
                                 GUINT_TO_POINTER(count - 1));
        else
            g_hash_table_remove(h->st->dl_counts, h->identifier);
        close(h->rfd);
        g_free(h->identifier);
        g_free(h);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static gboolean backend_socket_call(const char *request, GString *response)
{
    int fd;
    struct sockaddr_un sa;
    ssize_t n;
    char buf[1024];

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return FALSE;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    g_strlcpy(sa.sun_path, BACKEND_SOCKET, sizeof(sa.sun_path));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return FALSE;
    }
    n = write(fd, request, strlen(request));
    if (n != (ssize_t)strlen(request)) {
        close(fd);
        return FALSE;
    }
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        g_string_append_len(response, buf, n);
    close(fd);
    return response->len > 0;
}

static gboolean session_refresh_cache(struct session_state *st)
{
    GString *req = g_string_new("GETALL\n");
    GString *resp = g_string_new(NULL);
    gboolean ok = backend_socket_call(req->str, resp);

    g_string_free(req, TRUE);
    if (!ok) {
        g_string_free(resp, TRUE);
        return FALSE;
    }
    gchar **lines = g_strsplit(resp->str, "\n", -1);
    for (int i = 0; lines && lines[i]; i++) {
        gchar **cols = g_strsplit(lines[i], "\t", 3);
        if (cols[0] && cols[1] && cols[2]) {
            GVariant *v = wire_to_variant(cols[1], cols[2]);
            if (v)
                g_hash_table_replace(st->cache, g_strdup(cols[0]),
                                     g_variant_ref_sink(v));
        }
        g_strfreev(cols);
    }
    g_strfreev(lines);
    g_string_free(resp, TRUE);
    return TRUE;
}

static gboolean session_poll_tick(gpointer data)
{
    struct session_state *st = data;
    GHashTable *old = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                            (GDestroyNotify)g_variant_unref);

    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        const char *rp = PROP_MAP[i].root_prop;
        GVariant *v;
        if (g_hash_table_contains(old, rp))
            continue;
        v = g_hash_table_lookup(st->cache, rp);
        if (v)
            g_hash_table_insert(old, g_strdup(rp), g_variant_ref(v));
    }
    if (!session_refresh_cache(st)) {
        g_hash_table_unref(old);
        return G_SOURCE_CONTINUE;
    }
    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        GVariant *now = g_hash_table_lookup(st->cache, PROP_MAP[i].root_prop);
        GVariant *before = g_hash_table_lookup(old, PROP_MAP[i].root_prop);
        if (now && (!before || !g_variant_equal(before, now)))
            emit_prop_changed(st->session_conn, SESSION_PATH,
                              PROP_MAP[i].sess_iface, PROP_MAP[i].sess_prop, now);
    }
    g_hash_table_unref(old);
    return G_SOURCE_CONTINUE;
}

static const struct prop_map *map_by_session(const char *iface, const char *prop)
{
    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        if (!strcmp(PROP_MAP[i].sess_iface, iface) &&
            !strcmp(PROP_MAP[i].sess_prop, prop))
            return &PROP_MAP[i];
    }
    return NULL;
}

static GVariant *session_root_get(struct session_state *st, const char *root_prop)
{
    GString *req = g_string_new(NULL);
    GString *resp = g_string_new(NULL);
    GVariant *value = NULL;

    g_string_printf(req, "GET\t%s\n", root_prop);
    if (backend_socket_call(req->str, resp)) {
        gchar **cols = g_strsplit(g_strchomp(resp->str), "\t", 3);
        if (cols[0] && !strcmp(cols[0], "OK") && cols[1] && cols[2]) {
            value = wire_to_variant(cols[1], cols[2]);
            if (value)
                g_hash_table_replace(st->cache, g_strdup(root_prop),
                                     g_variant_ref_sink(g_variant_ref(value)));
        }
        g_strfreev(cols);
    }
    g_string_free(req, TRUE);
    g_string_free(resp, TRUE);
    if (!value) {
        GVariant *cached = g_hash_table_lookup(st->cache, root_prop);
        if (cached)
            value = g_variant_ref(cached);
    }
    return value;
}

static gboolean session_root_set(struct session_state *st, const char *root_prop,
                                 GVariant *value, GError **error)
{
    GString *req = g_string_new(NULL);
    GString *resp = g_string_new(NULL);
    gchar *text = variant_to_wire(value);
    gboolean ok = FALSE;

    g_string_printf(req, "SET\t%s\t%s\n", root_prop, text);
    g_free(text);
    if (!backend_socket_call(req->str, resp)) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN,
                    "armdeck-powermgr system service unavailable");
    } else if (g_str_has_prefix(resp->str, "OK")) {
        ok = TRUE;
    } else {
        gchar *msg = g_strstrip(g_strdup(resp->str));
        if (g_str_has_prefix(msg, "ERR\t"))
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                        "%s", msg + 4);
        else
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "%s", msg);
        g_free(msg);
    }
    g_string_free(req, TRUE);
    g_string_free(resp, TRUE);
    return ok;
}

static gboolean session_root_action(const char *target, const char *arg,
                                    GError **error)
{
    GString *req = g_string_new("ACTION\t");
    GString *resp = g_string_new(NULL);
    gboolean ok = FALSE;

    g_string_append(req, target);
    if (arg) {
        g_string_append_c(req, '\t');
        g_string_append(req, arg);
    }
    g_string_append_c(req, '\n');
    if (!backend_socket_call(req->str, resp)) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN,
                    "armdeck-powermgr system service unavailable");
    } else if (g_str_has_prefix(resp->str, "OK")) {
        ok = TRUE;
    } else {
        char *msg = g_strstrip(g_strdup(resp->str));
        if (g_str_has_prefix(msg, "ERR\t"))
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                        "%s", msg + 4);
        else
            g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "%s", msg);
        g_free(msg);
    }
    g_string_free(req, TRUE);
    g_string_free(resp, TRUE);
    return ok;
}

static void session_return_action(GDBusMethodInvocation *invocation,
                                  const char *target, const char *arg)
{
    GError *error = NULL;

    if (session_root_action(target, arg, &error)) {
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
        G_DBUS_ERROR_FAILED, "%s",
        error ? error->message : "session action failed");
    if (error)
        g_clear_error(&error);
}

static GVariant *session_get_property(GDBusConnection *connection,
                                      const gchar *sender,
                                      const gchar *object_path,
                                      const gchar *interface_name,
                                      const gchar *property_name,
                                      GError **error,
                                      gpointer user_data)
{
    struct session_state *st = user_data;
    const struct prop_map *m = map_by_session(interface_name, property_name);

    (void)connection; (void)sender; (void)object_path;
    if (!m) {
        if (!strcmp(interface_name, "com.steampowered.SteamOSManager1.Manager2") &&
            !strcmp(property_name, "DeviceModel"))
            return g_variant_new("(ss)", "armdeck", "generic");
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                    "unknown property %s.%s", interface_name, property_name);
        return NULL;
    }
    log_err("Get %s.%s from %s", interface_name, property_name,
            sender ? sender : "?");
    GVariant *value = session_root_get(st, m->root_prop);
    if (!value) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_FAILED,
                    "property %s unavailable", m->root_prop);
        return NULL;
    }
    return g_variant_ref_sink(value);
}

static gboolean session_set_property(GDBusConnection *connection,
                                     const gchar *sender,
                                     const gchar *object_path,
                                     const gchar *interface_name,
                                     const gchar *property_name,
                                     GVariant *value,
                                     GError **error,
                                     gpointer user_data)
{
    struct session_state *st = user_data;
    const struct prop_map *m = map_by_session(interface_name, property_name);
    GHashTable *old = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                            (GDestroyNotify)g_variant_unref);
    gboolean emitted_requested = FALSE;

    (void)connection; (void)sender; (void)object_path;
    log_err("Set %s.%s from %s", interface_name, property_name,
            sender ? sender : "?");
    if (!m || !m->writable) {
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_PROPERTY_READ_ONLY,
                    "property read-only: %s.%s", interface_name, property_name);
        g_hash_table_unref(old);
        return FALSE;
    }
    /* 记录旧的远端属性，SET 之后一次 GETALL 找出根服务可能联动修改的属性 */
    /* Record old remote properties, then do one GETALL after SET to find properties that the root service may have changed as a side effect */
    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        if (g_hash_table_contains(old, PROP_MAP[i].root_prop))
            continue;
        GVariant *cur = g_hash_table_lookup(st->cache, PROP_MAP[i].root_prop);
        if (cur)
            g_hash_table_insert(old, g_strdup(PROP_MAP[i].root_prop),
                                g_variant_ref(cur));
    }
    if (!session_root_set(st, m->root_prop, value, error)) {
        g_hash_table_unref(old);
        return FALSE;
    }
    session_refresh_cache(st);
    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        GVariant *now = g_hash_table_lookup(st->cache, PROP_MAP[i].root_prop);
        GVariant *before = g_hash_table_lookup(old, PROP_MAP[i].root_prop);
        gboolean changed = !before || !now || !g_variant_equal(before, now);
        if (now && changed) {
            emit_prop_changed(st->session_conn, SESSION_PATH,
                              PROP_MAP[i].sess_iface, PROP_MAP[i].sess_prop,
                              now);
            if (!strcmp(PROP_MAP[i].root_prop, m->root_prop))
                emitted_requested = TRUE;
        }
    }
    if (!emitted_requested) {
        GVariant *now = g_hash_table_lookup(st->cache, m->root_prop);
        if (now)
            emit_prop_changed(st->session_conn, SESSION_PATH, interface_name,
                              property_name, now);
    }
    g_hash_table_unref(old);
    return TRUE;
}

static GVariant *build_iface_props(struct session_state *st, const char *iface)
{
    GVariantBuilder props;

    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    if (!strcmp(iface, "com.steampowered.SteamOSManager1.Manager2"))
        g_variant_builder_add(&props, "{sv}", "DeviceModel",
                              g_variant_new("(ss)", "armdeck", "generic"));
    for (size_t i = 0; i < G_N_ELEMENTS(PROP_MAP); i++) {
        GVariant *v;
        if (strcmp(PROP_MAP[i].sess_iface, iface))
            continue;
        v = g_hash_table_lookup(st->cache, PROP_MAP[i].root_prop);
        if (!v)
            continue;
        g_variant_builder_add(&props, "{sv}", PROP_MAP[i].sess_prop, v);
    }
    return g_variant_builder_end(&props);
}

static void session_get_managed_objects(GDBusConnection *connection,
                                        const gchar *sender,
                                        const gchar *object_path,
                                        const gchar *interface_name,
                                        const gchar *method_name,
                                        GVariant *parameters,
                                        GDBusMethodInvocation *invocation,
                                        gpointer user_data)
{
    struct session_state *st = user_data;
    GVariantBuilder iface_map, objects;
    static const char *ifaces[] = {
        "com.steampowered.SteamOSManager1.Manager2",
        "com.steampowered.SteamOSManager1.PerformanceProfile1",
        "com.steampowered.SteamOSManager1.CpuScaling1",
        "com.steampowered.SteamOSManager1.GpuPerformanceLevel1",
        "com.steampowered.SteamOSManager1.TdpLimit1",
        "com.steampowered.SteamOSManager1.BatteryChargeLimit1",
        "com.steampowered.SteamOSManager1.LowPowerMode1",
        "com.steampowered.SteamOSManager1.SessionManagement1",
    };
    GVariant *map_variant, *objects_variant, *reply;

    (void)connection; (void)sender; (void)object_path; (void)interface_name;
    (void)method_name; (void)parameters;
    log_err("GetManagedObjects path=%s from %s", object_path ? object_path : "?",
            sender ? sender : "?");
    session_refresh_cache(st);
    g_variant_builder_init(&iface_map, G_VARIANT_TYPE("a{sa{sv}}"));
    for (size_t i = 0; i < G_N_ELEMENTS(ifaces); i++) {
        GVariant *props = build_iface_props(st, ifaces[i]);
        if (g_variant_n_children(props) == 0 &&
            strcmp(ifaces[i], "com.steampowered.SteamOSManager1.LowPowerMode1") &&
            strcmp(ifaces[i], "com.steampowered.SteamOSManager1.SessionManagement1")) {
            g_variant_unref(g_variant_ref_sink(props));
            continue;
        }
        g_variant_builder_add(&iface_map, "{s@a{sv}}", ifaces[i], props);
    }
    map_variant = g_variant_builder_end(&iface_map);

    g_variant_builder_init(&objects, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
    g_variant_builder_add(&objects, "{o@a{sa{sv}}}", SESSION_PATH, map_variant);
    objects_variant = g_variant_builder_end(&objects);
    reply = g_variant_new("(@a{oa{sa{sv}}})", objects_variant);
    g_dbus_method_invocation_return_value(invocation, reply);
}

static void session_method_call(GDBusConnection *connection,
                                const gchar *sender,
                                const gchar *object_path,
                                const gchar *interface_name,
                                const gchar *method_name,
                                GVariant *parameters,
                                GDBusMethodInvocation *invocation,
                                gpointer user_data)
{
    struct session_state *st = user_data;

    if (!strcmp(interface_name, "com.steampowered.SteamOSManager1.SessionManagement1")) {
        if (!strcmp(method_name, "SwitchToDesktopMode")) {
            session_return_action(invocation, "picker", NULL);
            return;
        }
        if (!strcmp(method_name, "SwitchToGameMode")) {
            session_return_action(invocation, "gamescope", NULL);
            return;
        }
        if (!strcmp(method_name, "SwitchToLoginMode")) {
            const char *type = NULL;
            g_variant_get(parameters, "(&s)", &type);
            if (type && !strcmp(type, "desktop")) {
                session_return_action(invocation, "picker", NULL);
                return;
            }
            if (type && !strcmp(type, "game")) {
                session_return_action(invocation, "gamescope", NULL);
                return;
            }
            g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                G_DBUS_ERROR_INVALID_ARGS, "unsupported login mode: %s",
                type ? type : "");
            return;
        }
        if (!strcmp(method_name, "SwitchToDesktopSession")) {
            const char *session = NULL;
            char *id;
            g_variant_get(parameters, "(&s)", &session);
            id = strip_desktop_suffix(session ? session : "");
            if (!valid_session_id_token(id) || !is_valid_desktop_session_id(id)) {
                g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                    G_DBUS_ERROR_INVALID_ARGS, "invalid desktop session: %s",
                    session ? session : "");
                g_free(id);
                return;
            }
            session_return_action(invocation, "session", id);
            g_free(id);
            return;
        }
        if (!strcmp(method_name, "ValidDesktopSessions")) {
            GPtrArray *ids = collect_desktop_session_ids();
            GVariantBuilder arr;
            g_variant_builder_init(&arr, G_VARIANT_TYPE("as"));
            for (guint i = 0; i < ids->len; i++) {
                const char *id = g_ptr_array_index(ids, i);
                char *name = g_strdup_printf("%s.desktop", id);
                g_variant_builder_add(&arr, "s", name);
                g_free(name);
            }
            g_ptr_array_free(ids, TRUE);
            GVariantBuilder tuple;
            g_variant_builder_init(&tuple, G_VARIANT_TYPE("(as)"));
            g_variant_builder_add_value(&tuple, g_variant_builder_end(&arr));
            g_dbus_method_invocation_return_value(invocation,
                                                  g_variant_builder_end(&tuple));
            return;
        }
        if (!strcmp(method_name, "CleanTemporarySessions")) {
            session_return_action(invocation, "clean-temp", NULL);
            return;
        }
        g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
            G_DBUS_ERROR_UNKNOWN_METHOD, "unknown method %s", method_name);
        return;
    }

    if (!strcmp(interface_name, "com.steampowered.SteamOSManager1.LowPowerMode1")) {
        if (!strcmp(method_name, "EnterDownloadMode")) {
            const char *identifier = "";
            int fds[2];
            GError *err = NULL;
            GUnixFDList *fdl;
            int idx;
            guint count;
            struct dl_handle *h;
            GIOChannel *ch;

            g_variant_get(parameters, "(&s)", &identifier);
            if (pipe(fds) < 0) {
                g_dbus_method_invocation_return_error(invocation, G_IO_ERROR,
                    G_IO_ERROR_FAILED, "pipe failed");
                return;
            }
            fdl = g_unix_fd_list_new();
            idx = g_unix_fd_list_append(fdl, fds[1], &err);
            close(fds[1]);
            if (idx < 0) {
                g_dbus_method_invocation_return_error(invocation, G_IO_ERROR,
                    G_IO_ERROR_FAILED, "fd list failed: %s",
                    err ? err->message : "unknown");
                if (err)
                    g_clear_error(&err);
                close(fds[0]);
                g_object_unref(fdl);
                return;
            }
            count = GPOINTER_TO_UINT(g_hash_table_lookup(st->dl_counts, identifier));
            g_hash_table_replace(st->dl_counts, g_strdup(identifier),
                                 GUINT_TO_POINTER(count + 1));
            h = g_new0(struct dl_handle, 1);
            h->st = st;
            h->identifier = g_strdup(identifier);
            h->rfd = fds[0];
            ch = g_io_channel_unix_new(fds[0]);
            g_io_add_watch(ch, G_IO_HUP | G_IO_ERR | G_IO_NVAL,
                           dl_watch_cb, h);
            g_io_channel_unref(ch);
            g_dbus_method_invocation_return_value_with_unix_fd_list(
                invocation, g_variant_new("(h)", 0), fdl);
            g_object_unref(fdl);
            return;
        }
        if (!strcmp(method_name, "ListDownloadModeHandles")) {
            GVariantBuilder out;
            GHashTableIter iter;
            gpointer key, val;

            g_variant_builder_init(&out, G_VARIANT_TYPE("(a{su})"));
            g_variant_builder_open(&out, G_VARIANT_TYPE("a{su}"));
            g_hash_table_iter_init(&iter, st->dl_counts);
            while (g_hash_table_iter_next(&iter, &key, &val)) {
                g_variant_builder_add(&out, "{su}", (const char *)key,
                                      (guint32)GPOINTER_TO_UINT(val));
            }
            g_variant_builder_close(&out);
            g_dbus_method_invocation_return_value(invocation,
                                                  g_variant_builder_end(&out));
            return;
        }
        g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
            G_DBUS_ERROR_UNKNOWN_METHOD, "unknown method %s", method_name);
        return;
    }
    (void)connection; (void)sender; (void)object_path; (void)parameters;
    if (!strcmp(interface_name, "com.steampowered.SteamOSManager1.Manager2") &&
        !strcmp(method_name, "ReloadConfig")) {
        session_refresh_cache(st);
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR,
                                          G_DBUS_ERROR_UNKNOWN_METHOD,
                                          "unknown method %s.%s",
                                          interface_name, method_name);
}

static const GDBusInterfaceVTable session_vtable = {
    .method_call = session_method_call,
    .get_property = session_get_property,
    .set_property = session_set_property,
};

static const GDBusInterfaceVTable object_manager_vtable = {
    .method_call = session_get_managed_objects,
    .get_property = NULL,
    .set_property = NULL,
};

static void on_session_bus_acquired(GDBusConnection *connection,
                                    const gchar *name, gpointer user_data)
{
    struct session_state *st = user_data;
    GError *error = NULL;
    GDBusNodeInfo *node;
    GDBusNodeInfo *om_node;

    (void)name;
    st->session_conn = connection;
    node = g_dbus_node_info_new_for_xml(SESSION_XML, &error);
    if (!node) {
        log_err("session XML error: %s", error->message);
        g_clear_error(&error);
        return;
    }
    for (int i = 0; node->interfaces[i]; i++) {
        guint id = g_dbus_connection_register_object(
            connection, SESSION_PATH, node->interfaces[i],
            &session_vtable, st, NULL, &error);
        if (!id) {
            log_err("register session interface %s failed: %s",
                    node->interfaces[i]->name, error->message);
            g_clear_error(&error);
        }
    }
    om_node = g_dbus_node_info_new_for_xml(OBJECT_MANAGER_XML, &error);
    if (om_node) {
        g_dbus_connection_register_object(
            connection, "/", om_node->interfaces[0],
            &object_manager_vtable, st, NULL, &error);
        if (error) {
            log_err("register ObjectManager failed: %s", error->message);
            g_clear_error(&error);
        }
    }
    log_err("acquired %s", SESSION_BUS_NAME);
}

static void on_session_name_lost(GDBusConnection *connection,
                                 const gchar *name, gpointer user_data)
{
    struct session_state *st = user_data;
    (void)connection;
    log_err("lost session bus name %s", name);
    if (st && st->loop)
        g_main_loop_quit(st->loop);
}

static int run_session(void)
{
    static struct session_state st;
    GMainLoop *loop;
    guint owner_id;

    memset(&st, 0, sizeof(st));
    st.cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                     (GDestroyNotify)g_variant_unref);
    st.dl_counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    loop = g_main_loop_new(NULL, FALSE);
    st.loop = loop;
    if (!session_refresh_cache(&st))
        log_err("warning: initial backend query failed (system service not ready?)");
    owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION, SESSION_BUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
        on_session_bus_acquired, NULL, on_session_name_lost, &st, NULL);
    g_timeout_add_seconds(2, session_poll_tick, &st);
    log_err("session bridge started");
    g_main_loop_run(loop);
    g_bus_unown_name(owner_id);
    g_hash_table_unref(st.dl_counts);
    g_hash_table_unref(st.cache);
    g_main_loop_unref(loop);
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: %s --system|--session [-v]\n", g_get_prgname());
}

int main(int argc, char **argv)
{
    int mode = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--system"))
            mode = 1;
        else if (!strcmp(argv[i], "--session"))
            mode = 2;
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
            log_verbose = TRUE;
        else {
            usage();
            return 2;
        }
    }
    if (mode == 1)
        return run_system();
    if (mode == 2)
        return run_session();
    usage();
    return 2;
}
