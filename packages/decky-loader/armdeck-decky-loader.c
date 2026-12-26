// SPDX-License-Identifier: MIT
/*
 * armdeck-decky-loader — Decky Loader ARM64 版本选择与 homebrew 初始化。
 *
 * Steam 的 UI 目前有两代：旧 webpack UI 需要 Decky 3.x，新 Vite UI 需要
 * Decky 4.x。镜像把两种 ARM64 PluginLoader 都放在 /usr/share/decky-loader，
 * 本程序在 plugin_loader.service 启动前（apply）选择匹配的一份复制到
 * /home/armdeck/homebrew/services/PluginLoader；Steam 更新 UI 时由
 * armdeck-decky-ui.path 触发 check，必要时重启 plugin_loader.service 让
 * ExecStartPre=apply 再切换。
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define DEFAULT_HOMEBREW "/home/armdeck/homebrew"
#define DEFAULT_STEAMUI  "/home/armdeck/.local/share/Steam/steamui"
#define DEFAULT_BUNDLED  "/usr/share/decky-loader"
#define ELF_MACHINE_AARCH64 0xB7
#define VITE_UI_MIN_MAJOR 4

enum ui_kind {
    UI_NONE = 0,
    UI_WEBPACK,
    UI_VITE,
};

struct version {
    int valid;
    int major;
    int minor;
    int patch;
    int final; /* 1 = 正式版, 0 = -preN */
    int pre;
};

struct loader {
    char path[PATH_MAX];
    char tag[128];
    struct version ver;
    int exists;
    int aarch64;
    enum ui_kind ui;
};

static void logmsg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("armdeck-decky-loader: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static const char *ui_name(enum ui_kind ui)
{
    switch (ui) {
    case UI_WEBPACK: return "webpack";
    case UI_VITE: return "vite";
    default: return "unknown";
    }
}

static int read_file(const char *path, size_t limit, char **out, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    size_t cap, used = 0;
    char *buf;

    if (out)
        *out = NULL;
    if (out_len)
        *out_len = 0;
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    cap = (size_t)st.st_size + 1;
    if (cap > limit)
        cap = limit;
    if (cap < 2)
        cap = 2;
    buf = malloc(cap);
    if (!buf) {
        close(fd);
        return -1;
    }
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = 0;
    if (out)
        *out = buf;
    else
        free(buf);
    if (out_len)
        *out_len = used;
    return 0;
}

static int trim_copy(const char *src, char *dst, size_t dstlen)
{
    const char *s = src ? src : "";
    const char *e;

    if (dstlen == 0)
        return -1;
    while (*s && isspace((unsigned char)*s))
        s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        e--;
    if ((size_t)(e - s) >= dstlen)
        return -1;
    memcpy(dst, s, (size_t)(e - s));
    dst[e - s] = 0;
    return 0;
}

static int parse_version(const char *text, struct version *ver)
{
    const char *s = text;
    char *end;
    long a, b, c, p = 0;
    int final = 1;

    memset(ver, 0, sizeof(*ver));
    if (!s)
        return 0;
    while (*s && isspace((unsigned char)*s))
        s++;
    if (*s == 'v' || *s == 'V')
        s++;
    errno = 0;
    a = strtol(s, &end, 10);
    if (errno || end == s || *end != '.')
        return 0;
    s = end + 1;
    b = strtol(s, &end, 10);
    if (errno || end == s || *end != '.')
        return 0;
    s = end + 1;
    c = strtol(s, &end, 10);
    if (errno || end == s)
        return 0;
    s = end;
    if (!strncmp(s, "-pre", 4)) {
        s += 4;
        p = strtol(s, &end, 10);
        if (end == s)
            return 0;
        s = end;
        final = 0;
    }
    while (*s && isspace((unsigned char)*s))
        s++;
    if (*s)
        return 0;
    ver->valid = 1;
    ver->major = (int)a;
    ver->minor = (int)b;
    ver->patch = (int)c;
    ver->final = final;
    ver->pre = (int)p;
    return 1;
}

static int version_cmp(const struct version *a, const struct version *b)
{
    if (a->major != b->major)
        return a->major > b->major ? 1 : -1;
    if (a->minor != b->minor)
        return a->minor > b->minor ? 1 : -1;
    if (a->patch != b->patch)
        return a->patch > b->patch ? 1 : -1;
    if (a->final != b->final)
        return a->final > b->final ? 1 : -1;
    if (a->pre != b->pre)
        return a->pre > b->pre ? 1 : -1;
    return 0;
}

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int tag_has_module_type(const char *start, const char *end)
{
    const char *p = start;

    while (p < end) {
        const char *q = start;
        size_t remain = (size_t)(end - p);
        if (remain < 4)
            break;
        q = p;
        while (q + 4 <= end && memcmp(q, "type", 4) != 0)
            q++;
        if (q + 4 > end)
            break;
        if (q == start || isspace((unsigned char)q[-1]) || q[-1] == '<') {
            const char *r = q + 4;
            while (r < end && isspace((unsigned char)*r))
                r++;
            if (r < end && *r == '=') {
                r++;
                while (r < end && isspace((unsigned char)*r))
                    r++;
                if (r < end && (*r == '"' || *r == '\'')) {
                    char quote = *r++;
                    if ((size_t)(end - r) >= 6 && !memcmp(r, "module", 6)) {
                        r += 6;
                        if (r < end && *r == quote)
                            return 1;
                    }
                }
            }
        }
        p = q + 4;
    }
    return 0;
}

static int has_module_script(const char *html)
{
    const char *p = html;

    while ((p = strstr(p, "<script")) != NULL) {
        const char *end = strchr(p, '>');
        if (!end)
            break;
        if (tag_has_module_type(p, end))
            return 1;
        p = end + 1;
    }
    return 0;
}

static enum ui_kind classify_steam_ui(const char *steamui)
{
    char path[PATH_MAX];
    char *index = NULL;
    char *library = NULL;
    int module_script = 0;
    int webpack_chunks = 0;
    enum ui_kind ui = UI_NONE;

    snprintf(path, sizeof(path), "%s/index.html", steamui);
    if (read_file(path, 4 * 1024 * 1024, &index, NULL) == 0)
        module_script = has_module_script(index);
    snprintf(path, sizeof(path), "%s/library.js", steamui);
    if (read_file(path, 8 * 1024 * 1024, &library, NULL) == 0)
        webpack_chunks = library && strstr(library, "webpackChunksteamui") != NULL;

    if (module_script && !webpack_chunks)
        ui = UI_VITE;
    else if (webpack_chunks && !module_script)
        ui = UI_WEBPACK;
    free(index);
    free(library);
    return ui;
}

static void loader_init(struct loader *l, const char *services_dir)
{
    char tag_path[PATH_MAX];
    char *tag_text = NULL;
    char tag[128] = "";
    unsigned char hdr[19];
    int fd;

    memset(l, 0, sizeof(*l));
    snprintf(l->path, sizeof(l->path), "%s/PluginLoader", services_dir);
    l->exists = file_exists(l->path);
    if (l->exists) {
        fd = open(l->path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t n = read(fd, hdr, sizeof(hdr));
            close(fd);
            if (n == (ssize_t)sizeof(hdr) && hdr[18] == ELF_MACHINE_AARCH64)
                l->aarch64 = 1;
        }
    }
    snprintf(tag_path, sizeof(tag_path), "%s/.loader.version", services_dir);
    if (read_file(tag_path, 4096, &tag_text, NULL) == 0) {
        trim_copy(tag_text, tag, sizeof(tag));
        free(tag_text);
    }
    snprintf(l->tag, sizeof(l->tag), "%s", tag);
    if (parse_version(l->tag, &l->ver)) {
        l->ui = l->ver.major >= VITE_UI_MIN_MAJOR ? UI_VITE : UI_WEBPACK;
    }
}

static int loader_matches_bundled(const char *bundled, enum ui_kind ui,
                                  const char *installed_path)
{
    char src[PATH_MAX];
    struct stat sa, sb;

    if (ui == UI_NONE)
        return 0;
    snprintf(src, sizeof(src), "%s/%s/PluginLoader", bundled, ui_name(ui));
    if (stat(src, &sa) != 0 || stat(installed_path, &sb) != 0)
        return 0;
    return sa.st_size == sb.st_size;
}

static enum ui_kind decide_ui(enum ui_kind steam_ui, const struct loader *installed,
                              const char *bundled)
{
    char path[PATH_MAX];
    char tag_path[PATH_MAX];
    char *tag_text = NULL;
    char tag[128] = "";
    struct version bundled_ver;

    if (!installed->exists)
        return steam_ui != UI_NONE ? steam_ui : UI_WEBPACK;
    if (!installed->aarch64) {
        if (steam_ui != UI_NONE)
            return steam_ui;
        if (installed->ui != UI_NONE)
            return installed->ui;
        return UI_WEBPACK;
    }
    /* 文件被截断/损坏时即使 .loader.version 一致也必须重装。 */
    if (installed->ui == UI_NONE || !installed->ver.valid) {
        if (steam_ui != UI_NONE)
            return steam_ui;
        return UI_WEBPACK;
    }
    if (!loader_matches_bundled(bundled, installed->ui, installed->path)) {
        if (steam_ui != UI_NONE)
            return steam_ui;
        return installed->ui;
    }
    if (steam_ui == UI_NONE)
        return UI_NONE;
    if (installed->ui != steam_ui)
        return steam_ui;

    snprintf(path, sizeof(path), "%s/%s/PluginLoader", bundled, ui_name(steam_ui));
    snprintf(tag_path, sizeof(tag_path), "%s/%s/.loader.version", bundled, ui_name(steam_ui));
    if (!file_exists(path))
        return UI_NONE;
    if (read_file(tag_path, 4096, &tag_text, NULL) != 0)
        return UI_NONE;
    trim_copy(tag_text, tag, sizeof(tag));
    free(tag_text);
    if (!parse_version(tag, &bundled_ver))
        return UI_NONE;
    if (!installed->ver.valid || version_cmp(&bundled_ver, &installed->ver) > 0)
        return steam_ui;
    return UI_NONE;
}

static uid_t target_uid = 0;
static gid_t target_gid = 0;

static void resolve_owner(const char *homebrew)
{
    struct stat st;
    struct passwd *pw;

    if (stat(homebrew, &st) == 0) {
        target_uid = st.st_uid;
        target_gid = st.st_gid;
        return;
    }
    pw = getpwnam("armdeck");
    if (pw) {
        target_uid = pw->pw_uid;
        target_gid = pw->pw_gid;
        return;
    }
    target_uid = 0;
    target_gid = 0;
}

static int mkdir_p(const char *path, mode_t mode)
{
    char buf[PATH_MAX];
    char *p;

    if (!path || !path[0] || strlen(path) >= sizeof(buf))
        return -1;
    strcpy(buf, path);
    for (p = buf + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = 0;
        if (mkdir(buf, mode) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(buf, mode) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int write_file_atomic(const char *path, const void *data, size_t len,
                             mode_t mode, uid_t uid, gid_t gid)
{
    char tmp[PATH_MAX];
    int fd;
    const char *p = data;
    size_t left = len;

    snprintf(tmp, sizeof(tmp), "%s.decky-new.%d", path, (int)getpid());
    unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0)
        return -1;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        p += n;
        left -= (size_t)n;
    }
    fchmod(fd, mode);
    if (uid != (uid_t)-1 && fchown(fd, uid, gid) != 0) {
        /* 非 root 测试时忽略 chown 失败。 */
    }
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int copy_file_atomic(const char *src, const char *dst, mode_t mode,
                            uid_t uid, gid_t gid)
{
    char tmp[PATH_MAX];
    char buf[65536];
    int in, out;

    snprintf(tmp, sizeof(tmp), "%s.decky-new.%d", dst, (int)getpid());
    unlink(tmp);
    in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return -1;
    out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out < 0) {
        close(in);
        return -1;
    }
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        ssize_t off = 0;
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(in);
            close(out);
            unlink(tmp);
            return -1;
        }
        if (n == 0)
            break;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                close(in);
                close(out);
                unlink(tmp);
                return -1;
            }
            off += w;
        }
    }
    close(in);
    fchmod(out, mode);
    if (uid != (uid_t)-1 && fchown(out, uid, gid) != 0) {
        /* 忽略 */
    }
    close(out);
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int update_settings_branch(const char *path, int branch, uid_t uid, gid_t gid)
{
    char *text = NULL;
    size_t len = 0;
    const char *colon = NULL;
    const char *num_start = NULL;
    const char *num_end = NULL;
    char *out = NULL;
    size_t out_cap = 0;
    int ret = -1;

    if (read_file(path, 1024 * 1024, &text, &len) != 0) {
        text = NULL;
        len = 0;
    }
    if (text && len > 0) {
        const char *key = strstr(text, "\"branch\"");
        if (key) {
            colon = strchr(key + 8, ':');
            if (colon) {
                num_start = colon + 1;
                while (*num_start && isspace((unsigned char)*num_start))
                    num_start++;
                num_end = num_start;
                if (*num_end == '-')
                    num_end++;
                while (*num_end && isdigit((unsigned char)*num_end))
                    num_end++;
                if (num_end == num_start)
                    num_start = NULL;
            }
        }
    }

    if (num_start) {
        size_t prefix = (size_t)(num_start - text);
        size_t suffix = len - (size_t)(num_end - text);
        char num[16];
        int n = snprintf(num, sizeof(num), "%d", branch);
        out_cap = prefix + (size_t)n + suffix + 1;
        out = malloc(out_cap);
        if (!out)
            goto done;
        memcpy(out, text, prefix);
        memcpy(out + prefix, num, (size_t)n);
        memcpy(out + prefix + n, num_end, suffix);
        out[prefix + n + suffix] = 0;
        ret = write_file_atomic(path, out, strlen(out), 0644, uid, gid);
    } else if (text && len > 0) {
        const char *brace = strrchr(text, '}');
        if (brace) {
            size_t prefix = (size_t)(brace - text);
            const char *p = brace;
            int non_empty = 0;
            char num[16];
            int n = snprintf(num, sizeof(num), "%d", branch);
            while (p > text && isspace((unsigned char)p[-1]))
                p--;
            if (p > text && p[-1] != '{')
                non_empty = 1;
            out_cap = len + 64;
            out = malloc(out_cap);
            if (!out)
                goto done;
            size_t pos = 0;
            while (pos < prefix && isspace((unsigned char)text[pos]))
                pos++;
            memcpy(out, text, prefix);
            size_t used = prefix;
            if (non_empty) {
                if (used > 0 && out[used - 1] == '}')
                    used--;
                /* 末尾去掉空白后补逗号 */
                while (used > 0 && isspace((unsigned char)out[used - 1]))
                    used--;
                out[used++] = ',';
            }
            memcpy(out + used, "\"branch\":", 9);
            used += 9;
            memcpy(out + used, num, (size_t)n);
            used += (size_t)n;
            memcpy(out + used, brace, len - (size_t)(brace - text));
            used += len - (size_t)(brace - text);
            out[used] = 0;
            ret = write_file_atomic(path, out, strlen(out), 0644, uid, gid);
        }
    } else {
        char content[64];
        int n = snprintf(content, sizeof(content), "{\"branch\": %d}\n", branch);
        ret = write_file_atomic(path, content, (size_t)n, 0644, uid, gid);
    }

done:
    free(text);
    free(out);
    return ret;
}

static int install_loader(const char *bundled, enum ui_kind target, const char *homebrew)
{
    char src[PATH_MAX], src_ver[PATH_MAX], dst[PATH_MAX], dst_ver[PATH_MAX];
    char dir[PATH_MAX], settings[PATH_MAX];
    char *tag_text = NULL;
    char tag[128] = "";
    const char *u = ui_name(target);
    int branch;

    snprintf(src, sizeof(src), "%s/%s/PluginLoader", bundled, u);
    snprintf(src_ver, sizeof(src_ver), "%s/%s/.loader.version", bundled, u);
    if (!file_exists(src)) {
        logmsg("没有内置的 %s Decky Loader：%s", u, src);
        return -1;
    }
    if (read_file(src_ver, 4096, &tag_text, NULL) == 0) {
        trim_copy(tag_text, tag, sizeof(tag));
        free(tag_text);
    }
    if (!tag[0])
        return -1;

    resolve_owner(homebrew);
    snprintf(dir, sizeof(dir), "%s", homebrew);
    if (mkdir_p(dir, 0755) != 0)
        return -1;
    snprintf(dir, sizeof(dir), "%s/services", homebrew);
    if (mkdir_p(dir, 0755) != 0)
        return -1;
    snprintf(dir, sizeof(dir), "%s/plugins", homebrew);
    if (mkdir_p(dir, 0755) != 0)
        return -1;
    snprintf(dir, sizeof(dir), "%s/settings", homebrew);
    if (mkdir_p(dir, 0755) != 0)
        return -1;

    snprintf(dst, sizeof(dst), "%s/services/PluginLoader", homebrew);
    snprintf(dst_ver, sizeof(dst_ver), "%s/services/.loader.version", homebrew);
    if (copy_file_atomic(src, dst, 0755, target_uid, target_gid) != 0) {
        logmsg("复制 %s 失败: %s", dst, strerror(errno));
        return -1;
    }
    if (write_file_atomic(dst_ver, tag, strlen(tag), 0644, target_uid, target_gid) != 0 &&
        copy_file_atomic(src_ver, dst_ver, 0644, target_uid, target_gid) != 0) {
        logmsg("写入 .loader.version 失败");
        return -1;
    }
    snprintf(settings, sizeof(settings), "%s/settings/loader.json", homebrew);
    branch = strstr(tag, "-pre") != NULL ? 1 : 0;
    update_settings_branch(settings, branch, target_uid, target_gid);
    logmsg("installed bundled %s (%s)", tag, u);
    return 0;
}

static enum ui_kind evaluate(const char *steamui, const char *bundled, const char *homebrew)
{
    char services[PATH_MAX];
    enum ui_kind ui = classify_steam_ui(steamui);
    struct loader installed;
    enum ui_kind target;

    snprintf(services, sizeof(services), "%s/services", homebrew);
    loader_init(&installed, services);
    target = decide_ui(ui, &installed, bundled);
    logmsg("Steam UI %s; installed loader %s (%s); target %s",
           ui_name(ui),
           installed.exists ? (installed.tag[0] ? installed.tag : "unknown") : "missing",
           installed.exists ? (installed.aarch64 ? "arm64" : "non-arm64") : "-",
           target == UI_NONE ? "keep" : ui_name(target));
    return target;
}

static void settled_ui(const char *steamui, double interval)
{
    enum ui_kind last = UI_NONE;
    int count = 0;
    int i;

    for (i = 0; i < 30; i++) {
        enum ui_kind ui = classify_steam_ui(steamui);
        if (ui == last)
            count++;
        else {
            last = ui;
            count = 1;
        }
        if (count >= 3)
            return;
        usleep((useconds_t)(interval * 1000000.0));
    }
}

static int run_systemctl_restart(void)
{
    pid_t pid = fork();
    int status = 0;

    if (pid == 0) {
        execl("/usr/bin/systemctl", "systemctl", "--no-block", "try-restart",
              "plugin_loader.service", (char *)NULL);
        _exit(127);
    }
    if (pid < 0)
        return -1;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return -1;
    }
    return status;
}

int main(int argc, char **argv)
{
    const char *mode;
    const char *homebrew = getenv("ARMADECK_DECKY_HOMEBREW");
    const char *steamui = getenv("ARMADECK_DECKY_STEAMUI");
    const char *bundled = getenv("ARMADECK_DECKY_BUNDLED");
    const char *interval_env = getenv("ARMADECK_DECKY_SETTLE_INTERVAL");
    double interval = 2.0;

    if (!homebrew || !homebrew[0])
        homebrew = DEFAULT_HOMEBREW;
    if (!steamui || !steamui[0])
        steamui = DEFAULT_STEAMUI;
    if (!bundled || !bundled[0])
        bundled = DEFAULT_BUNDLED;
    if (interval_env && atof(interval_env) > 0)
        interval = atof(interval_env);

    if (argc != 2 || (strcmp(argv[1], "apply") != 0 && strcmp(argv[1], "check") != 0)) {
        fprintf(stderr, "usage: %s apply|check\n", argv[0]);
        return 2;
    }
    mode = argv[1];

    if (!strcmp(mode, "apply")) {
        enum ui_kind target = evaluate(steamui, bundled, homebrew);
        if (target != UI_NONE && install_loader(bundled, target, homebrew) != 0)
            logmsg("apply failed (non-fatal)");
        return 0;
    }

    settled_ui(steamui, interval);
    {
        enum ui_kind target = evaluate(steamui, bundled, homebrew);
        if (target != UI_NONE) {
            logmsg("检测到 Steam UI 不匹配，重启 plugin_loader.service");
            if (run_systemctl_restart() != 0)
                logmsg("重启 plugin_loader.service 失败");
        }
    }
    return 0;
}
