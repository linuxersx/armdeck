// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 ArmDeck
/*
 * armdeck-update - ArmDeck 在线更新后端与 Recovery 通用执行 helper。
 * armdeck-update - ArmDeck online update backend and Recovery execution helper.
 *
 * 支持：
 *   status / check / inspect / install / apply / commit / reboot / cancel
 *   helper progress / result / verify-file / verify-squashfs / state-get /
 *          state-set / copy-progress / tar-cat / tar-extract / btrfs-create-subvol
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <linux/fs.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef FICLONE
#define FICLONE _IOW(0x94, 9, int)
#endif
#ifndef BTRFS_IOC_SUBVOL_CREATE
struct btrfs_ioctl_vol_args_local {
    long long fd;
    char name[4088];
};
#define BTRFS_IOC_SUBVOL_CREATE _IOW(0x94, 14, struct btrfs_ioctl_vol_args_local)
#endif
#ifndef BTRFS_IOC_SUBVOL_GETFLAGS
#define BTRFS_IOC_SUBVOL_GETFLAGS _IOR(0x94, 25, uint64_t)
#endif
#ifndef BTRFS_IOC_SUBVOL_SETFLAGS
#define BTRFS_IOC_SUBVOL_SETFLAGS _IOW(0x94, 26, uint64_t)
#endif
#ifndef BTRFS_SUBVOL_RDONLY
#define BTRFS_SUBVOL_RDONLY (1ULL << 1)
#endif

#ifndef RB_AUTOBOOT
#define RB_AUTOBOOT 0x01234567
#endif

/* 整卡更新默认关闭：代码保留，等待正式开放后才允许触发。
 * Whole-card update is disabled by default: code is kept for later enablement. */
#ifndef ARMDECK_ENABLE_IMAGE_UPDATE
#define ARMDECK_ENABLE_IMAGE_UPDATE 0
#endif

static int image_update_enabled(void)
{
    return ARMDECK_ENABLE_IMAGE_UPDATE ? 1 : 0;
}

#define RUN_BASE "/run/armdeck-update"
#define MAX_BOOT_FILES 32
#define MAX_WHITELIST 32
#define MAX_STR 512

/* ---------------- SHA-256 ---------------- */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t idx;
} sha256_ctx;

static const uint32_t sha_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

static uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(sha256_ctx *c, const unsigned char *p)
{
    uint32_t w[64], a, b, cc, d, e, f, g, h, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) |
               ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i-15],7) ^ ror32(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = ror32(w[i-2],17) ^ ror32(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a=c->h[0]; b=c->h[1]; cc=c->h[2]; d=c->h[3];
    e=c->h[4]; f=c->h[5]; g=c->h[6]; h=c->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = ror32(e,6) ^ ror32(e,11) ^ ror32(e,25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        t1 = h + S1 + ch + sha_k[i] + w[i];
        uint32_t S0 = ror32(a,2) ^ ror32(a,13) ^ ror32(a,22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d;
    c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}

static void sha256_init(sha256_ctx *c)
{
    c->h[0]=0x6a09e667; c->h[1]=0xbb67ae85; c->h[2]=0x3c6ef372; c->h[3]=0xa54ff53a;
    c->h[4]=0x510e527f; c->h[5]=0x9b05688c; c->h[6]=0x1f83d9ab; c->h[7]=0x5be0cd19;
    c->len = 0; c->idx = 0;
}

static void sha256_update(sha256_ctx *c, const void *data, size_t n)
{
    const unsigned char *p = data;
    c->len += n;
    while (n) {
        size_t take = 64 - c->idx;
        if (take > n) take = n;
        memcpy(c->buf + c->idx, p, take);
        c->idx += take; p += take; n -= take;
        if (c->idx == 64) { sha256_block(c, c->buf); c->idx = 0; }
    }
}

static void sha256_final(sha256_ctx *c, char out[65])
{
    uint64_t bits = c->len * 8;
    unsigned char pad = 0x80;
    static const char hex[] = "0123456789abcdef";
    int i;
    sha256_update(c, &pad, 1);
    pad = 0;
    while (c->idx != 56) sha256_update(c, &pad, 1);
    unsigned char lenb[8];
    for (i = 0; i < 8; i++) lenb[7-i] = (bits >> (i*8)) & 0xff;
    c->len -= 8;
    sha256_update(c, lenb, 8);
    for (i = 0; i < 8; i++) {
        uint32_t v = c->h[i];
        out[i*8+0] = hex[(v>>28)&15]; out[i*8+1] = hex[(v>>24)&15];
        out[i*8+2] = hex[(v>>20)&15]; out[i*8+3] = hex[(v>>16)&15];
        out[i*8+4] = hex[(v>>12)&15]; out[i*8+5] = hex[(v>>8)&15];
        out[i*8+6] = hex[(v>>4)&15];  out[i*8+7] = hex[v&15];
    }
    out[64] = 0;
}

static int sha256_fd(int fd, char out[65])
{
    sha256_ctx c;
    unsigned char buf[1 << 20];
    ssize_t n;
    sha256_init(&c);
    lseek(fd, 0, SEEK_SET);
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        sha256_update(&c, buf, (size_t)n);
    if (n < 0) return -1;
    sha256_final(&c, out);
    lseek(fd, 0, SEEK_SET);
    return 0;
}

static int sha256_file(const char *path, char out[65])
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int rc = sha256_fd(fd, out);
    close(fd);
    return rc;
}

/* ---------------- 小型 JSON 解析 ---------------- */
enum { JT_UNDEF = 0, JT_OBJECT = 1, JT_ARRAY = 2, JT_STRING = 3, JT_PRIMITIVE = 4 };

typedef struct {
    int start, end, size, parent, type;
} jtok;

static int jparse(const char *js, int len, jtok *tok, int ntok)
{
    int i, c, n = 0, p = -1, q;
    for (i = 0; i < len; i++) {
        c = (unsigned char)js[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '{' || c == '[') {
            if (n >= ntok) return -1;
            tok[n].start = i;
            tok[n].end = i + 1;
            tok[n].parent = p;
            tok[n].size = 0;
            tok[n].type = (c == '{') ? JT_OBJECT : JT_ARRAY;
            p = n++;
            continue;
        }
        if (c == '}' || c == ']') {
            if (p < 0 || (c == '}' && tok[p].type != JT_OBJECT) ||
                (c == ']' && tok[p].type != JT_ARRAY)) return -1;
            tok[p].end = i + 1;
            p = tok[p].parent;
            continue;
        }
        if (c == '"') {
            if (n >= ntok) return -1;
            tok[n].start = i + 1;
            tok[n].parent = p;
            tok[n].type = JT_STRING;
            i++;
            while (i < len) {
                c = (unsigned char)js[i];
                if (c == '\\') { i += 2; continue; }
                if (c == '"') break;
                i++;
            }
            if (i >= len) return -1;
            tok[n].end = i;
            if (p >= 0) tok[p].size++;
            n++;
            continue;
        }
        if (c == ',' || c == ':') continue;
        /* primitive / number / true / false / null */
        if (n >= ntok) return -1;
        tok[n].start = i;
        tok[n].parent = p;
        tok[n].type = JT_PRIMITIVE;
        while (i < len) {
            c = (unsigned char)js[i];
            if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' ||
                c == '\r' || c == '\n') break;
            i++;
        }
        tok[n].end = i;
        if (p >= 0) tok[p].size++;
        n++;
        i--;
    }
    (void)q;
    return n;
}

static int jtok_streq(const char *js, const jtok *t, const char *s)
{
    size_t n = strlen(s);
    return t->type == JT_STRING && (size_t)(t->end - t->start) == n &&
           memcmp(js + t->start, s, n) == 0;
}

static void jtok_copy(const char *js, const jtok *t, char *out, size_t n)
{
    int len = t->end - t->start;
    if (len < 0) len = 0;
    if ((size_t)len >= n) len = (int)n - 1;
    memcpy(out, js + t->start, (size_t)len);
    out[len] = 0;
}

static int jtok_int(const char *js, const jtok *t, long long *out)
{
    char buf[64];
    char *end = NULL;
    if (t->type != JT_PRIMITIVE) return -1;
    jtok_copy(js, t, buf, sizeof(buf));
    *out = strtoll(buf, &end, 0);
    return (end == buf) ? -1 : 0;
}

static int jtok_bool(const char *js, const jtok *t)
{
    char buf[16];
    if (t->type != JT_PRIMITIVE) return 0;
    jtok_copy(js, t, buf, sizeof(buf));
    return strcmp(buf, "true") == 0 || strcmp(buf, "1") == 0;
}

static int jfind(const char *js, jtok *tok, int ntok, int obj, const char *key)
{
    int i;
    for (i = 0; i + 1 < ntok; i++) {
        if (tok[i].parent == obj && tok[i].type == JT_STRING &&
            jtok_streq(js, &tok[i], key)) {
            /* 只接受对象键（后跟冒号），避免把字符串值误当成同名键。
             * Only accept object keys (followed by colon), not string values. */
            int p = tok[i].end + 1;
            while (js[p] == ' ' || js[p] == '\t' || js[p] == '\r' || js[p] == '\n') p++;
            if (js[p] == ':') return i + 1;
        }
    }
    return -1;
}

static int jget_str(const char *js, jtok *tok, int ntok, int obj,
                    const char *key, char *out, size_t n)
{
    int t = jfind(js, tok, ntok, obj, key);
    if (t < 0 || tok[t].type != JT_STRING) return -1;
    jtok_copy(js, &tok[t], out, n);
    return 0;
}

static int jget_int(const char *js, jtok *tok, int ntok, int obj,
                    const char *key, long long *out)
{
    int t = jfind(js, tok, ntok, obj, key);
    if (t < 0) return -1;
    return jtok_int(js, &tok[t], out);
}

static int jget_bool(const char *js, jtok *tok, int ntok, int obj,
                     const char *key)
{
    int t = jfind(js, tok, ntok, obj, key);
    if (t < 0) return 0;
    return jtok_bool(js, &tok[t]);
}

/* ---------------- manifest ---------------- */
typedef struct {
    char path[256];
    char dest[256];
    char sha[65];
    long long size;
} BootFile;

typedef struct {
    char mode[32];
    char version[64];
    char min_version[64];
    long long layout;
    int has_script;
    char script_path[256];
    char script_sha[65];
    char confirm[512];
    char reboot[32];
    BootFile boot[MAX_BOOT_FILES];
    int nboot;
    char system_path[256];
    char system_sha[65];
    long long system_size;
    int has_system;
    char image_path[256];
    char image_sha[65];
    long long image_size;
    long long image_uncompressed;
    long long image_layout;
    int has_image;
    char whitelist[MAX_WHITELIST][256];
    int nwhitelist;
} Manifest;

static int parse_manifest_buf(const char *js, size_t len, Manifest *m)
{
    jtok tok[4096];
    int nt;
    memset(m, 0, sizeof(*m));
    m->image_uncompressed = 0;
    nt = jparse(js, (int)len, tok, (int)(sizeof(tok)/sizeof(tok[0])));
    if (nt <= 0 || tok[0].type != JT_OBJECT) return -1;
    jget_str(js, tok, nt, 0, "mode", m->mode, sizeof(m->mode));
    jget_str(js, tok, nt, 0, "version", m->version, sizeof(m->version));
    jget_str(js, tok, nt, 0, "min_version", m->min_version, sizeof(m->min_version));
    jget_int(js, tok, nt, 0, "layout", &m->layout);
    jget_str(js, tok, nt, 0, "confirm", m->confirm, sizeof(m->confirm));
    jget_str(js, tok, nt, 0, "reboot", m->reboot, sizeof(m->reboot));

    int so = jfind(js, tok, nt, 0, "script");
    if (so >= 0 && tok[so].type == JT_OBJECT) {
        if (jget_str(js, tok, nt, so, "path", m->script_path, sizeof(m->script_path)) == 0 &&
            m->script_path[0]) {
            m->has_script = 1;
            jget_str(js, tok, nt, so, "sha256", m->script_sha, sizeof(m->script_sha));
        }
    }

    int arr = jfind(js, tok, nt, 0, "components");
    if (arr >= 0 && tok[arr].type == JT_ARRAY) {
        int i;
        for (i = 0; i < nt; i++) {
            if (tok[i].parent != arr || tok[i].type != JT_OBJECT) continue;
            char target[64] = "";
            jget_str(js, tok, nt, i, "target", target, sizeof(target));
            if (!strcmp(target, "esp")) {
                int files = jfind(js, tok, nt, i, "files");
                if (files >= 0 && tok[files].type == JT_ARRAY) {
                    int k;
                    for (k = 0; k < nt; k++) {
                        if (tok[k].parent != files || tok[k].type != JT_OBJECT) continue;
                        if (m->nboot >= MAX_BOOT_FILES) continue;
                        BootFile *b = &m->boot[m->nboot];
                        if (jget_str(js, tok, nt, k, "path", b->path, sizeof(b->path)) ||
                            jget_str(js, tok, nt, k, "dest", b->dest, sizeof(b->dest)))
                            continue;
                        jget_str(js, tok, nt, k, "sha256", b->sha, sizeof(b->sha));
                        jget_int(js, tok, nt, k, "size", &b->size);
                        m->nboot++;
                    }
                }
            } else if (!strcmp(target, "armdecksys")) {
                if (jget_str(js, tok, nt, i, "path", m->system_path, sizeof(m->system_path)) == 0) {
                    m->has_system = 1;
                    jget_str(js, tok, nt, i, "sha256", m->system_sha, sizeof(m->system_sha));
                    jget_int(js, tok, nt, i, "size", &m->system_size);
                }
            } else if (!strcmp(target, "usb_image")) {
                if (jget_str(js, tok, nt, i, "path", m->image_path, sizeof(m->image_path)) == 0) {
                    m->has_image = 1;
                    jget_str(js, tok, nt, i, "sha256", m->image_sha, sizeof(m->image_sha));
                    jget_int(js, tok, nt, i, "size", &m->image_size);
                    jget_int(js, tok, nt, i, "uncompressed_size", &m->image_uncompressed);
                    jget_int(js, tok, nt, i, "layout", &m->image_layout);
                }
            }
        }
    }
    int mig = jfind(js, tok, nt, 0, "migration");
    if (mig >= 0 && tok[mig].type == JT_OBJECT) {
        int wl = jfind(js, tok, nt, mig, "whitelist");
        if (wl >= 0 && tok[wl].type == JT_ARRAY) {
            int i;
            for (i = 0; i < nt && m->nwhitelist < MAX_WHITELIST; i++) {
                if (tok[i].parent == wl && tok[i].type == JT_STRING)
                    jtok_copy(js, &tok[i], m->whitelist[m->nwhitelist++], 256);
            }
        }
    }
    if (!m->mode[0]) return -1;
    if (m->has_script && !m->script_sha[0]) return -1;
    return 0;
}

static int read_file_alloc(const char *path, char **buf, size_t *len, size_t maxlen)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) < 0 || st.st_size > (off_t)maxlen) { close(fd); return -1; }
    char *p = malloc((size_t)st.st_size + 1);
    if (!p) { close(fd); return -1; }
    ssize_t got = 0;
    while (got < st.st_size) {
        ssize_t n = read(fd, p + got, (size_t)(st.st_size - got));
        if (n <= 0) break;
        got += n;
    }
    close(fd);
    if (got != st.st_size) { free(p); return -1; }
    p[got] = 0;
    *buf = p; *len = (size_t)got;
    return 0;
}

static int parse_manifest_file(const char *path, Manifest *m)
{
    char *buf = NULL; size_t len = 0;
    if (read_file_alloc(path, &buf, &len, 4 * 1024 * 1024) != 0) return -1;
    int rc = parse_manifest_buf(buf, len, m);
    free(buf);
    return rc;
}

/* ---------------- 文件/挂载/进度工具 ---------------- */
static int mkdir_p(const char *path, mode_t mode)
{
    char tmp[PATH_MAX];
    size_t len;
    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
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

static int rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return (errno == ENOENT) ? 0 : -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char child[PATH_MAX];
                snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
                rm_rf(child);
            }
            closedir(d);
        }
        return rmdir(path);
    }
    return unlink(path);
}

static int copy_tree(const char *src, const char *dst)
{
    struct stat st;
    if (lstat(src, &st) < 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        if (mkdir_p(dst, st.st_mode & 07777) < 0) return -1;
        DIR *d = opendir(src);
        if (!d) return -1;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char s[PATH_MAX], t[PATH_MAX];
            snprintf(s, sizeof(s), "%s/%s", src, e->d_name);
            snprintf(t, sizeof(t), "%s/%s", dst, e->d_name);
            if (copy_tree(s, t) < 0) { closedir(d); return -1; }
        }
        closedir(d);
        return 0;
    }
    if (S_ISLNK(st.st_mode)) {
        char buf[PATH_MAX];
        ssize_t n = readlink(src, buf, sizeof(buf) - 1);
        if (n < 0) return -1;
        buf[n] = 0;
        unlink(dst);
        return symlink(buf, dst);
    }
    if (S_ISREG(st.st_mode)) {
        int in = open(src, O_RDONLY | O_CLOEXEC);
        if (in < 0) return -1;
        int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st.st_mode & 07777);
        if (out < 0) { close(in); return -1; }
        char buf[1 << 20];
        ssize_t n;
        int rc = 0;
        while ((n = read(in, buf, sizeof(buf))) > 0) {
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(out, buf + off, (size_t)(n - off));
                if (w <= 0) { rc = -1; break; }
                off += w;
            }
            if (rc) break;
        }
        if (n < 0) rc = -1;
        fsync(out);
        close(out); close(in);
        return rc;
    }
    return 0; /* 跳过 whiteout/设备等 / skip whiteouts/devices */
}

static int is_mounted(const char *mp)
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

static int path_is_under(const char *path, const char *root)
{
    size_t n = strlen(root);
    if (!strncmp(path, root, n) && (path[n] == '/' || path[n] == 0)) return 1;
    return 0;
}

static int resolve_label_dev(const char *label, char *out, size_t n)
{
    char p[PATH_MAX], rp[PATH_MAX];
    /* 用 realpath 解析 by-label/by-partlabel 的相对软链接（如 ../../mmcblk0p1）。 */
    /* Resolve relative symlinks (../../mmcblk0p1) correctly with realpath. */
    snprintf(p, sizeof(p), "/dev/disk/by-label/%s", label);
    if (realpath(p, rp)) { snprintf(out, n, "%s", rp); return 0; }
    snprintf(p, sizeof(p), "/dev/disk/by-partlabel/%s", label);
    if (realpath(p, rp)) { snprintf(out, n, "%s", rp); return 0; }
    return -1;
}

static int part_to_disk(const char *part, char *out, size_t n);
static int find_part_on_disk(const char *disk, const char *partname, char *out, size_t n);

/* 与 initramfs dev_class 一致的盘分类：type=SD/removable/usb -> SD，其余 INTERNAL。 */
/* Match initramfs dev_class: SD card/USB -> SD, everything else -> INTERNAL. */
static int disk_class_is(const char *disk, const char *want)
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
        if (r > 0) { buf[r] = 0; while (r > 0 && (buf[r-1]=='\n'||buf[r-1]=='\r'||buf[r-1]==' ')) buf[--r]=0; }
        if (!strcmp(buf, "SD")) is_sd = 1;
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
    const char *cls = is_sd ? "SD" : "INTERNAL";
    return strcmp(cls, want) == 0;
}

static int disk_has_armdeck_part(const char *disk)
{
    char tmp[PATH_MAX];
    return find_part_on_disk(disk, "ARMDECK", tmp, sizeof(tmp)) == 0 ||
           find_part_on_disk(disk, "ESP", tmp, sizeof(tmp)) == 0;
}

/* 读取 ESP cmdline 里的 armdeck.root=sd|internal 选择器。 */
/* Read armdeck.root=sd|internal selector from kernel cmdline. */
static void cmdline_root_want(char *out, size_t n)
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
    if (strstr(padded, " armdeck.root=internal "))
        snprintf(out, n, "INTERNAL");
    else if (strstr(padded, " armdeck.root=sd "))
        snprintf(out, n, "SD");
}

/* 动态推导当前启动磁盘：启动选择器 armdeck.root=sd|internal + GPT PARTNAME，
 * 不依赖写死盘符，也避免 SD 与内置存储同名分区串盘。
 * Detect boot disk from armdeck.root selector + GPT PARTNAME, never hardcoded. */
static int detect_boot_disk(const char *env_root, char *disk, size_t n)
{
    if (env_root && env_root[0] && part_to_disk(env_root, disk, n) == 0)
        return 0;
    const char *env = getenv("ARMDECK_ROOT_DEV");
    if (env && env[0] && part_to_disk(env, disk, n) == 0)
        return 0;
    char want[16];
    cmdline_root_want(want, sizeof(want));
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
            if (!disk_class_is(b, cls)) continue;
            char dev[PATH_MAX];
            snprintf(dev, sizeof(dev), "/dev/%.200s", b);
            if (!disk_has_armdeck_part(dev)) continue;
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
                if (part_to_disk(dev, disk, n) == 0) { fclose(f); return 0; }
            }
        }
        fclose(f);
    }
    return -1;
}

/* 在同一块启动磁盘上按 GPT PARTNAME 查找分区，避免 SD/内置同名分区串盘。
 * Find a partition by GPT PARTNAME on the same boot disk, avoiding SD/internal mixups. */
static int find_part_on_disk(const char *disk, const char *partname, char *out, size_t n)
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

static const char *g_progress_file = "/tmp/update-progress";
static const char *g_result_file = "/tmp/update-result";

static void init_progress_paths(void)
{
    const char *e = getenv("ARMDECK_PROGRESS_FILE");
    if (e && e[0]) g_progress_file = e;
    e = getenv("ARMDECK_RESULT_FILE");
    if (e && e[0]) g_result_file = e;
}

static void clean_field(char *s)
{
    for (; *s; s++) if (*s == '\n' || *s == '\r' || *s == '|') *s = ' ';
}

static int write_atomic_text(const char *path, const char *text)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    size_t off = 0;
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

static void progress_set(const char *state, const char *title, const char *phase,
                         int percent, const char *detail)
{
    char t[512], p[512], d[1024], buf[4096];
    snprintf(t, sizeof(t), "%s", title ? title : "正在更新");
    snprintf(p, sizeof(p), "%s", phase ? phase : "");
    snprintf(d, sizeof(d), "%s", detail ? detail : "");
    clean_field(t); clean_field(p); clean_field(d);
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    snprintf(buf, sizeof(buf),
             "TITLE|%s\nPHASE|%s\nPERCENT|%d\nDETAIL|%s\nSTATE|%s\nERROR|\n",
             t, p, percent, d, state ? state : "running");
    write_atomic_text(g_progress_file, buf);
}

static void result_set(const char *status, int reboot, const char *next_slot,
                       const char *message, const char *error)
{
    char msg[512], err[512], buf[2048];
    snprintf(msg, sizeof(msg), "%s", message ? message : "");
    snprintf(err, sizeof(err), "%s", error ? error : "");
    clean_field(msg); clean_field(err);
    snprintf(buf, sizeof(buf),
             "status=%s\nreboot=%d\nnext_slot=%s\nmessage=%s\nerror=%s\n",
             status, reboot ? 1 : 0, next_slot ? next_slot : "", msg, err);
    write_atomic_text(g_result_file, buf);
}

static int sync_file(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    fsync(fd);
    close(fd);
    return 0;
}

static long long fs_free_bytes(const char *path)
{
    struct statvfs vfs;
    if (statvfs(path, &vfs) < 0) return -1;
    return (long long)vfs.f_bavail * (long long)vfs.f_frsize;
}

static long long file_size_or_zero(const char *path)
{
    struct stat st;
    return (stat(path, &st) == 0) ? (long long)st.st_size : 0;
}

static void fmt_mb(char *out, size_t n, long long bytes)
{
    if (bytes < 0) snprintf(out, n, "?");
    else snprintf(out, n, "%.0f MB", (double)bytes / 1048576.0);
}

/* ---------------- 在线更新：状态 / 更新源 / 下载 ---------------- */
/* Online update: status JSON, feed parsing, download and verification. */
#define STATUS_JSON RUN_BASE "/status.json"
#define MAX_ONLINE_ASSETS 16
#define ONLINE_FEED_DEFAULT "https://github.com/linuxersx/armdeck/releases/latest/download/armdeck-update.json"

typedef struct {
    char state[32];
    char mode[32];
    char version[64];
    char message[256];
    char error[256];
    char source[PATH_MAX];
    int progress;
    int reboot_required;
    int requires_recovery;
    int active;
} UpdateStatus;

static UpdateStatus g_status;

static void json_esc_buf(const char *s, char *out, size_t n)
{
    size_t o = 0;
    if (!n) return;
    if (!s) s = "";
    for (; *s && o + 8 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (c == '\t') { out[o++] = '\\'; out[o++] = 't'; }
        else if (c < 0x20) { o += (size_t)snprintf(out + o, n - o, "\\u%04x", c); }
        else out[o++] = (char)c;
    }
    out[o] = 0;
}

static void status_write_file(void)
{
    char emode[128], ever[256], emsg[1024], eerr[1024], esrc[PATH_MAX * 2];
    json_esc_buf(g_status.mode, emode, sizeof(emode));
    json_esc_buf(g_status.version, ever, sizeof(ever));
    json_esc_buf(g_status.message, emsg, sizeof(emsg));
    json_esc_buf(g_status.error, eerr, sizeof(eerr));
    json_esc_buf(g_status.source, esrc, sizeof(esrc));
    char buf[PATH_MAX * 2 + 4096];
    snprintf(buf, sizeof(buf),
        "{\"schema\":1,\"state\":\"%s\",\"mode\":\"%s\",\"version\":\"%s\","
        "\"message\":\"%s\",\"error\":%s%s%s,\"source\":\"%s\",\"progress\":%d,"
        "\"reboot_required\":%s,\"requires_recovery\":%s}\n",
        g_status.state, emode, ever, emsg,
        g_status.error[0] ? "\"" : "", g_status.error[0] ? eerr : "null",
        g_status.error[0] ? "\"" : "", esrc, g_status.progress,
        g_status.reboot_required ? "true" : "false",
        g_status.requires_recovery ? "true" : "false");
    mkdir_p(RUN_BASE, 0755);
    write_atomic_text(STATUS_JSON, buf);
}

static void status_set(const char *state, const char *mode, const char *version,
                       int progress, const char *message, const char *error,
                       const char *source, int reboot_required, int requires_recovery)
{
    memset(&g_status, 0, sizeof(g_status));
    g_status.active = 1;
    snprintf(g_status.state, sizeof(g_status.state), "%s", state ? state : "idle");
    snprintf(g_status.mode, sizeof(g_status.mode), "%s", mode ? mode : "none");
    snprintf(g_status.version, sizeof(g_status.version), "%s", version ? version : "");
    snprintf(g_status.message, sizeof(g_status.message), "%s", message ? message : "");
    snprintf(g_status.error, sizeof(g_status.error), "%s", error ? error : "");
    snprintf(g_status.source, sizeof(g_status.source), "%s", source ? source : "");
    g_status.progress = progress < 0 ? 0 : (progress > 100 ? 100 : progress);
    g_status.reboot_required = reboot_required ? 1 : 0;
    g_status.requires_recovery = requires_recovery ? 1 : 0;
    status_write_file();
}

static void status_clear(void)
{
    memset(&g_status, 0, sizeof(g_status));
    unlink(STATUS_JSON);
}

typedef struct {
    char mode[32];
    char version[64];
    char min_version[64];
    char url[2048];
    char sha[65];
    long long size;
    long long layout;
    char notes[512];
} OnlineAsset;

typedef struct {
    char version[64];
    char min_version[64];
    char notes[512];
    OnlineAsset assets[MAX_ONLINE_ASSETS];
    int count;
} OnlineFeed;

static int online_valid_sha256(const char *s)
{
    if (!s || strlen(s) != 64) return 0;
    for (const char *p = s; *p; p++)
        if (!isxdigit((unsigned char)*p)) return 0;
    return 1;
}

static char *trim_in_place(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n'))
        s[--n] = 0;
    if (n >= 2 && ((s[0] == '"' && s[n-1] == '"') || (s[0] == '\'' && s[n-1] == '\''))) {
        s[n-1] = 0;
        s++;
    }
    return s;
}

static const char *online_feed_url(char *out, size_t n)
{
    const char *e = getenv("ARMDECK_UPDATE_URL");
    if (!e || !e[0]) e = getenv("ARMDECK_UPDATE_FEED");
    if (e && e[0]) { snprintf(out, n, "%s", e); return out; }
    const char *cfgs[] = { "/etc/armdeck/update.conf", "/etc/armdeck-update.conf", NULL };
    for (int i = 0; cfgs[i]; i++) {
        FILE *f = fopen(cfgs[i], "r");
        if (!f) continue;
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '#' || !*p || *p == '\n' || *p == '\r') continue;
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = 0;
            char *key = trim_in_place(p);
            char *val = trim_in_place(eq + 1);
            if (!strcmp(key, "URL") || !strcmp(key, "FEED")) {
                if (*val) { snprintf(out, n, "%s", val); fclose(f); return out; }
            }
        }
        fclose(f);
    }
    snprintf(out, n, "%s", ONLINE_FEED_DEFAULT);
    return out;
}

static int online_asset_parse(const char *js, jtok *tok, int nt, int obj,
                              OnlineFeed *f, OnlineAsset *a)
{
    memset(a, 0, sizeof(*a));
    jget_str(js, tok, nt, obj, "mode", a->mode, sizeof(a->mode));
    jget_str(js, tok, nt, obj, "version", a->version, sizeof(a->version));
    jget_str(js, tok, nt, obj, "url", a->url, sizeof(a->url));
    jget_str(js, tok, nt, obj, "sha256", a->sha, sizeof(a->sha));
    jget_int(js, tok, nt, obj, "size", &a->size);
    jget_int(js, tok, nt, obj, "layout", &a->layout);
    jget_str(js, tok, nt, obj, "notes", a->notes, sizeof(a->notes));
    if (!a->version[0]) snprintf(a->version, sizeof(a->version), "%s", f->version);
    if (!a->notes[0]) snprintf(a->notes, sizeof(a->notes), "%s", f->notes);
    if (!a->mode[0] || !a->version[0] || !a->url[0] || !a->sha[0]) return -1;
    if (strcmp(a->mode, "esp") && strcmp(a->mode, "armdecksys") && strcmp(a->mode, "image"))
        return -1;
    if (!online_valid_sha256(a->sha)) return -1;
    for (char *p = a->sha; *p; p++) *p = (char)tolower((unsigned char)*p);
    if (a->layout <= 0) a->layout = 2;
    if (a->size < 0) a->size = 0;
    return 0;
}

static int online_feed_parse(const char *js, size_t len, OnlineFeed *f)
{
    jtok tok[4096];
    memset(f, 0, sizeof(*f));
    int nt = jparse(js, (int)len, tok, (int)(sizeof(tok) / sizeof(tok[0])));
    if (nt <= 0 || tok[0].type != JT_OBJECT) return -1;
    jget_str(js, tok, nt, 0, "version", f->version, sizeof(f->version));
    jget_str(js, tok, nt, 0, "min_version", f->min_version, sizeof(f->min_version));
    jget_str(js, tok, nt, 0, "notes", f->notes, sizeof(f->notes));
    int arr = jfind(js, tok, nt, 0, "assets");
    if (arr >= 0 && tok[arr].type == JT_ARRAY) {
        for (int i = 0; i < nt && f->count < MAX_ONLINE_ASSETS; i++) {
            if (tok[i].parent != arr || tok[i].type != JT_OBJECT) continue;
            OnlineAsset a;
            if (online_asset_parse(js, tok, nt, i, f, &a) == 0)
                f->assets[f->count++] = a;
        }
    } else {
        OnlineAsset a;
        if (online_asset_parse(js, tok, nt, 0, f, &a) == 0)
            f->assets[f->count++] = a;
    }
    return f->count > 0 ? 0 : -1;
}

/* GitHub Release 下载会跳转到 release-assets.githubusercontent.com，
 * 该域名在部分网络不可达。对 github.com URL 内置几个加速前缀，超时后按顺序回退；
 * 所有源都失败后才报告超时/失败。 */
static const char *const github_mirrors[] = {
    "https://ghproxy.net/",
    "https://gh-proxy.com/",
    "https://ghfast.top/",
    NULL
};
#define GITHUB_MIRROR_COUNT ((int)(sizeof(github_mirrors) / sizeof(github_mirrors[0]) - 1))
/* 0 = 直连；1..GITHUB_MIRROR_COUNT 对应 github_mirrors[i-1]。
 * 若 feed 是通过某个加速源取到的，资产下载优先复用同一加速源。 */
static int g_mirror_pref = 0;

static int is_github_url(const char *url)
{
    return url && !strncmp(url, "https://github.com/", 19);
}

static int url_candidate_count(const char *url)
{
    return is_github_url(url) ? 1 + GITHUB_MIRROR_COUNT : 1;
}

static int build_url_candidate(const char *url, int idx, char *out, size_t outn)
{
    if (idx == 0) {
        int n = snprintf(out, outn, "%s", url);
        return n > 0 && (size_t)n < outn ? 0 : -1;
    }
    if (!is_github_url(url) || idx < 0 || idx > GITHUB_MIRROR_COUNT) return -1;
    int n = snprintf(out, outn, "%s%s", github_mirrors[idx - 1], url);
    return n > 0 && (size_t)n < outn ? 0 : -1;
}

static int build_url_order(const char *url, int *order, int max_order)
{
    int total = url_candidate_count(url);
    int k = 0;
    if (total > max_order) total = max_order;
    if (!is_github_url(url)) {
        if (max_order > 0) order[0] = 0;
        return 1;
    }
    if (g_mirror_pref > 0 && g_mirror_pref <= GITHUB_MIRROR_COUNT)
        order[k++] = g_mirror_pref;
    else
        order[k++] = 0;
    for (int i = 1; i <= GITHUB_MIRROR_COUNT && k < max_order; i++) {
        if (i == g_mirror_pref) continue;
        order[k++] = i;
    }
    if (g_mirror_pref > 0 && k < max_order) order[k++] = 0;
    return k;
}

static pid_t spawn_curl_feed(const char *url, const char *out,
                             int connect_timeout, int max_time)
{
    pid_t pid = fork();
    if (pid != 0) return pid;
    const char *allow = getenv("ARMDECK_UPDATE_ALLOW_HTTP");
    int insecure = allow && allow[0] && strcmp(allow, "0");
    const char *argv[40];
    int k = 0;
    char ct[16], mt[16];
    snprintf(ct, sizeof(ct), "%d", connect_timeout);
    snprintf(mt, sizeof(mt), "%d", max_time);
    argv[k++] = "curl";
    argv[k++] = "-q";
    argv[k++] = "-fsL";
    argv[k++] = "--connect-timeout";
    argv[k++] = ct;
    argv[k++] = "--max-time";
    argv[k++] = mt;
    if (!insecure) {
        argv[k++] = "--proto";
        argv[k++] = "=https";
        argv[k++] = "--proto-redir";
        argv[k++] = "=https";
    }
    argv[k++] = "-H";
    argv[k++] = "Accept: application/json";
    argv[k++] = "-o";
    argv[k++] = out;
    argv[k++] = url;
    argv[k] = NULL;
    execvp("curl", (char *const *)argv);
    _exit(127);
}

static int curl_fetch_feed(const char *url, const char *out, char *err, size_t errsz)
{
    /* 并行尝试所有源，谁先成功用谁：国内镜像通常 <1s 返回，直接源超时也不会拖慢检查。 */
    char cands[8][2048];
    char tmps[8][PATH_MAX];
    pid_t pids[8];
    int n = 0;
    int total = url_candidate_count(url);
    if (total > 8) total = 8;
    for (int idx = 0; idx < total; idx++) {
        if (build_url_candidate(url, idx, cands[n], sizeof(cands[n])) != 0) continue;
        snprintf(tmps[n], sizeof(tmps[n]), "%s.%d", out, n);
        unlink(tmps[n]);
        pid_t p = spawn_curl_feed(cands[n], tmps[n], 2, 4);
        if (p <= 0) continue;
        pids[n] = p;
        n++;
    }
    if (n == 0) {
        snprintf(err, errsz, "获取更新源失败");
        return -1;
    }

    int done[8] = {0};
    int remaining = n;
    int winner = -1;
    int last_code = 0;
    int all_timeout = 1;
    int tried = 0;
    while (remaining > 0) {
        int st = 0;
        pid_t w = waitpid(-1, &st, WNOHANG);
        if (w > 0) {
            int idx = -1;
            for (int i = 0; i < n; i++) if (!done[i] && pids[i] == w) { idx = i; break; }
            if (idx >= 0) {
                done[idx] = 1;
                remaining--;
                tried++;
                if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
                    if (winner < 0) winner = idx;
                } else {
                    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                    last_code = code;
                    if (code != 28) all_timeout = 0;
                }
            }
            if (winner >= 0) {
                /* 拿到结果后结束其余请求，避免一直等到超时 */
                for (int i = 0; i < n; i++) {
                    if (!done[i]) { kill(pids[i], SIGTERM); done[i] = 1; }
                }
                break;
            }
        } else if (w < 0 && errno != EINTR) {
            break;
        } else {
            struct timespec ts = { 0, 50 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }

    if (winner >= 0) {
        /* 清理未完成/失败的临时文件 */
        for (int i = 0; i < n; i++) {
            if (i != winner) unlink(tmps[i]);
        }
        g_mirror_pref = winner;
        if (rename(tmps[winner], out) != 0) {
            unlink(tmps[winner]);
            snprintf(err, errsz, "读取更新源失败");
            return -1;
        }
        return 0;
    }
    for (int i = 0; i < n; i++) unlink(tmps[i]);
    if (tried == 0) {
        snprintf(err, errsz, "获取更新源失败");
    } else if (all_timeout && last_code == 28) {
        snprintf(err, errsz, "获取更新源失败（所有源连接超时，curl 退出码 %d）", last_code);
    } else {
        snprintf(err, errsz, "获取更新源失败（所有源均失败，最后 curl 退出码 %d）", last_code);
    }
    return -1;
}

static int online_feed_load(OnlineFeed *f, char *feed_url, size_t feed_url_sz,
                            char *err, size_t errsz)
{
    memset(f, 0, sizeof(*f));
    g_mirror_pref = 0;
    online_feed_url(feed_url, feed_url_sz);
    char *buf = NULL;
    size_t len = 0;
    if (!strncmp(feed_url, "file://", 7)) {
        if (read_file_alloc(feed_url + 7, &buf, &len, 2 * 1024 * 1024) != 0) {
            snprintf(err, errsz, "读取更新源失败: %s", feed_url);
            return -1;
        }
    } else if (!strncmp(feed_url, "https://", 8) || !strncmp(feed_url, "http://", 7)) {
        mkdir_p(RUN_BASE, 0755);
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s/feed-%ld.tmp", RUN_BASE, (long)getpid());
        unlink(tmp);
        if (curl_fetch_feed(feed_url, tmp, err, errsz) != 0) {
            unlink(tmp);
            return -1;
        }
        if (read_file_alloc(tmp, &buf, &len, 2 * 1024 * 1024) != 0) {
            unlink(tmp);
            snprintf(err, errsz, "读取更新源失败");
            return -1;
        }
        unlink(tmp);
    } else {
        snprintf(err, errsz, "不支持的更新源地址");
        return -1;
    }
    int rc = online_feed_parse(buf, len, f);
    free(buf);
    if (rc != 0) {
        snprintf(err, errsz, "更新源 JSON 格式错误或没有有效条目");
        return -1;
    }
    return 0;
}

static void system_current_version(char *out, size_t cap);

/* Compare dotted/natural version strings: 1.0.10 > 1.0.2, 1.0.1 > 1.0,
 * ignores a leading v/V and separators. */
static int version_cmp(const char *a, const char *b)
{
    if (!a) a = "";
    if (!b) b = "";
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    while (*a || *b) {
        while (*a && !isalnum((unsigned char)*a)) a++;
        while (*b && !isalnum((unsigned char)*b)) b++;
        if (!*a || !*b) {
            if (!*a && !*b) return 0;
            return !*a ? -1 : 1;
        }
        int da = isdigit((unsigned char)*a);
        int db = isdigit((unsigned char)*b);
        if (da && db) {
            while (*a == '0') a++;
            while (*b == '0') b++;
            const char *sa = a, *sb = b;
            while (isdigit((unsigned char)*a)) a++;
            while (isdigit((unsigned char)*b)) b++;
            size_t la = (size_t)(a - sa), lb = (size_t)(b - sb);
            if (la != lb) return la < lb ? -1 : 1;
            int c = memcmp(sa, sb, la);
            if (c) return c < 0 ? -1 : 1;
            continue;
        }
        if (da != db) return da ? 1 : -1;
        while (*a && isalpha((unsigned char)*a) &&
               *b && isalpha((unsigned char)*b)) {
            int ca = tolower((unsigned char)*a);
            int cb = tolower((unsigned char)*b);
            if (ca != cb) return ca < cb ? -1 : 1;
            a++; b++;
        }
        if (isalpha((unsigned char)*a)) return 1;
        if (isalpha((unsigned char)*b)) return -1;
    }
    return 0;
}

static int version_is_newer_than_current(const char *version)
{
    char current[64];
    system_current_version(current, sizeof(current));
    if (!current[0]) return 1;
    return version_cmp(version, current) > 0;
}

static int online_select_asset(const OnlineFeed *f, const char *want_url,
                               const char *want_mode, const char *want_version,
                               OnlineAsset *out)
{
    const OnlineAsset *best = NULL;
    int explicit_target = (want_url && *want_url) ||
                          (want_version && *want_version);
    if (want_url || want_mode || want_version) {
        for (int i = 0; i < f->count; i++) {
            const OnlineAsset *a = &f->assets[i];
            if (want_url && strcmp(a->url, want_url) != 0) continue;
            if (want_mode && *want_mode && strcmp(a->mode, want_mode) != 0) continue;
            if (want_version && *want_version && strcmp(a->version, want_version) != 0) continue;
            if (!explicit_target && !version_is_newer_than_current(a->version)) continue;
            best = a;
            break;
        }
    } else {
        const char *prio[] = { "armdecksys", "esp", "image", NULL };
        for (int p = 0; prio[p] && !best; p++) {
            for (int i = 0; i < f->count; i++) {
                const OnlineAsset *a = &f->assets[i];
                if (strcmp(a->mode, prio[p]) != 0) continue;
                if (!strcmp(a->mode, "image") && !image_update_enabled()) continue;
                if (!version_is_newer_than_current(a->version)) continue;
                if (!best || version_cmp(a->version, best->version) > 0) best = a;
            }
        }
        if (!best) {
            for (int i = 0; i < f->count; i++) {
                const OnlineAsset *a = &f->assets[i];
                if (strcmp(a->mode, "image") != 0) continue;
                /* Keep returning the explicit "image disabled" error for a
                 * disabled image feed; when enabled, same/older versions are
                 * not an update. */
                if (image_update_enabled() &&
                    !version_is_newer_than_current(a->version)) continue;
                best = a;
                break;
            }
        }
    }
    if (!best) return -1;
    *out = *best;
    return 0;
}

static int copy_file_with_progress(const char *src, const char *dst,
                                   const OnlineAsset *a, char *err, size_t errsz)
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) { snprintf(err, errsz, "打开更新包失败: %s", src); return -1; }
    struct stat st;
    long long total = (fstat(in, &st) == 0) ? (long long)st.st_size : a->size;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { close(in); snprintf(err, errsz, "创建下载文件失败"); return -1; }
    char buf[1 << 20];
    long long done = 0;
    int lastpct = -1;
    ssize_t n;
    int rc = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) { rc = -1; break; }
            off += w;
        }
        if (rc) break;
        done += n;
        int pct = total > 0 ? 2 + (int)(58.0 * (double)done / (double)total) : 30;
        if (pct != lastpct) {
            char d[128];
            snprintf(d, sizeof(d), "%.1f / %.1f MB", (double)done / 1048576.0,
                     (double)total / 1048576.0);
            status_set("downloading", a->mode, a->version, pct, "正在下载更新包",
                       NULL, a->url, 0, !strcmp(a->mode, "armdecksys"));
            lastpct = pct;
        }
    }
    if (n < 0) rc = -1;
    fsync(out);
    close(out);
    close(in);
    if (rc != 0) { snprintf(err, errsz, "复制更新包失败"); return -1; }
    return 0;
}

static int curl_download_candidate(const char *url, const char *tmp,
                                   const OnlineAsset *a, char *err, size_t errsz,
                                   int *exit_code)
{
    const char *allow = getenv("ARMDECK_UPDATE_ALLOW_HTTP");
    int insecure = allow && allow[0] && strcmp(allow, "0");
    if (exit_code) *exit_code = 0;
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(err, errsz, "fork failed");
        return -1;
    }
    if (pid == 0) {
        const char *argv[40];
        int k = 0;
        argv[k++] = "curl";
        argv[k++] = "-q";
        argv[k++] = "-fsL";
        argv[k++] = "--connect-timeout";
        argv[k++] = "4";
        argv[k++] = "--speed-time";
        argv[k++] = "15";
        argv[k++] = "--speed-limit";
        argv[k++] = "512";
        argv[k++] = "--max-time";
        argv[k++] = "7200";
        if (!insecure) {
            argv[k++] = "--proto";
            argv[k++] = "=https";
            argv[k++] = "--proto-redir";
            argv[k++] = "=https";
        }
        argv[k++] = "-o";
        argv[k++] = tmp;
        argv[k++] = url;
        argv[k] = NULL;
        execvp("curl", (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    int lastpct = -1;
    for (;;) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) {
            snprintf(err, errsz, "下载更新包失败");
            return -1;
        }
        struct stat pst;
        long long cur = (stat(tmp, &pst) == 0) ? (long long)pst.st_size : 0;
        int pct = (a->size > 0)
            ? 2 + (int)(58.0 * (double)cur / (double)a->size)
            : 30;
        if (pct > 60) pct = 60;
        if (pct != lastpct) {
            char d[128];
            if (a->size > 0)
                snprintf(d, sizeof(d), "%.1f / %.1f MB",
                         (double)cur / 1048576.0, (double)a->size / 1048576.0);
            else
                snprintf(d, sizeof(d), "%.1f MB", (double)cur / 1048576.0);
            status_set("downloading", a->mode, a->version, pct, "正在下载更新包",
                       NULL, url, 0, !strcmp(a->mode, "armdecksys"));
            lastpct = pct;
        }
        struct timespec ts = { 0, 200 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (exit_code) *exit_code = code;
        if (WIFEXITED(st))
            snprintf(err, errsz, "下载更新包失败（curl 退出码 %d）", code);
        else
            snprintf(err, errsz, "下载更新包失败");
        return -1;
    }
    return 0;
}

static int online_download_asset(const OnlineAsset *a, char *out_path, size_t outn,
                                 char *err, size_t errsz)
{
    char cache[PATH_MAX];
    const char *e = getenv("ARMDECK_UPDATE_CACHE");
    if (e && e[0]) snprintf(cache, sizeof(cache), "%s", e);
    else snprintf(cache, sizeof(cache), "/var/cache/armdeck-update");
    if (mkdir_p(cache, 0755) != 0) {
        snprintf(cache, sizeof(cache), "/tmp/armdeck-update-cache");
        if (mkdir_p(cache, 0755) != 0) {
            snprintf(err, errsz, "无法创建更新缓存目录");
            return -1;
        }
    }
    char fname[512];
    const char *base = strrchr(a->url, '/');
    base = base ? base + 1 : a->url;
    size_t fn = 0;
    for (; *base && fn + 1 < sizeof(fname); base++) {
        unsigned char c = (unsigned char)*base;
        if (c == '?' || c == '#') break;
        if (isalnum(c) || c == '.' || c == '_' || c == '-') fname[fn++] = (char)c;
    }
    fname[fn] = 0;
    if (!fname[0] || !strcmp(fname, ".") || !strcmp(fname, "..") || strstr(fname, "..")) {
        snprintf(fname, sizeof(fname), "armdeck-offline-%s.tar", a->version);
    }
    char dest[PATH_MAX];
    snprintf(dest, sizeof(dest), "%s/%s", cache, fname);

    if (access(dest, R_OK) == 0) {
        char got[65] = "";
        struct stat st;
        if ((a->size <= 0 || (stat(dest, &st) == 0 && (long long)st.st_size == a->size)) &&
            sha256_file(dest, got) == 0 && !strcasecmp(got, a->sha)) {
            snprintf(out_path, outn, "%s", dest);
            return 0;
        }
        unlink(dest);
    }

    if (a->size > 0) {
        long long avail = fs_free_bytes(cache);
        if (avail >= 0 && avail < a->size + 64LL * 1024 * 1024) {
            char nb[64], ab[64];
            fmt_mb(nb, sizeof(nb), a->size);
            fmt_mb(ab, sizeof(ab), avail);
            snprintf(err, errsz, "缓存目录空间不足（需要 %s，可用 %s）", nb, ab);
            return -2;
        }
    }

    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.part", dest);
    unlink(tmp);
    status_set("downloading", a->mode, a->version, 2, "正在下载更新包", NULL,
               a->url, 0, !strcmp(a->mode, "armdecksys"));

    int rc = 0;
    if (!strncmp(a->url, "file://", 7)) {
        rc = copy_file_with_progress(a->url + 7, tmp, a, err, errsz);
    } else {
        int order[8];
        char cand[2048];
        int n = build_url_order(a->url, order, 8);
        int last_code = 0;
        int all_timeout = 1;
        int tried = 0;
        rc = -1;
        for (int i = 0; i < n; i++) {
            if (build_url_candidate(a->url, order[i], cand, sizeof(cand)) != 0) continue;
            tried++;
            unlink(tmp);
            int code = 0;
            if (curl_download_candidate(cand, tmp, a, err, errsz, &code) == 0) {
                rc = 0;
                break;
            }
            last_code = code;
            if (code != 28) all_timeout = 0;
        }
        if (rc != 0) {
            if (tried == 0)
                snprintf(err, errsz, "下载更新包失败");
            else if (all_timeout && last_code == 28)
                snprintf(err, errsz, "下载更新包失败（所有源连接超时，curl 退出码 %d）", last_code);
            else
                snprintf(err, errsz, "下载更新包失败（所有源均失败，最后 curl 退出码 %d）", last_code);
        }
    }
    if (rc != 0) { unlink(tmp); return -1; }
    if (rename(tmp, dest) < 0) {
        unlink(tmp);
        snprintf(err, errsz, "保存下载文件失败");
        return -1;
    }
    if (a->size > 0) {
        struct stat st;
        if (stat(dest, &st) != 0 || (long long)st.st_size != a->size) {
            unlink(dest);
            snprintf(err, errsz, "更新包大小校验失败");
            return -1;
        }
    }
    status_set("verifying", a->mode, a->version, 62, "正在校验更新包", NULL,
               a->url, 0, !strcmp(a->mode, "armdecksys"));
    char got[65] = "";
    if (sha256_file(dest, got) < 0 || strcasecmp(got, a->sha) != 0) {
        unlink(dest);
        snprintf(err, errsz, "更新包 SHA256 校验失败");
        return -1;
    }
    snprintf(out_path, outn, "%s", dest);
    return 0;
}


/* ---------------- tar 读取 ---------------- */
typedef struct {
    char name[256];
    char type;
    unsigned long long size;
    off_t data_off;
    off_t next_off;
} tar_ent;

static unsigned long long parse_octal(const unsigned char *p, int n)
{
    unsigned long long v = 0;
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++)
        v = (v << 3) | (unsigned long long)(p[i] - '0');
    return v;
}

static int read_full_at(int fd, off_t off, void *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, (char *)buf + got, len - got, off + (off_t)got);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int tar_next(int fd, off_t *pos, tar_ent *e, char *longname, size_t longsz)
{
    unsigned char hdr[512];
    for (;;) {
        if (read_full_at(fd, *pos, hdr, 512) < 0) return -1;
        int allzero = 1;
        for (int i = 0; i < 512; i++) if (hdr[i]) { allzero = 0; break; }
        if (allzero) return 0;
        unsigned long long size = parse_octal(hdr + 124, 12);
        char type = (char)hdr[156];
        off_t data = *pos + 512;
        off_t next = data + (off_t)((size + 511) & ~511ULL);
        if (type == 'L') {
            size_t take = (size < longsz - 1) ? (size_t)size : longsz - 1;
            if (take) read_full_at(fd, data, longname, take);
            longname[take] = 0;
            *pos = next;
            continue;
        }
        if (type == 'x' || type == 'g') {
            *pos = next;
            continue;
        }
        char name[256];
        snprintf(name, sizeof(name), "%.100s", hdr);
        if (hdr[345]) {
            char prefix[156];
            snprintf(prefix, sizeof(prefix), "%.155s", hdr + 345);
            char full[256];
            snprintf(full, sizeof(full), "%s/%s", prefix, name);
            snprintf(name, sizeof(name), "%s", full);
        }
        if (longname[0]) {
            snprintf(name, sizeof(name), "%s", longname);
            longname[0] = 0;
        }
        if (e) {
            snprintf(e->name, sizeof(e->name), "%s", name);
            e->type = type;
            e->size = size;
            e->data_off = data;
            e->next_off = next;
        }
        *pos = next;
        return 1;
    }
}

static int tar_find_member(int fd, const char *name, off_t *data_off,
                           unsigned long long *size)
{
    off_t pos = 0;
    char longname[256] = "";
    tar_ent e;
    int r;
    /* 同时尝试带和不带 armdeck-update/ 前缀 / try with and without prefix */
    char alt[512];
    snprintf(alt, sizeof(alt), "armdeck-update/%s", name);
    while ((r = tar_next(fd, &pos, &e, longname, sizeof(longname))) > 0) {
        if (!strcmp(e.name, name) ||
            !strcmp(e.name, alt) ||
            (e.name[0] == '.' && e.name[1] == '/' && !strcmp(e.name + 2, name)) ||
            (e.name[0] == '.' && e.name[1] == '/' && !strcmp(e.name + 2, alt))) {
            if (data_off) *data_off = e.data_off;
            if (size) *size = e.size;
            return 1;
        }
    }
    return r;
}

static int tar_extract_member_to_fd(int fd, off_t data_off, unsigned long long size,
                                    int out, const char *title, const char *phase,
                                    int pstart, int pend, unsigned long long total_for_progress)
{
    unsigned char buf[1 << 20];
    unsigned long long done = 0;
    int lastpct = -1;
    while (done < size) {
        size_t want = sizeof(buf);
        if ((unsigned long long)want > size - done) want = (size_t)(size - done);
        if (read_full_at(fd, data_off + (off_t)done, buf, want) < 0) return -1;
        size_t off = 0;
        while (off < want) {
            ssize_t w = write(out, buf + off, want - off);
            if (w <= 0) return -1;
            off += (size_t)w;
        }
        done += want;
        if (total_for_progress > 0) {
            int pct = pstart + (int)((pend - pstart) * (long double)done / (long double)total_for_progress);
            if (pct != lastpct) {
                char d[128];
                snprintf(d, sizeof(d), "%.1f / %.1f MB",
                         (double)done / 1048576.0,
                         (double)total_for_progress / 1048576.0);
                progress_set("running", title, phase, pct, d);
                lastpct = pct;
            }
        }
    }
    fsync(out);
    return 0;
}

static int tar_read_member_buf(int fd, const char *name, char **buf, size_t *len)
{
    off_t off; unsigned long long size;
    if (tar_find_member(fd, name, &off, &size) <= 0) return -1;
    if (size > 4 * 1024 * 1024) return -1;
    char *p = malloc((size_t)size + 1);
    if (!p) return -1;
    if (read_full_at(fd, off, p, (size_t)size) < 0) { free(p); return -1; }
    p[size] = 0;
    *buf = p; *len = (size_t)size;
    return 0;
}

static int tar_extract_all(int fd, const char *dest, const char *title, int pstart, int pend)
{
    off_t pos = 0;
    char longname[256] = "";
    tar_ent e;
    struct stat st;
    unsigned long long total = 0;
    if (fstat(fd, &st) == 0) total = (unsigned long long)st.st_size;
    mkdir_p(dest, 0755);
    while (tar_next(fd, &pos, &e, longname, sizeof(longname)) > 0) {
        char rel[512];
        snprintf(rel, sizeof(rel), "%s", e.name);
        while (!strncmp(rel, "./", 2)) memmove(rel, rel + 2, strlen(rel + 2) + 1);
        if (rel[0] == '/' || strstr(rel, "..")) continue;
        char out[PATH_MAX];
        snprintf(out, sizeof(out), "%s/%s", dest, rel);
        if (e.type == '5') {
            mkdir_p(out, 0755);
        } else if (e.type == '0' || e.type == 0) {
            char *slash = strrchr(out, '/');
            if (slash) { *slash = 0; mkdir_p(out, 0755); *slash = '/'; }
            int ofd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (ofd < 0) return -1;
            if (tar_extract_member_to_fd(fd, e.data_off, e.size, ofd, title, "解包更新包",
                                         pstart, pend, total) < 0) {
                close(ofd); return -1;
            }
            close(ofd);
        }
        if (total > 0) {
            int pct = pstart + (int)((pend - pstart) * (long double)pos / (long double)total);
            char d[128];
            snprintf(d, sizeof(d), "%.1f / %.1f MB",
                     (double)pos / 1048576.0, (double)total / 1048576.0);
            progress_set("running", title, "解包更新包", pct, d);
        }
    }
    return 0;
}

static int tar_extract_selected(int fd, const char *dest)
{
    off_t pos = 0;
    char longname[256] = "";
    tar_ent e;
    mkdir_p(dest, 0755);
    while (tar_next(fd, &pos, &e, longname, sizeof(longname)) > 0) {
        char rel[512];
        snprintf(rel, sizeof(rel), "%s", e.name);
        while (!strncmp(rel, "./", 2)) memmove(rel, rel + 2, strlen(rel + 2) + 1);
        const char *p = rel;
        if (!strncmp(p, "armdeck-update/", 15)) p += 15;
        if (strcmp(p, "manifest.json") && strcmp(p, "manifest.json.sig") &&
            strcmp(p, "update.sh") && strncmp(p, "lib/", 4))
            continue;
        if (strstr(rel, "..") || rel[0] == '/') continue;
        char out[PATH_MAX];
        snprintf(out, sizeof(out), "%s/%s", dest, p);
        if (e.type == '5') {
            mkdir_p(out, 0755);
        } else if (e.type == '0' || e.type == 0) {
            char *slash = strrchr(out, '/');
            if (slash) { *slash = 0; mkdir_p(out, 0755); *slash = '/'; }
            int ofd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
            if (ofd < 0) return -1;
            if (tar_extract_member_to_fd(fd, e.data_off, e.size, ofd, "", "", 0, 0, 0) < 0) {
                close(ofd); return -1;
            }
            close(ofd);
        }
    }
    return 0;
}

/* ---------------- bundle / ctx ---------------- */
typedef struct {
    char update_dir[PATH_MAX];
    char tar_path[PATH_MAX];
    char manifest[PATH_MAX];
    char esp_mnt[PATH_MAX];
    char data_top[PATH_MAX];
    char usb_mnt[PATH_MAX];
    char state_dir[PATH_MAX];
    char target_disk[PATH_MAX];
    char root_dev[PATH_MAX];
    char data_dev[PATH_MAX];
    char slot[8];
    char target_slot[8];
    char prev_slot[8];
    char stage[32];
    int esp_mounted_by_us;
    int data_mounted_by_us;
} Ctx;

static void ctx_init(Ctx *c)
{
    memset(c, 0, sizeof(*c));
    const char *e;
    if ((e = getenv("ARMDECK_UPDATE_DIR")) && e[0]) snprintf(c->update_dir, sizeof(c->update_dir), "%s", e);
    if ((e = getenv("ARMDECK_UPDATE_TAR")) && e[0]) snprintf(c->tar_path, sizeof(c->tar_path), "%s", e);
    if ((e = getenv("ARMDECK_UPDATE_MANIFEST")) && e[0]) snprintf(c->manifest, sizeof(c->manifest), "%s", e);
    if ((e = getenv("ARMDECK_ESP_MNT")) && e[0]) snprintf(c->esp_mnt, sizeof(c->esp_mnt), "%s", e);
    if ((e = getenv("ARMDECK_DATA_TOP")) && e[0]) snprintf(c->data_top, sizeof(c->data_top), "%s", e);
    if ((e = getenv("ARMDECK_USB_MNT")) && e[0]) snprintf(c->usb_mnt, sizeof(c->usb_mnt), "%s", e);
    if ((e = getenv("ARMDECK_STATE_DIR")) && e[0]) snprintf(c->state_dir, sizeof(c->state_dir), "%s", e);
    if ((e = getenv("ARMDECK_TARGET_DISK")) && e[0]) snprintf(c->target_disk, sizeof(c->target_disk), "%s", e);
    if ((e = getenv("ARMDECK_ROOT_DEV")) && e[0]) snprintf(c->root_dev, sizeof(c->root_dev), "%s", e);
    if ((e = getenv("ARMDECK_DATA_DEV")) && e[0]) snprintf(c->data_dev, sizeof(c->data_dev), "%s", e);
    if ((e = getenv("ARMDECK_SLOT")) && e[0]) snprintf(c->slot, sizeof(c->slot), "%s", e);
    if ((e = getenv("ARMDECK_TARGET_SLOT")) && e[0]) snprintf(c->target_slot, sizeof(c->target_slot), "%s", e);
    if ((e = getenv("ARMDECK_PREV_SLOT")) && e[0]) snprintf(c->prev_slot, sizeof(c->prev_slot), "%s", e);
    if ((e = getenv("ARMDECK_UPDATE_STAGE")) && e[0]) snprintf(c->stage, sizeof(c->stage), "%s", e);
    /* 目标磁盘不写死：必须由启动分区/恢复环境提供，缺失时拒绝整卡写入。
     * Target disk is never hardcoded: must come from boot partition / recovery env. */
    if (!c->stage[0]) snprintf(c->stage, sizeof(c->stage), "online");
    if (!c->esp_mnt[0] || !is_mounted(c->esp_mnt)) {
        /* 只在未提供已挂载 ESP 时尝试挂载 / try mounting label if not provided */
    }
}

static int ensure_esp(Ctx *c, int rw)
{
    /* 已通过环境提供且可访问（Recovery 或本地测试）/ provided via env and accessible */
    if (c->esp_mnt[0] && access(c->esp_mnt, F_OK) == 0 &&
        (access(c->esp_mnt, rw ? W_OK : R_OK) == 0)) {
        if (!c->state_dir[0]) snprintf(c->state_dir, sizeof(c->state_dir), "%s/armdeck-state", c->esp_mnt);
        return 0;
    }
    if (c->esp_mnt[0] && is_mounted(c->esp_mnt)) {
        if (access(c->esp_mnt, F_OK) == 0) {
            if (!c->state_dir[0]) snprintf(c->state_dir, sizeof(c->state_dir), "%s/armdeck-state", c->esp_mnt);
            return 0;
        }
    }
    const char *env = getenv("ARMDECK_ESP_MNT");
    char mp[PATH_MAX];
    if (env && env[0]) snprintf(mp, sizeof(mp), "%s", env);
    else snprintf(mp, sizeof(mp), "%s/esp", RUN_BASE);
    mkdir_p(RUN_BASE, 0755);
    mkdir_p(mp, 0755);
    if (!is_mounted(mp)) {
        char dev[PATH_MAX], disk[PATH_MAX];
        /* 优先在启动磁盘上按 GPT PARTNAME 找 ESP，兼容 SD 与内置存储。 */
        /* Prefer GPT PARTNAME on boot disk; supports both SD and internal. */
        if (detect_boot_disk(c->root_dev, disk, sizeof(disk)) == 0 &&
            find_part_on_disk(disk, "ESP", dev, sizeof(dev)) == 0) {
            /* found */
        } else if (resolve_label_dev("ARMDECK_ESP", dev, sizeof(dev)) < 0 &&
                   resolve_label_dev("ESP", dev, sizeof(dev)) < 0) {
            /* 不猜盘符：找不到启动 ESP 就失败，避免误操作其它磁盘。
             * Never guess a disk node: fail if ESP is missing. */
            fprintf(stderr, "ESP partition not found\n");
            return -1;
        }
        unsigned long flags = rw ? 0 : MS_RDONLY;
        if (mount(dev, mp, "vfat", flags, rw ? "rw" : "ro") < 0) {
            fprintf(stderr, "mount ESP %s -> %s failed: %s\n", dev, mp, strerror(errno));
            return -1;
        }
        if (!env) c->esp_mounted_by_us = 1;
    }
    snprintf(c->esp_mnt, sizeof(c->esp_mnt), "%s", mp);
    if (!c->state_dir[0]) snprintf(c->state_dir, sizeof(c->state_dir), "%s/armdeck-state", mp);
    return 0;
}

static void release_esp(Ctx *c)
{
    if (c->esp_mounted_by_us && c->esp_mnt[0]) {
        umount(c->esp_mnt);
        c->esp_mounted_by_us = 0;
    }
}

static int ensure_data_top(Ctx *c, int rw)
{
    if (c->data_top[0] && access(c->data_top, F_OK) == 0 &&
        access(c->data_top, rw ? W_OK : R_OK) == 0) return 0;
    if (c->data_top[0] && is_mounted(c->data_top)) return 0;
    const char *env = getenv("ARMDECK_DATA_TOP");
    char mp[PATH_MAX];
    if (env && env[0]) snprintf(mp, sizeof(mp), "%s", env);
    else snprintf(mp, sizeof(mp), "%s/data", RUN_BASE);
    mkdir_p(RUN_BASE, 0755);
    mkdir_p(mp, 0755);
    if (!is_mounted(mp)) {
        char dev[PATH_MAX], disk[PATH_MAX];
        int got = -1;
        /* 与启动磁盘绑定查找 ARMDECK_DATA，内置存储优先于标签猜测。 */
        /* Bind ARMDECK_DATA lookup to the boot disk; avoids SD/internal label ambiguity. */
        if (detect_boot_disk(c->root_dev, disk, sizeof(disk)) == 0 &&
            find_part_on_disk(disk, "ARMDECK", dev, sizeof(dev)) == 0) {
            got = 0;
        } else if (resolve_label_dev("ARMDECK_DATA", dev, sizeof(dev)) == 0) {
            got = 0;
        }
        if (got != 0) {
            fprintf(stderr, "ARMDECK_DATA device not found\n");
            return -1;
        }
        /* mount(2) 的 data 只传 btrfs 选项；noatime 属于 VFS 标志，不能放进 data 字符串。 */
        /* mount(2) data only accepts btrfs options; noatime is a VFS flag, not data. */
        if (mount(dev, mp, "btrfs", rw ? 0 : MS_RDONLY, "subvolid=5") < 0) {
            fprintf(stderr, "mount DATA %s -> %s failed: %s\n", dev, mp, strerror(errno));
            return -1;
        }
        c->data_mounted_by_us = 1;
    }
    snprintf(c->data_top, sizeof(c->data_top), "%s", mp);
    return 0;
}

static void release_data(Ctx *c)
{
    if (c->data_mounted_by_us && c->data_top[0]) {
        umount(c->data_top);
        c->data_mounted_by_us = 0;
    }
}

static int state_read(Ctx *c, const char *key, char *out, size_t n)
{
    char p[PATH_MAX], b[PATH_MAX];
    snprintf(p, sizeof(p), "%s/armdeck-state/%s", c->esp_mnt, key);
    for (int try = 0; try < 2; try++) {
        const char *f = try == 0 ? p : (snprintf(b, sizeof(b), "%s.bak", p), b);
        int fd = open(f, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char buf[256];
        ssize_t r = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (r <= 0) continue;
        buf[r] = 0;
        while (r > 0 && (buf[r-1] == '\n' || buf[r-1] == '\r' || buf[r-1] == ' ')) buf[--r] = 0;
        if (r > 0) { snprintf(out, n, "%s", buf); return 0; }
    }
    return -1;
}

static int state_write_one(Ctx *c, const char *key, const char *val)
{
    char dir[PATH_MAX], p[PATH_MAX], b[PATH_MAX], tmp[PATH_MAX], buf[512];
    snprintf(dir, sizeof(dir), "%s/armdeck-state", c->esp_mnt);
    mkdir_p(dir, 0755);
    snprintf(p, sizeof(p), "%s/%s", dir, key);
    snprintf(b, sizeof(b), "%s.bak", p);
    snprintf(buf, sizeof(buf), "%s\n", val);
    snprintf(tmp, sizeof(tmp), "%s.tmp", p);
    if (write_atomic_text(tmp, buf) < 0) return -1;
    rename(tmp, p);
    snprintf(tmp, sizeof(tmp), "%s.tmp", b);
    write_atomic_text(tmp, buf);
    rename(tmp, b);
    return 0;
}

static int state_write(Ctx *c, const char *key, const char *val)
{
    if (ensure_esp(c, 1) < 0) return -1;
    return state_write_one(c, key, val);
}

static int remove_file(const char *path)
{
    if (unlink(path) < 0 && errno != ENOENT) return -1;
    return 0;
}

/* ---------------- btrfs 子卷 / whitelist ---------------- */
static int btrfs_create_subvol(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0) return S_ISDIR(st.st_mode) ? 0 : -1;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char *slash = strrchr(tmp, '/');
    if (!slash) return -1;
    *slash = 0;
    const char *name = slash + 1;
    mkdir_p(tmp, 0755);
    int dfd = open(tmp, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return -1;
    struct { long long fd; char name[4088]; } args;
    memset(&args, 0, sizeof(args));
    snprintf(args.name, sizeof(args.name), "%s", name);
    int rc = ioctl(dfd, BTRFS_IOC_SUBVOL_CREATE, &args);
    close(dfd);
    return rc;
}

static int btrfs_set_subvol_ro(const char *path, int ro)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    uint64_t flags = 0;
    if (ioctl(fd, BTRFS_IOC_SUBVOL_GETFLAGS, &flags) < 0) {
        close(fd);
        return -1;
    }
    if (ro) flags |= BTRFS_SUBVOL_RDONLY;
    else flags &= ~BTRFS_SUBVOL_RDONLY;
    int rc = ioctl(fd, BTRFS_IOC_SUBVOL_SETFLAGS, &flags);
    close(fd);
    return rc;
}

static const char *default_whitelist[] = {
    "etc/armdeck",
    "etc/NetworkManager/system-connections",
    "etc/bluetooth",
    "var/lib/bluetooth",
    "etc/localtime",
    "etc/locale.conf",
    "etc/vconsole.conf",
    "etc/sddm.conf.d",
    NULL
};

static void migrate_one(Ctx *c, const char *old_up, const char *new_up, const char *rel)
{
    if (strstr(rel, "..") || rel[0] == '/') return;
    char src[PATH_MAX], dst[PATH_MAX];
    snprintf(src, sizeof(src), "%s/%s", old_up, rel);
    snprintf(dst, sizeof(dst), "%s/%s", new_up, rel);
    struct stat st;
    if (lstat(src, &st) < 0) return;
    char *slash = strrchr(dst, '/');
    if (slash) { *slash = 0; mkdir_p(dst, 0755); *slash = '/'; }
    copy_tree(src, dst);
}

/* ---------------- 默认更新流程 ---------------- */
static int default_esp_apply(Ctx *c, Manifest *m, const char *manifest_path)
{
    int rw = 1;
    if (ensure_esp(c, rw) < 0) return -1;
    char ardir[PATH_MAX], newdir[PATH_MAX], prevdir[PATH_MAX];
    snprintf(ardir, sizeof(ardir), "%s/ARMDECK", c->esp_mnt);
    snprintf(newdir, sizeof(newdir), "%s/ARMDECK.new", c->esp_mnt);
    snprintf(prevdir, sizeof(prevdir), "%s/ARMDECK.prev", c->esp_mnt);
    progress_set("running", "更新启动文件", "校验并准备 ARMDECK.new", 5, "");
    rm_rf(newdir);
    mkdir_p(newdir, 0755);
    struct stat st;
    if (stat(ardir, &st) == 0) {
        if (copy_tree(ardir, newdir) < 0) { result_set("error", 0, "", "复制当前 ARMDECK 失败", strerror(errno)); return -1; }
    }
    int reboot = 0;
    for (int i = 0; i < m->nboot; i++) {
        BootFile *b = &m->boot[i];
        char src[PATH_MAX];
        snprintf(src, sizeof(src), "%s/%s", c->update_dir, b->path);
        char sho[65];
        if (b->sha[0] && sha256_file(src, sho) == 0 && strcmp(sho, b->sha) != 0) {
            result_set("error", 0, "", "ESP 文件校验失败", b->dest);
            return -1;
        }
        const char *rel = b->dest;
        if (!strncmp(rel, "ARMDECK/", 8)) rel += 8;
        if (rel[0] == '/' || strstr(rel, "..")) {
            result_set("error", 0, "", "ESP 目标路径非法", b->dest);
            return -1;
        }
        char oldp[PATH_MAX], newp[PATH_MAX];
        snprintf(oldp, sizeof(oldp), "%s/%s", ardir, rel);
        snprintf(newp, sizeof(newp), "%s/%s", newdir, rel);
        char oldsha[65] = "";
        int oldexists = (sha256_file(oldp, oldsha) == 0);
        int changed = !oldexists || !b->sha[0] || strcmp(oldsha, b->sha) != 0;
        if (changed && (!strcmp(rel, "Image.gz") || !strcmp(rel, "initramfs.gz") ||
                        !strcmp(rel, "dtbs.img") || !strcmp(rel, "cmdline.txt")))
            reboot = 1;
        char *slash = strrchr(newp, '/');
        if (slash) { *slash = 0; mkdir_p(newp, 0755); *slash = '/'; }
        int in = open(src, O_RDONLY | O_CLOEXEC);
        if (in < 0) { result_set("error", 0, "", "缺少更新文件", b->path); return -1; }
        int out = open(newp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (out < 0) { close(in); result_set("error", 0, "", "写入 ARMDECK.new 失败", rel); return -1; }
        char buf[1 << 20]; ssize_t n;
        while ((n = read(in, buf, sizeof(buf))) > 0) {
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(out, buf + off, (size_t)(n - off));
                if (w <= 0) { close(in); close(out); result_set("error", 0, "", "写入失败", rel); return -1; }
                off += w;
            }
        }
        fsync(out); close(out); close(in);
        progress_set("running", "更新启动文件", "准备 ARMDECK.new", 5 + (int)((long double)(i + 1) * 85 / (m->nboot ? m->nboot : 1)), b->dest);
    }
    sync();
    progress_set("running", "更新启动文件", "切换 ARMDECK", 95, "");
    rm_rf(prevdir);
    if (rename(ardir, prevdir) < 0) { result_set("error", 0, "", "切换 ARMDECK.prev 失败", strerror(errno)); return -1; }
    if (rename(newdir, ardir) < 0) {
        rename(prevdir, ardir);
        result_set("error", 0, "", "切换 ARMDECK 失败", strerror(errno));
        return -1;
    }
    sync();
    progress_set("done", "更新启动文件", "完成", 100, reboot ? "需要重启生效" : "无需重启");
    result_set("ok", reboot, "", reboot ? "ESP 启动文件已更新，需要重启" : "ESP 文件已更新", "");
    return 0;
}

static int default_armdecksys_apply(Ctx *c, Manifest *m, const char *manifest_path)
{
    (void)manifest_path;
    if (!m->has_system) { result_set("error", 0, "", "manifest 缺少 system 组件", ""); return -1; }
    if (ensure_esp(c, 1) < 0 || ensure_data_top(c, 1) < 0) return -1;
    char oldslot[8], target[8];
    if (c->slot[0]) snprintf(oldslot, sizeof(oldslot), "%s", c->slot);
    else if (state_read(c, "slot", oldslot, sizeof(oldslot)) < 0) snprintf(oldslot, sizeof(oldslot), "A");
    if (!strcmp(oldslot, "A")) snprintf(target, sizeof(target), "B"); else snprintf(target, sizeof(target), "A");
    if (c->target_slot[0] && strcmp(c->target_slot, oldslot) != 0) snprintf(target, sizeof(target), "%s", c->target_slot);

    char syssrc[PATH_MAX];
    snprintf(syssrc, sizeof(syssrc), "%s/%s", c->update_dir, m->system_path);
    char sha[65];
    progress_set("running", "更新 ARMDECKSYS", "校验新系统镜像", 2, "");
    if (sha256_file(syssrc, sha) < 0) { result_set("error", 0, "", "读取新系统镜像失败", syssrc); return -1; }
    if (m->system_sha[0] && strcmp(sha, m->system_sha) != 0) { result_set("error", 0, "", "新系统镜像 SHA256 不匹配", ""); return -1; }
    int sfd = open(syssrc, O_RDONLY | O_CLOEXEC);
    char magic[4];
    if (sfd < 0 || read(sfd, magic, 4) != 4 || memcmp(magic, "hsqs", 4) != 0) {
        if (sfd >= 0) close(sfd);
        result_set("error", 0, "", "不是合法 squashfs 镜像", "");
        return -1;
    }
    close(sfd);

    char top_a[PATH_MAX], top_b[PATH_MAX];
    snprintf(top_a, sizeof(top_a), "%s/@overlayA", c->data_top);
    snprintf(top_b, sizeof(top_b), "%s/@overlayB", c->data_top);
    struct stat st;
    int has_a = stat(top_a, &st) == 0, has_b = stat(top_b, &st) == 0;
    progress_set("running", "更新 ARMDECKSYS", "准备系统层槽位", 8, "");
    if (!has_a) btrfs_create_subvol(top_a);
    if (!has_b) btrfs_create_subvol(top_b);
    char top_var[PATH_MAX];
    snprintf(top_var, sizeof(top_var), "%s/@var", c->data_top);
    if (stat(top_var, &st) != 0) btrfs_create_subvol(top_var);

    char old_ov[PATH_MAX], new_ov[PATH_MAX], old_up[PATH_MAX], new_up[PATH_MAX];
    snprintf(old_ov, sizeof(old_ov), "%s/@overlay%s", c->data_top, oldslot);
    snprintf(new_ov, sizeof(new_ov), "%s/@overlay%s", c->data_top, target);
    snprintf(old_up, sizeof(old_up), "%s/upper", old_ov);
    snprintf(new_up, sizeof(new_up), "%s/upper", new_ov);
    /* 默认只读模式下目标槽可能残留 btrfs ro 属性；写入前先恢复可写。 */
    /* Default RO mode may leave target subvol read-only; clear ro before writing. */
    if (stat(new_ov, &st) == 0) btrfs_set_subvol_ro(new_ov, 0);
    progress_set("running", "更新 ARMDECKSYS", "清理目标系统层", 9, "");
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/upper", new_ov); rm_rf(p); mkdir_p(p, 0755);
    snprintf(p, sizeof(p), "%s/work", new_ov); rm_rf(p); mkdir_p(p, 0755);
    progress_set("running", "更新 ARMDECKSYS", "迁移白名单配置", 11, "");
    mkdir_p(new_ov, 0755);
    for (int i = 0; default_whitelist[i]; i++)
        migrate_one(c, old_up, new_up, default_whitelist[i]);
    for (int i = 0; i < m->nwhitelist; i++)
        migrate_one(c, old_up, new_up, m->whitelist[i]);
    /* 首次启用 /var 子卷：从旧 overlay upper/var 迁移关键持久状态。 */
    /* First @var provisioning: migrate persistent state from old overlay upper/var. */
    {
        static const char *var_wl[] = {
            "lib/armdeck", "lib/bluetooth", "lib/NetworkManager", NULL
        };
        for (int i = 0; var_wl[i]; i++) {
            char vs[PATH_MAX], vd[PATH_MAX];
            snprintf(vs, sizeof(vs), "%s/var/%s", old_up, var_wl[i]);
            snprintf(vd, sizeof(vd), "%s/%s", top_var, var_wl[i]);
            struct stat vst;
            if (lstat(vs, &vst) != 0 || lstat(vd, &vst) == 0) continue;
            char *sl = strrchr(vd, '/');
            if (sl) { *sl = 0; mkdir_p(vd, 0755); *sl = '/'; }
            copy_tree(vs, vd);
        }
    }

    /* rootfs A/B 两个槽都放在 ARMDECK 分区顶层 system/ 下。
     * Both rootfs A/B slots live under ARMDECK top-level system/. */
    char sysdir[PATH_MAX], dst[PATH_MAX], part[PATH_MAX];
    snprintf(sysdir, sizeof(sysdir), "%s/system", c->data_top);
    mkdir_p(sysdir, 0755);
    snprintf(dst, sizeof(dst), "%s/ARMDECKSYS.%s", sysdir, target);
    snprintf(part, sizeof(part), "%s/ARMDECKSYS.%s.part", sysdir, target);
    {
        unlink(part);
        long long need = file_size_or_zero(syssrc) + 128LL * 1024 * 1024;
        long long avail = fs_free_bytes(c->data_top) + file_size_or_zero(dst);
        if (avail >= 0 && avail < need) {
            char nb[64], ab[64], msg[256];
            fmt_mb(nb, sizeof(nb), need); fmt_mb(ab, sizeof(ab), avail);
            snprintf(msg, sizeof(msg),
                     "ARMDECK_DATA 空间不足（需要 %s，可用 %s），无法写入槽 %s；旧槽已保留",
                     nb, ab, target);
            result_set("error", 0, "", msg, "no space");
            return -1;
        }
    }
    {
        int in = open(syssrc, O_RDONLY | O_CLOEXEC);
        int out = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (in < 0 || out < 0) {
            if (in >= 0) close(in);
            if (out >= 0) close(out);
            result_set("error", 0, "", "创建目标 rootfs 镜像失败", "");
            return -1;
        }
        progress_set("running", "更新 ARMDECKSYS", target[0] == 'B' ? "写入插槽 B 镜像" : "写入插槽 A 镜像", 12, "0%");
        /* staging 与目标槽同在 ARMDECK_DATA btrfs 上：优先用 FICLONE reflink
         * 克隆，几乎不占额外空间且瞬时完成；跨文件系统/不支持时回退普通拷贝。
         * staging and target slot are on the same ARMDECK_DATA btrfs: prefer
         * FICLONE reflink (O(1), no extra copy), fall back to read/write copy. */
        int cloned = (ioctl(out, FICLONE, in) == 0);
        if (!cloned)
            lseek(in, 0, SEEK_SET);
        if (cloned) {
            fsync(out);
            struct stat st_in = {0}, st_out = {0};
            if (fstat(in, &st_in) != 0 || fstat(out, &st_out) != 0 ||
                st_in.st_size != st_out.st_size) {
                close(in); close(out);
                result_set("error", 0, "", "写入 rootfs 槽失败", "");
                return -1;
            }
            progress_set("running", "更新 ARMDECKSYS", target[0] == 'B' ? "写入插槽 B 镜像" : "写入插槽 A 镜像", 80, "reflink");
        } else {
            char buf[1 << 20];
            ssize_t n;
            long long done = 0, total = m->system_size;
            if (total <= 0) { struct stat st2; fstat(in, &st2); total = st2.st_size; }
            int lastpct = -1;
            while ((n = read(in, buf, sizeof(buf))) > 0) {
                ssize_t off = 0;
                while (off < n) {
                    ssize_t w = write(out, buf + off, (size_t)(n - off));
                    if (w <= 0) {
                        close(in); close(out);
                        result_set("error", 0, "", "写入 rootfs 槽失败", "");
                        return -1;
                    }
                    off += w;
                }
                done += n;
                int pct = 12 + (int)(68.0 * (double)done / (double)total);
                if (pct != lastpct) {
                    char d[128];
                    snprintf(d, sizeof(d), "%.1f / %.1f MB", (double)done/1048576.0, (double)total/1048576.0);
                    progress_set("running", "更新 ARMDECKSYS", target[0] == 'B' ? "写入插槽 B 镜像" : "写入插槽 A 镜像", pct, d);
                    lastpct = pct;
                }
            }
            fsync(out); close(out); close(in);
        }
        if (cloned) close(out);
        if (cloned) {
            /* reflink 克隆与原文件共享同一份 COW extents，源文件已通过上面的
             * SHA256 校验；不再重复整份读取 4.8GB 目标文件。 */
        } else {
            char got[65];
            if (sha256_file(part, got) < 0 || (m->system_sha[0] && strcmp(got, m->system_sha) != 0)) {
                result_set("error", 0, "", "写入后校验失败", "");
                return -1;
            }
        }
        if (cloned) close(in);
        rename(part, dst);
        sync();
    }

    /* 启动文件配对交换 / pair boot files swap on ESP */
    progress_set("running", "更新 ARMDECKSYS", "更新启动文件", 82, "");
    char ardir[PATH_MAX], nextdir[PATH_MAX], prevdir[PATH_MAX];
    snprintf(ardir, sizeof(ardir), "%s/ARMDECK", c->esp_mnt);
    snprintf(nextdir, sizeof(nextdir), "%s/ARMDECK.next", c->esp_mnt);
    snprintf(prevdir, sizeof(prevdir), "%s/ARMDECK.prev", c->esp_mnt);
    rm_rf(nextdir);
    mkdir_p(nextdir, 0755);
    if (stat(ardir, &st) == 0) copy_tree(ardir, nextdir);
    for (int i = 0; i < m->nboot; i++) {
        BootFile *b = &m->boot[i];
        char src[PATH_MAX];
        snprintf(src, sizeof(src), "%s/%s", c->update_dir, b->path);
        char sho2[65];
        if (b->sha[0] && sha256_file(src, sho2) == 0 && strcmp(sho2, b->sha) != 0) {
            result_set("error", 0, "", "启动文件校验失败", b->dest);
            return -1;
        }
        const char *rel = b->dest;
        if (!strncmp(rel, "ARMDECK/", 8)) rel += 8;
        if (rel[0] == '/' || strstr(rel, "..")) continue;
        char dstf[PATH_MAX];
        snprintf(dstf, sizeof(dstf), "%s/%s", nextdir, rel);
        char *slash = strrchr(dstf, '/');
        if (slash) { *slash = 0; mkdir_p(dstf, 0755); *slash = '/'; }
        int in = open(src, O_RDONLY | O_CLOEXEC);
        int out = open(dstf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (in >= 0 && out >= 0) {
            char cbuf[1 << 20]; ssize_t r;
            while ((r = read(in, cbuf, sizeof(cbuf))) > 0) write(out, cbuf, (size_t)r);
            fsync(out);
        }
        if (in >= 0) close(in);
        if (out >= 0) close(out);
    }
    sync();
    rm_rf(prevdir);
    rename(ardir, prevdir);
    if (rename(nextdir, ardir) < 0) {
        rename(prevdir, ardir);
        result_set("error", 0, "", "切换 ARMDECK 失败", strerror(errno));
        return -1;
    }
    sync();
    /* 状态提交 / commit state */
    progress_set("running", "更新 ARMDECKSYS", "写入启动状态", 96, "");
    state_write(c, "slot", target);
    state_write(c, "prev_slot", oldslot);
    state_write(c, "pending", "1");
    state_write(c, "tries", "0");
    char req[PATH_MAX];
    snprintf(req, sizeof(req), "%s/armdeck-state/update-request.json", c->esp_mnt);
    unlink(req);
    char reqbak[PATH_MAX];
    snprintf(reqbak, sizeof(reqbak), "%s.bak", req);
    unlink(reqbak);
    sync();
    progress_set("done", "更新 ARMDECKSYS", "完成", 100, "即将重启进入新系统");
    result_set("ok", 1, target, "系统层已切换到新槽位", "");
    return 0;
}

static int source_is_usb(const char *path)
{
    char rp[PATH_MAX];
    if (!realpath(path, rp)) return 0;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char dev[512], mnt[512], rest[1024];
    char best_dev[512] = "", best_mnt[512] = "";
    size_t best_len = 0;
    while (fscanf(f, "%511s %511s %1023[^\n]\n", dev, mnt, rest) == 3) {
        size_t l = strlen(mnt);
        if (l >= best_len && !strncmp(rp, mnt, l) && (rp[l] == '/' || rp[l] == 0)) {
            best_len = l;
            snprintf(best_dev, sizeof(best_dev), "%s", dev);
            snprintf(best_mnt, sizeof(best_mnt), "%s", mnt);
        }
    }
    fclose(f);
    if (!best_dev[0]) return 0;
    const char *base = strrchr(best_dev, '/');
    if (!base) return 0;
    base++;
    if (strncmp(base, "sd", 2) != 0) return 0;
    char sysp[512], val[16] = "";
    snprintf(sysp, sizeof(sysp), "/sys/class/block/%.16s/removable", base);
    int fd = open(sysp, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t r = read(fd, val, sizeof(val) - 1);
    close(fd);
    if (r <= 0) return 0;
    val[r] = 0;
    return val[0] == '1';
}

/* 分区设备 -> 父磁盘设备：通过 sysfs 动态推导，绝不使用写死盘符。
 * Partition -> parent disk via sysfs; never hardcode a disk name. */
static int part_to_disk(const char *part, char *out, size_t n)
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

/* 整卡更新只允许写入启动用的可移动 SD 卡，拒绝内部 eMMC/UFS/NVMe。
 * Whole-card update may only target the boot SD card, never internal storage. */
static int disk_is_sd(const char *disk)
{
    const char *base = strrchr(disk, '/');
    base = base ? base + 1 : disk;
    char p[PATH_MAX], buf[64] = "";
    snprintf(p, sizeof(p), "/sys/class/block/%s/device/type", base);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0) return 0;
    buf[r] = 0;
    while (r > 0 && (buf[r-1] == '\n' || buf[r-1] == '\r' || buf[r-1] == ' ')) buf[--r] = 0;
    return strcmp(buf, "SD") == 0;
}

static int default_image_apply(Ctx *c, Manifest *m, const char *manifest_path)
{
    (void)manifest_path;
    if (!image_update_enabled()) {
        result_set("error", 0, "", "整卡更新暂未开放", "disabled");
        return -1;
    }
    if (!m->has_image) { result_set("error", 0, "", "manifest 缺少 image 组件", ""); return -1; }
    /* 目标盘从启动分区动态推导，并校验与 data 分区同盘、且必须是 SD 卡。 */
    /* Derive target from boot root partition, verify same disk as data and SD. */
    char root_disk[PATH_MAX] = "", data_disk[PATH_MAX] = "";
    if (!c->root_dev[0] || part_to_disk(c->root_dev, root_disk, sizeof(root_disk)) < 0) {
        result_set("error", 0, "", "无法确定启动存储磁盘，拒绝整卡更新", c->root_dev);
        return -1;
    }
    if (!c->target_disk[0]) snprintf(c->target_disk, sizeof(c->target_disk), "%s", root_disk);
    if (strcmp(c->target_disk, root_disk) != 0) {
        result_set("error", 0, "", "目标磁盘与启动分区不一致，拒绝整卡更新", c->target_disk);
        return -1;
    }
    if (c->data_dev[0] && part_to_disk(c->data_dev, data_disk, sizeof(data_disk)) == 0 &&
        strcmp(data_disk, c->target_disk) != 0) {
        result_set("error", 0, "", "数据分区不在目标 SD 卡上，拒绝整卡更新", c->data_dev);
        return -1;
    }
    if (!disk_is_sd(c->target_disk)) {
        /* 内置存储整盘覆盖会清掉 Android/userdata 等；默认流程只支持 SD 整卡，
         * 内置存储布局变更必须通过分区安全的 update.sh/安装器处理。 */
        /* Raw full-disk write on internal storage would erase userdata; refuse. */
        result_set("error", 0, "", "内置存储不支持整盘镜像覆盖，请使用分区安全更新脚本", c->target_disk);
        return -1;
    }
    /* 整卡镜像只允许 USB 源 / whole-card image source must be USB */
    char src_file[PATH_MAX] = "";
    const char *tar_member = NULL;
    char member_buf[512] = "";
    if (c->tar_path[0]) {
        /* tar 内成员路径 / member inside tar */
        snprintf(member_buf, sizeof(member_buf), "%s", m->image_path);
        if (c->update_dir[0] && c->tar_path[0]) {
            /* 兼容带 armdeck-update/ 前缀，由 tar_find 自动匹配 */
        }
        tar_member = member_buf;
        if (c->usb_mnt[0] && !path_is_under(c->tar_path, c->usb_mnt) && !source_is_usb(c->tar_path)) {
            result_set("error", 0, "", "整卡更新源必须在 USB 上", c->tar_path);
            return -1;
        }
        if (!source_is_usb(c->tar_path)) {
            result_set("error", 0, "", "整卡更新源必须在 USB 上", c->tar_path);
            return -1;
        }
    } else {
        snprintf(src_file, sizeof(src_file), "%s/%s", c->update_dir, m->image_path);
        if (!source_is_usb(src_file)) {
            result_set("error", 0, "", "整卡更新源必须在 USB 上", src_file);
            return -1;
        }
    }

    progress_set("running", "整卡更新", "校验镜像", 1, "");
    char sha[65];
    if (tar_member) {
        int tfd = open(c->tar_path, O_RDONLY | O_CLOEXEC);
        if (tfd < 0) { result_set("error", 0, "", "打开 USB 更新包失败", strerror(errno)); return -1; }
        off_t off; unsigned long long size;
        if (tar_find_member(tfd, tar_member, &off, &size) <= 0) {
            close(tfd);
            result_set("error", 0, "", "USB 更新包中缺少整卡镜像", tar_member);
            return -1;
        }
        if (m->image_sha[0]) {
            sha256_ctx sc; unsigned char buf[1 << 20];
            unsigned long long done = 0;
            sha256_init(&sc);
            while (done < size) {
                size_t want = sizeof(buf);
                if ((unsigned long long)want > size - done) want = (size_t)(size - done);
                if (read_full_at(tfd, off + (off_t)done, buf, want) < 0) { close(tfd); result_set("error", 0, "", "读取 USB 更新包失败", ""); return -1; }
                sha256_update(&sc, buf, want);
                done += want;
                int pct = 1 + (int)(8.0 * (double)done / (double)size);
                progress_set("running", "整卡更新", "校验镜像", pct, "校验 USB 镜像 SHA256");
            }
            sha256_final(&sc, sha);
            if (strcmp(sha, m->image_sha) != 0) {
                close(tfd);
                result_set("error", 0, "", "整卡镜像 SHA256 不匹配", "");
                return -1;
            }
        }
        close(tfd);
    } else {
        if (m->image_sha[0] && sha256_file(src_file, sha) == 0 && strcmp(sha, m->image_sha) != 0) {
            result_set("error", 0, "", "整卡镜像 SHA256 不匹配", "");
            return -1;
        }
    }

    progress_set("running", "整卡更新", "卸载目标存储", 10, "");
    umount("/home"); umount(c->esp_mnt); umount(c->data_top); umount("/mnt/btrfs");
    sync();
    int devfd = open(c->target_disk, O_RDWR | O_CLOEXEC);
    if (devfd < 0) { result_set("error", 0, "", "打开目标磁盘失败", c->target_disk); return -1; }
    char zcmd[PATH_MAX * 3];
    const char *zstd = "/bin/zstd";
    if (access(zstd, X_OK) != 0) zstd = "zstd";
    char helper[PATH_MAX];
    ssize_t hl = readlink("/proc/self/exe", helper, sizeof(helper) - 1);
    if (hl > 0) helper[hl] = 0; else snprintf(helper, sizeof(helper), "/bin/armdeck-update");
    if (tar_member)
        snprintf(zcmd, sizeof(zcmd), "'%s' helper tar-cat '%s' '%s' | '%s' -d -c 2>/dev/null",
                 helper, c->tar_path, tar_member, zstd);
    else
        snprintf(zcmd, sizeof(zcmd), "'%s' -d -c '%s' 2>/dev/null", zstd, src_file);
    FILE *p = popen(zcmd, "r");
    if (!p) { close(devfd); result_set("error", 0, "", "启动解压失败", ""); return -1; }
    unsigned char buf[1 << 20];
    size_t n;
    long long done = 0, total = m->image_uncompressed;
    off_t woff = 0;
    int lastpct = -1;
    progress_set("running", "整卡更新", "写入 SD 卡", 12, "0%");
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) {
        ssize_t off = 0;
        while (off < (ssize_t)n) {
            ssize_t w = pwrite(devfd, buf + off, n - (size_t)off, woff);
            if (w <= 0) { pclose(p); close(devfd); result_set("error", 0, "", "写入整卡失败", strerror(errno)); return -1; }
            off += w; woff += w;
        }
        done += (long long)n;
        if (total > 0) {
            int pct = 12 + (int)(80.0 * (double)done / (double)total);
            if (pct != lastpct) {
                char d[128]; snprintf(d, sizeof(d), "%.1f / %.1f MB", (double)done/1048576.0, (double)total/1048576.0);
                progress_set("running", "整卡更新", "写入 SD 卡", pct, d);
                lastpct = pct;
            }
        }
    }
    int rc = pclose(p);
    fsync(devfd);
    close(devfd);
    if (rc != 0) { result_set("error", 0, "", "整卡镜像解压写入失败", ""); return -1; }
    progress_set("done", "整卡更新", "完成", 100, "即将重启");
    result_set("ok", 1, "", "整卡更新完成", "");
    return 0;
}

/* ---------------- apply（脚本或默认流程） ---------------- */
static int apply_manifest(const char *manifest_path, Manifest *m_out)
{
    Manifest m;
    unlink(g_result_file);
    if (parse_manifest_file(manifest_path, &m) != 0) {
        result_set("error", 0, "", "manifest 解析失败", manifest_path);
        return -1;
    }
    if (m_out) *m_out = m;
    if (!strcmp(m.mode, "image") && !image_update_enabled()) {
        result_set("error", 0, "", "整卡更新暂未开放", "disabled");
        return -1;
    }
    Ctx c;
    ctx_init(&c);
    if (!c.manifest[0]) snprintf(c.manifest, sizeof(c.manifest), "%s", manifest_path);
    if (!c.update_dir[0]) {
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s", manifest_path);
        char *slash = strrchr(tmp, '/');
        if (slash) { *slash = 0; snprintf(c.update_dir, sizeof(c.update_dir), "%s", tmp); }
        else snprintf(c.update_dir, sizeof(c.update_dir), ".");
    }
    if (m.has_script) {
        char script[PATH_MAX];
        snprintf(script, sizeof(script), "%s/%s", c.update_dir, m.script_path);
        if (strstr(m.script_path, "..") || m.script_path[0] == '/') {
            result_set("error", 0, "", "更新脚本路径非法", m.script_path);
            return -1;
        }
        if (access(script, F_OK) != 0) {
            result_set("error", 0, "", "manifest 声明了更新脚本但文件不存在", m.script_path);
            return -1;
        }
        char got[65];
        if (sha256_file(script, got) < 0 || strcmp(got, m.script_sha) != 0) {
            result_set("error", 0, "", "更新脚本 SHA256 不匹配", m.script_path);
            return -1;
        }
        setenv("ARMDECK_UPDATE_MODE", m.mode, 1);
        setenv("ARMDECK_UPDATE_VERSION", m.version, 1);
        setenv("ARMDECK_UPDATE_DIR", c.update_dir, 1);
        setenv("ARMDECK_UPDATE_MANIFEST", manifest_path, 1);
        setenv("ARMDECK_UPDATE_SCHEMA", "1", 1);
        char self[PATH_MAX];
        ssize_t sl = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (sl > 0) { self[sl] = 0; setenv("ARMDECK_HELPER", self, 1); }
        else setenv("ARMDECK_HELPER", "/bin/armdeck-update", 1);
        if (getenv("ARMDECK_PROGRESS_FILE")) setenv("ARMDECK_PROGRESS_FILE", getenv("ARMDECK_PROGRESS_FILE"), 1);
        else setenv("ARMDECK_PROGRESS_FILE", g_progress_file, 1);
        if (getenv("ARMDECK_RESULT_FILE")) setenv("ARMDECK_RESULT_FILE", getenv("ARMDECK_RESULT_FILE"), 1);
        else setenv("ARMDECK_RESULT_FILE", g_result_file, 1);
        pid_t pid = fork();
        if (pid == 0) {
            execl("/bin/sh", "sh", script, (char *)NULL);
            _exit(127);
        }
        int st = 0;
        if (pid < 0) { result_set("error", 0, "", "fork 更新脚本失败", strerror(errno)); return -1; }
        waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            result_set("error", 0, "", "更新脚本执行失败", "");
            return -1;
        }
        return 0;
    }
    if (!strcmp(m.mode, "esp")) return default_esp_apply(&c, &m, manifest_path);
    if (!strcmp(m.mode, "armdecksys")) return default_armdecksys_apply(&c, &m, manifest_path);
    if (!strcmp(m.mode, "image")) return default_image_apply(&c, &m, manifest_path);
    result_set("error", 0, "", "未知更新模式", m.mode);
    return -1;
}

/* ---------------- bundle 解析 ---------------- */
typedef struct {
    char kind[8];      /* dir | tar */
    char path[PATH_MAX];    /* dir or tar path */
    char dir[PATH_MAX];     /* unpacked manifest dir for dir */
    char tar_manifest[256]; /* manifest member inside tar */
    char tar_prefix[64];    /* prefix before manifest.json */
} Bundle;

static int inspect_bundle(const char *input, Bundle *b, Manifest *m, char *err, size_t errsz)
{
    memset(b, 0, sizeof(*b));
    struct stat st;
    if (stat(input, &st) < 0) { snprintf(err, errsz, "路径不存在: %s", input); return -1; }
    if (S_ISDIR(st.st_mode)) {
        char mp[PATH_MAX];
        snprintf(mp, sizeof(mp), "%s/manifest.json", input);
        if (access(mp, R_OK) != 0) {
            snprintf(mp, sizeof(mp), "%s/armdeck-update/manifest.json", input);
        }
        if (access(mp, R_OK) != 0) { snprintf(err, errsz, "目录内没有 manifest.json"); return -1; }
        snprintf(b->kind, sizeof(b->kind), "dir");
        snprintf(b->path, sizeof(b->path), "%s", input);
        char *slash = strrchr(mp, '/');
        size_t l = (size_t)(slash - mp);
        if (l >= sizeof(b->dir)) l = sizeof(b->dir) - 1;
        memcpy(b->dir, mp, l); b->dir[l] = 0;
        if (parse_manifest_file(mp, m) != 0) { snprintf(err, errsz, "manifest 解析失败"); return -1; }
        return 0;
    }
    if (S_ISREG(st.st_mode)) {
        int fd = open(input, O_RDONLY | O_CLOEXEC);
        if (fd < 0) { snprintf(err, errsz, "打不开文件"); return -1; }
        char *buf = NULL; size_t len = 0;
        if (tar_read_member_buf(fd, "armdeck-update/manifest.json", &buf, &len) == 0) {
            snprintf(b->tar_prefix, sizeof(b->tar_prefix), "armdeck-update/");
        } else if (tar_read_member_buf(fd, "manifest.json", &buf, &len) == 0) {
            b->tar_prefix[0] = 0;
        } else {
            close(fd);
            snprintf(err, errsz, "tar 内没有 manifest.json");
            return -1;
        }
        close(fd);
        int rc = parse_manifest_buf(buf, len, m);
        free(buf);
        if (rc != 0) { snprintf(err, errsz, "manifest 解析失败"); return -1; }
        snprintf(b->kind, sizeof(b->kind), "tar");
        snprintf(b->path, sizeof(b->path), "%s", input);
        snprintf(b->tar_manifest, sizeof(b->tar_manifest), "%smanifest.json", b->tar_prefix);
        return 0;
    }
    snprintf(err, errsz, "不支持的更新包类型");
    return -1;
}

static int extract_bundle_to(const Bundle *b, const char *dest, const char *title)
{
    mkdir_p(dest, 0755);
    if (!strcmp(b->kind, "dir")) {
        /* 目录带 armdeck-update/ 或直接 manifest: 统一复制到 dest/armdeck-update 如果有子目录 */
        char sub[PATH_MAX];
        snprintf(sub, sizeof(sub), "%s/armdeck-update", b->path);
        struct stat st;
        if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode))
            return copy_tree(sub, dest);
        return copy_tree(b->path, dest);
    }
    int fd = open(b->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int rc = tar_extract_all(fd, dest, title, 0, 100);
    close(fd);
    return rc;
}

static int bundle_dir_after_extract(const char *dest, char *out, size_t n)
{
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/armdeck-update/manifest.json", dest);
    if (access(p, R_OK) == 0) { snprintf(out, n, "%s/armdeck-update", dest); return 0; }
    snprintf(p, sizeof(p), "%s/manifest.json", dest);
    if (access(p, R_OK) == 0) { snprintf(out, n, "%s", dest); return 0; }
    return -1;
}

/* ---------------- 状态/请求输出 ---------------- */
static void json_escape_print(const char *s)
{
    putchar('"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { putchar('\\'); putchar(c); }
        else if (c == '\n') printf("\\n");
        else if (c == '\r') printf("\\r");
        else if (c == '\t') printf("\\t");
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar(c);
    }
    putchar('"');
}

static int online_check_print(int json, int *found, char *err_out, size_t errsz)
{
    OnlineFeed f;
    char feed_url[2048] = "";
    char current[64];
    system_current_version(current, sizeof(current));
    if (online_feed_load(&f, feed_url, sizeof(feed_url), err_out, errsz) != 0)
        return -1;
    for (int i = 0; i < f.count; i++) {
        OnlineAsset *a = &f.assets[i];
        int disabled = !strcmp(a->mode, "image") && !image_update_enabled();
        int up_to_date = current[0] && version_cmp(a->version, current) <= 0;
        if (json) {
            if (up_to_date) {
                printf("{\"path\":");
                json_escape_print(a->url);
                printf(",\"valid\":false,\"online\":true,\"mode\":");
                json_escape_print(a->mode);
                printf(",\"version\":");
                json_escape_print(a->version);
                printf(",\"current_version\":");
                json_escape_print(current);
                printf(",\"error\":\"已是最新版本\",\"up_to_date\":true,\"url\":");
                json_escape_print(a->url);
                printf(",\"feed\":");
                json_escape_print(feed_url);
                printf("}\n");
            } else if (disabled) {
                printf("{\"path\":");
                json_escape_print(a->url);
                printf(",\"valid\":false,\"online\":true,\"mode\":\"image\",\"version\":");
                json_escape_print(a->version);
                printf(",\"error\":\"整卡更新暂未开放\",\"disabled\":true,\"url\":");
                json_escape_print(a->url);
                printf(",\"feed\":");
                json_escape_print(feed_url);
                printf("}\n");
            } else {
                printf("{\"path\":");
                json_escape_print(a->url);
                printf(",\"valid\":true,\"online\":true,\"mode\":");
                json_escape_print(a->mode);
                printf(",\"version\":");
                json_escape_print(a->version);
                printf(",\"layout\":%lld,\"has_script\":false,\"script\":\"\",\"requires_usb\":%s,\"url\":",
                       a->layout, !strcmp(a->mode, "image") ? "true" : "false");
                json_escape_print(a->url);
                printf(",\"sha256\":");
                json_escape_print(a->sha);
                printf(",\"size\":%lld", a->size);
                if (a->notes[0]) { printf(",\"notes\":"); json_escape_print(a->notes); }
                printf("}\n");
            }
        } else {
            printf("%s: [online] mode=%s version=%s layout=%lld%s%s\n",
                   a->url, a->mode, a->version, a->layout,
                   up_to_date ? " [up-to-date: 已是最新版本]" :
                   (disabled ? " [disabled: 整卡更新暂未开放]" : ""),
                   a->notes[0] ? a->notes : "");
        }
        if (!disabled && !up_to_date) (*found)++;
    }
    return 0;
}

/* 从 /etc/os-release（或 /usr/lib/os-release）读取系统版本。
 * ArmDeck build-rootfs 会把版本写入 ARMDECK_VERSION/VERSION_ID；
 * 回退兼容没有该字段的旧 rootfs。 */
static void system_current_version(char *out, size_t cap)
{
    static const char *paths[] = {"/etc/os-release", "/usr/lib/os-release", NULL};
    out[0] = 0;
    for (int i = 0; paths[i]; i++) {
        char *buf = NULL;
        size_t len = 0;
        if (read_file_alloc(paths[i], &buf, &len, 65536) != 0) continue;
        char *p = buf;
        while (p && *p) {
            char *e = strchr(p, '\n');
            if (e) *e = 0;
            if (!strncmp(p, "ARMDECK_VERSION=", 16) || !strncmp(p, "VERSION_ID=", 11)) {
                const char *v = strchr(p, '=');
                if (v) {
                    v++;
                    while (*v == '"' || *v == '\'') v++;
                    char tmp[128];
                    snprintf(tmp, sizeof(tmp), "%s", v);
                    char *q = tmp + strlen(tmp);
                    while (q > tmp && (q[-1] == '"' || q[-1] == '\'' || q[-1] == '\r' || q[-1] == ' '))
                        *--q = 0;
                    if (tmp[0]) {
                        snprintf(out, cap, "%s", tmp);
                        free(buf);
                        return;
                    }
                }
            }
            if (!e) break;
            p = e + 1;
        }
        free(buf);
    }
}

static int cmd_status(int json)
{
    Ctx c;
    ctx_init(&c);
    ensure_esp(&c, 0);
    char slot[16] = "A", prev[16] = "", pending[8] = "0", tries[16] = "0";
    if (c.esp_mnt[0]) {
        if (state_read(&c, "slot", slot, sizeof(slot)) < 0) snprintf(slot, sizeof(slot), "A");
        if (state_read(&c, "prev_slot", prev, sizeof(prev)) < 0) prev[0] = 0;
        if (state_read(&c, "pending", pending, sizeof(pending)) < 0) snprintf(pending, sizeof(pending), "0");
        if (state_read(&c, "tries", tries, sizeof(tries)) < 0) snprintf(tries, sizeof(tries), "0");
    }
    char reqp[PATH_MAX] = "";
    if (c.esp_mnt[0]) snprintf(reqp, sizeof(reqp), "%s/armdeck-state/update-request.json", c.esp_mnt);
    int req = reqp[0] && access(reqp, R_OK) == 0;
    char mode[32] = "none", version[64] = "", source[PATH_MAX] = "";
    if (req) {
        char *buf = NULL; size_t len = 0;
        if (read_file_alloc(reqp, &buf, &len, 65536) == 0) {
            jtok tok[512]; int nt = jparse(buf, (int)len, tok, 512);
            if (nt > 0 && tok[0].type == JT_OBJECT) {
                jget_str(buf, tok, nt, 0, "mode", mode, sizeof(mode));
                jget_str(buf, tok, nt, 0, "version", version, sizeof(version));
                jget_str(buf, tok, nt, 0, "source_dir", source, sizeof(source));
                if (!source[0]) jget_str(buf, tok, nt, 0, "source_name", source, sizeof(source));
            }
            free(buf);
        }
    }
    /* 在线状态由 /run/armdeck-update/status.json 提供；
     * 存在 update-request 时优先显示 pending 状态。 */
    char st_state[32] = "idle", st_mode[32] = "none", st_version[64] = "";
    char st_msg[256] = "", st_err[256] = "", st_src[PATH_MAX] = "";
    long long st_prog = 0;
    int st_reboot = 0, st_rec = 0;
    if (!req) {
        char *sb = NULL; size_t sl = 0;
        if (read_file_alloc(STATUS_JSON, &sb, &sl, 65536) == 0) {
            jtok st[256]; int snt = jparse(sb, (int)sl, st, 256);
            if (snt > 0 && st[0].type == JT_OBJECT) {
                jget_str(sb, st, snt, 0, "state", st_state, sizeof(st_state));
                jget_str(sb, st, snt, 0, "mode", st_mode, sizeof(st_mode));
                jget_str(sb, st, snt, 0, "version", st_version, sizeof(st_version));
                jget_str(sb, st, snt, 0, "message", st_msg, sizeof(st_msg));
                jget_str(sb, st, snt, 0, "error", st_err, sizeof(st_err));
                jget_str(sb, st, snt, 0, "source", st_src, sizeof(st_src));
                jget_int(sb, st, snt, 0, "progress", &st_prog);
                st_reboot = jget_bool(sb, st, snt, 0, "reboot_required");
                st_rec = jget_bool(sb, st, snt, 0, "requires_recovery");
            }
            free(sb);
        }
    }
    const char *out_state = req ? "update_pending" : st_state;
    const char *out_mode = req ? mode : st_mode;
    const char *out_version = req ? version : st_version;
    const char *out_source = req ? source : st_src;
    int out_progress = req ? 0 : (int)st_prog;
    int out_reboot = req ? 1 : st_reboot;
    int out_rec = req ? 1 : st_rec;
    char current_version[64] = "";
    system_current_version(current_version, sizeof(current_version));
    if (json) {
        printf("{\"schema\":1,\"state\":");
        json_escape_print(out_state);
        printf(",\"mode\":");
        json_escape_print(out_mode[0] ? out_mode : "none");
        printf(",\"version\":");
        json_escape_print(out_version);
        printf(",\"current_version\":");
        json_escape_print(current_version);
        printf(",\"slot\":");
        json_escape_print(slot);
        printf(",\"prev_slot\":");
        json_escape_print(prev[0] ? prev : "");
        printf(",\"pending\":%s,\"tries\":%s,\"reboot_required\":%s,\"requires_recovery\":%s,",
               !strcmp(pending, "1") ? "true" : "false", tries,
               out_reboot ? "true" : "false", out_rec ? "true" : "false");
        printf("\"progress\":%d,\"message\":", out_progress);
        json_escape_print(req ? "" : st_msg);
        printf(",\"error\":");
        if (!req && st_err[0]) json_escape_print(st_err);
        else printf("null");
        printf(",\"source\":");
        json_escape_print(out_source);
        printf(",\"staged\":%s}\n", req ? "true" : "false");
    } else {
        printf("slot=%s prev_slot=%s pending=%s tries=%s update_request=%s mode=%s version=%s state=%s progress=%d\n",
               slot, prev[0] ? prev : "none", pending, tries, req ? "yes" : "no",
               out_mode, out_version, out_state, out_progress);
    }
    release_esp(&c);
    return 0;
}

static int inspect_print_one(const char *path, int json, int for_check)
{
    Bundle b; Manifest m; char err[256] = "";
    if (inspect_bundle(path, &b, &m, err, sizeof(err)) != 0) {
        if (json) {
            printf("{\"path\":"); json_escape_print(path);
            printf(",\"valid\":false,\"error\":"); json_escape_print(err);
            printf("}\n");
        } else {
            printf("%s: INVALID: %s\n", path, err);
        }
        return -1;
    }
    int image_disabled = !strcmp(m.mode, "image") && !image_update_enabled();
    if (for_check && image_disabled) {
        if (json) {
            printf("{\"path\":"); json_escape_print(path);
            printf(",\"valid\":false,\"mode\":\"image\",\"version\":");
            json_escape_print(m.version);
            printf(",\"error\":\"整卡更新暂未开放\",\"disabled\":true}\n");
        } else {
            printf("%s: DISABLED: 整卡更新暂未开放\n", path);
        }
        return -1;
    }
    if (json) {
        printf("{\"path\":"); json_escape_print(path);
        printf(",\"valid\":true,\"mode\":"); json_escape_print(m.mode);
        printf(",\"version\":"); json_escape_print(m.version);
        printf(",\"layout\":%lld,\"has_script\":%s,\"script\":",
               m.layout, m.has_script ? "true" : "false");
        json_escape_print(m.has_script ? m.script_path : "");
        printf(",\"requires_usb\":%s",
               !strcmp(m.mode, "image") ? "true" : "false");
        if (image_disabled) printf(",\"enabled\":false,\"disabled_reason\":\"整卡更新暂未开放\"");
        printf("}\n");
    } else {
        printf("%s: mode=%s version=%s layout=%lld script=%s%s\n",
               path, m.mode, m.version, m.layout,
               m.has_script ? m.script_path : "(default)",
               image_disabled ? " [disabled: 整卡更新暂未开放]" : "");
    }
    return 0;
}

static int cmd_check(const char *source, int json)
{
    glob_t g;
    memset(&g, 0, sizeof(g));
    int only_online = source && (!strcmp(source, "online") || !strcmp(source, "remote"));
    int want_online = only_online || !source || !strcmp(source, "auto");
    if (source && strcmp(source, "auto") != 0 && !only_online) {
        inspect_print_one(source, json, 1);
        return 0;
    }
    int found = 0;
    if (!only_online) {
        const char *patterns[] = {
            "/home/*/armdeckupd/*.tar",
            "/home/*/armdeckupd/*.tar.zst",
            "/home/*/armdeckupd/armdeck-update",
            "/home/*/armdeckupd",
            "/run/media/*/*/*.tar",
            "/run/media/*/*/armdeck-update",
            "/mnt/usb/*.tar",
            "/mnt/usb/armdeck-update",
            NULL
        };
        for (int i = 0; patterns[i]; i++) {
            if (glob(patterns[i], 0, NULL, &g) != 0) continue;
            for (size_t k = 0; k < g.gl_pathc; k++) {
                const char *p = g.gl_pathv[k];
                struct stat st;
                if (stat(p, &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    char mp[PATH_MAX];
                    snprintf(mp, sizeof(mp), "%s/manifest.json", p);
                    if (access(mp, R_OK) != 0) {
                        snprintf(mp, sizeof(mp), "%s/armdeck-update/manifest.json", p);
                        if (access(mp, R_OK) != 0) continue;
                    }
                }
                if (inspect_print_one(p, json, 1) == 0) found++;
            }
            globfree(&g);
        }
    }
    if (want_online) {
        int ofound = 0;
        char oerr[256] = "";
        if (online_check_print(json, &ofound, oerr, sizeof(oerr)) == 0) {
            found += ofound;
        } else {
            char feed_url[2048] = "";
            online_feed_url(feed_url, sizeof(feed_url));
            if (json && (!found || only_online)) {
                printf("{\"path\":");
                json_escape_print(feed_url);
                printf(",\"valid\":false,\"online\":true,\"error\":");
                json_escape_print(oerr);
                printf("}\n");
            } else if (!json) {
                fprintf(stderr, "online check failed: %s\n", oerr);
            }
        }
    }
    if (!found && !json) printf("no update bundle found\n");
    return found ? 0 : 3;
}

static int cmd_inspect(const char *path, int json)
{
    return inspect_print_one(path, json, 0) == 0 ? 0 : 4;
}

static int write_request_json(Ctx *c, const char *mode, const char *version,
                              const char *target_slot, const char *source_dir,
                              const char *manifest_sha, const char *source_name,
                              const char *image_sha, long long image_size,
                              long long image_uncompressed)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/armdeck-state/update-request.json", c->esp_mnt);
    char buf[4096];
    snprintf(buf, sizeof(buf),
             "{\n  \"schema\": 1,\n  \"mode\": \"%s\",\n  \"version\": \"%s\",\n"
             "  \"target_slot\": \"%s\",\n  \"source_dir\": \"%s\",\n"
             "  \"source_name\": \"%s\",\n  \"manifest_sha256\": \"%s\",\n"
             "  \"image_sha256\": \"%s\",\n  \"image_size\": %lld,\n"
             "  \"uncompressed_size\": %lld\n}\n",
             mode, version, target_slot, source_dir ? source_dir : "",
             source_name ? source_name : "", manifest_sha ? manifest_sha : "",
             image_sha ? image_sha : "", image_size, image_uncompressed);
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (write_atomic_text(tmp, buf) < 0) return -1;
    if (rename(tmp, path) < 0) return -1;
    char bak[PATH_MAX];
    snprintf(bak, sizeof(bak), "%s.bak", path);
    snprintf(tmp, sizeof(tmp), "%s.tmp", bak);
    write_atomic_text(tmp, buf);
    rename(tmp, bak);
    return 0;
}

static int cmd_install(const char *input, int json, int online_flag,
                       const char *want_mode, const char *want_version)
{
    char downloaded[PATH_MAX] = "";
    const char *binput = input;
    int is_url = input && (!strncmp(input, "https://", 8) ||
                           !strncmp(input, "http://", 7) ||
                           !strncmp(input, "file://", 7));
    if (online_flag || is_url) {
        OnlineFeed feed;
        OnlineAsset asset;
        char ferr[256] = "";
        char feed_url[2048] = "";
        if (online_feed_load(&feed, feed_url, sizeof(feed_url), ferr, sizeof(ferr)) != 0) {
            status_set("error", "none", "", 0, "获取在线更新失败", ferr, feed_url, 0, 1);
            if (json) {
                printf("{\"ok\":false,\"error\":");
                json_escape_print(ferr);
                printf(",\"code\":9}\n");
            } else fprintf(stderr, "error: %s\n", ferr);
            return 9;
        }
        if (online_select_asset(&feed, is_url ? input : NULL, want_mode,
                                want_version, &asset) != 0) {
            if (json) printf("{\"ok\":false,\"error\":\"未找到匹配的在线更新\",\"code\":3}\n");
            else fprintf(stderr, "error: no matching online update\n");
            return 3;
        }
        if (!strcmp(asset.mode, "image") && !image_update_enabled()) {
            if (json) printf("{\"ok\":false,\"error\":\"整卡更新暂未开放\",\"code\":7,\"disabled\":true}\n");
            else fprintf(stderr, "error: whole-card update is disabled in this build\n");
            return 7;
        }
        int drc = online_download_asset(&asset, downloaded, sizeof(downloaded),
                                        ferr, sizeof(ferr));
        if (drc != 0) {
            status_set("error", asset.mode, asset.version, 0,
                       "下载或校验更新包失败", ferr, asset.url, 0, 1);
            if (json) {
                printf("{\"ok\":false,\"error\":");
                json_escape_print(ferr);
                printf(",\"code\":%d}\n", drc == -2 ? 7 : 9);
            } else fprintf(stderr, "error: %s\n", ferr);
            return drc == -2 ? 7 : 9;
        }
        binput = downloaded;
    }
    Bundle b; Manifest m; char err[256] = "";
    if (inspect_bundle(binput, &b, &m, err, sizeof(err)) != 0) {
        if (downloaded[0]) unlink(downloaded);
        status_set("error", "none", "", 0, "更新包无效", err, binput, 0, 0);
        if (json) { printf("{\"ok\":false,\"error\":"); json_escape_print(err); printf("}\n"); }
        else fprintf(stderr, "error: %s\n", err);
        return 4;
    }
    if (!strcmp(m.mode, "image") && !image_update_enabled()) {
        if (downloaded[0]) unlink(downloaded);
        if (json) printf("{\"ok\":false,\"error\":\"整卡更新暂未开放\",\"code\":7,\"disabled\":true}\n");
        else fprintf(stderr, "error: whole-card update is disabled in this build\n");
        return 7;
    }
    Ctx c;
    ctx_init(&c);
    if (ensure_esp(&c, 1) < 0) {
        status_set("error", m.mode, m.version, 0, "挂载 ESP 失败", "mount ESP failed", binput, 0, 0);
        if (json) { printf("{\"ok\":false,\"error\":\"mount ESP failed\",\"code\":9}\n"); }
        else fprintf(stderr, "error: mount ESP failed\n");
        return 9;
    }
    char msha[65] = "";
    if (!strcmp(b.kind, "dir")) {
        char mp[PATH_MAX];
        snprintf(mp, sizeof(mp), "%s/manifest.json", b.dir);
        sha256_file(mp, msha);
    } else {
        int fd = open(b.path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char *mb = NULL; size_t ml = 0;
            if (tar_read_member_buf(fd, b.tar_manifest, &mb, &ml) == 0) {
                sha256_ctx sc; sha256_init(&sc); sha256_update(&sc, mb, ml); sha256_final(&sc, msha); free(mb);
            }
            close(fd);
        }
    }

    if (!strcmp(m.mode, "esp")) {
        char work[PATH_MAX], updir[PATH_MAX];
        snprintf(work, sizeof(work), "%s/work-%ld", RUN_BASE, (long)getpid());
        rm_rf(work);
        status_set("staging", "esp", m.version, 70, "正在准备启动文件更新", NULL,
                   binput, 1, 0);
        progress_set("running", "ESP 热更新", "解包更新包", 2, "");
        if (extract_bundle_to(&b, work, "ESP 热更新") < 0) {
            status_set("error", "esp", m.version, 0, "解包更新包失败", NULL, binput, 1, 0);
            release_esp(&c);
            return 4;
        }
        if (bundle_dir_after_extract(work, updir, sizeof(updir)) < 0) {
            if (!strcmp(b.kind, "dir")) snprintf(updir, sizeof(updir), "%s", b.dir);
            else {
                rm_rf(work);
                status_set("error", "esp", m.version, 0, "更新包结构错误", NULL, binput, 1, 0);
                release_esp(&c);
                return 4;
            }
        }
        /* 如果目录形态上层是 work/armdeck-update，则 updir 已是它 */
        setenv("ARMDECK_UPDATE_DIR", updir, 1);
        setenv("ARMDECK_UPDATE_MODE", "esp", 1);
        setenv("ARMDECK_UPDATE_STAGE", "online", 1);
        setenv("ARMDECK_UPDATE_VERSION", m.version, 1);
        setenv("ARMDECK_ESP_MNT", c.esp_mnt, 1);
        setenv("ARMDECK_STATE_DIR", c.state_dir, 1);
        char self[PATH_MAX];
        ssize_t sl = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (sl > 0) { self[sl] = 0; setenv("ARMDECK_HELPER", self, 1); }
        else setenv("ARMDECK_HELPER", "/usr/bin/armdeck-update", 1);
        setenv("ARMDECK_PROGRESS_FILE", g_progress_file, 1);
        setenv("ARMDECK_RESULT_FILE", g_result_file, 1);
        char mp[PATH_MAX];
        snprintf(mp, sizeof(mp), "%s/manifest.json", updir);
        int rc = apply_manifest(mp, NULL);
        int reboot = 0;
        {
            char *rb = NULL; size_t rl = 0;
            if (read_file_alloc(g_result_file, &rb, &rl, 8192) == 0) {
                if (strstr(rb, "reboot=1")) reboot = 1;
                free(rb);
            }
        }
        rm_rf(work);
        unlink(g_result_file);
        if (rc == 0)
            status_set("idle", "esp", m.version, 100,
                       reboot ? "更新完成，需要重启" : "更新完成", NULL,
                       binput, reboot, 0);
        else
            status_set("error", "esp", m.version, 0, "启动文件更新失败", NULL,
                       binput, reboot, 0);
        if (downloaded[0]) unlink(downloaded);
        if (json) {
            printf("{\"ok\":%s,\"mode\":\"esp\",\"version\":", rc == 0 ? "true" : "false");
            json_escape_print(m.version);
            printf(",\"reboot_required\":%s,\"requires_recovery\":false}\n", reboot ? "true" : "false");
        } else {
            printf("ESP update %s, reboot_required=%d\n", rc == 0 ? "ok" : "failed", reboot);
        }
        release_esp(&c);
        return rc == 0 ? 0 : 9;
    }

    if (!strcmp(m.mode, "armdecksys")) {
        if (ensure_data_top(&c, 1) < 0) {
            status_set("error", "armdecksys", m.version, 0, "挂载 ARMDECK 失败", NULL,
                       binput, 1, 1);
            release_esp(&c);
            return 9;
        }
        char stage[PATH_MAX], updir[PATH_MAX];
        snprintf(stage, sizeof(stage), "%s/armdeck-update/stage/%s-%ld", c.data_top, m.version[0] ? m.version : "update", (long)time(NULL));
        mkdir_p(stage, 0755);
        status_set("staging", "armdecksys", m.version, 70, "解包更新包到 ARMDECK", NULL,
                   binput, 1, 1);
        progress_set("running", "准备系统更新", "解包更新包到 ARMDECK", 2, "");
        if (extract_bundle_to(&b, stage, "准备系统更新") < 0) {
            status_set("error", "armdecksys", m.version, 0, "解包更新包失败", NULL, binput, 1, 1);
            release_data(&c); release_esp(&c); return 4;
        }
        if (bundle_dir_after_extract(stage, updir, sizeof(updir)) < 0) {
            status_set("error", "armdecksys", m.version, 0, "更新包结构错误", NULL, binput, 1, 1);
            release_data(&c); release_esp(&c); return 4;
        }
        if (!m.has_system) {
            status_set("error", "armdecksys", m.version, 0, "manifest 缺少 system 组件", NULL, binput, 1, 1);
            release_data(&c); release_esp(&c); return 4;
        }
        char slot[8] = "A";
        state_read(&c, "slot", slot, sizeof(slot));
        char target[8];
        snprintf(target, sizeof(target), "%s", !strcmp(slot, "A") ? "B" : "A");
        const char *rel = updir;
        if (!strncmp(updir, c.data_top, strlen(c.data_top))) {
            rel = updir + strlen(c.data_top);
            while (*rel == '/') rel++;
        } else rel = updir;
        write_request_json(&c, "armdecksys", m.version, target, rel, msha, "", "", 0, 0);
        status_set("staged", "armdecksys", m.version, 100,
                   "已暂存，重启进入 Recovery 更新", NULL, binput, 1, 1);
        if (downloaded[0]) unlink(downloaded);
        if (json) {
            printf("{\"ok\":true,\"mode\":\"armdecksys\",\"version\":");
            json_escape_print(m.version);
            printf(",\"reboot_required\":true,\"requires_recovery\":true,\"target_slot\":");
            json_escape_print(target);
            printf("}\n");
        } else printf("staged armdecksys update; reboot into Recovery to apply\n");
        release_data(&c);
        release_esp(&c);
        return 0;
    }

    if (!strcmp(m.mode, "image")) {
        if (!image_update_enabled()) {
            if (downloaded[0]) unlink(downloaded);
            if (json) printf("{\"ok\":false,\"error\":\"整卡更新暂未开放\",\"code\":7,\"disabled\":true}\n");
            else fprintf(stderr, "error: whole-card update is disabled in this build\n");
            release_esp(&c);
            return 7;
        }
        if (!source_is_usb(input)) {
            if (json) printf("{\"ok\":false,\"error\":\"整卡更新包必须放在 USB 存储设备上\",\"code\":7}\n");
            else fprintf(stderr, "error: whole-card bundle must be on USB\n");
            release_esp(&c);
            return 7;
        }
        if (!m.has_image) { release_esp(&c); return 4; }
        const char *sname = input;
        long long isz = m.image_size;
        write_request_json(&c, "image", m.version, "", "", msha, sname, m.image_sha, isz,
                           m.image_uncompressed);
        if (json) {
            printf("{\"ok\":true,\"mode\":\"image\",\"version\":");
            json_escape_print(m.version);
            printf(",\"reboot_required\":true,\"requires_recovery\":true}\n");
        } else printf("staged whole-card image request; reboot into Recovery with USB attached\n");
        release_esp(&c);
        return 0;
    }
    release_esp(&c);
    return 4;
}

static int cmd_commit(int json)
{
    Ctx c;
    ctx_init(&c);
    if (ensure_esp(&c, 1) < 0) return 9;
    state_write_one(&c, "pending", "0");
    state_write_one(&c, "tries", "0");
    char req[PATH_MAX];
    snprintf(req, sizeof(req), "%s/armdeck-state/update-request.json", c.esp_mnt);
    unlink(req);
    char bak[PATH_MAX];
    snprintf(bak, sizeof(bak), "%s.bak", req);
    unlink(bak);
    if (ensure_data_top(&c, 1) == 0) {
        char stage[PATH_MAX];
        snprintf(stage, sizeof(stage), "%s/armdeck-update/stage", c.data_top);
        rm_rf(stage);
        release_data(&c);
    }
    status_clear();
    release_esp(&c);
    if (json) printf("{\"ok\":true}\n");
    else printf("committed\n");
    return 0;
}

static int cmd_cancel(int json)
{
    Ctx c;
    ctx_init(&c);
    if (ensure_esp(&c, 1) < 0) return 9;
    char req[PATH_MAX], bak[PATH_MAX];
    snprintf(req, sizeof(req), "%s/armdeck-state/update-request.json", c.esp_mnt);
    unlink(req);
    snprintf(bak, sizeof(bak), "%s.bak", req);
    unlink(bak);
    status_clear();
    release_esp(&c);
    if (json) printf("{\"ok\":true}\n");
    else printf("cancelled\n");
    return 0;
}

static int cmd_reboot(int json)
{
    (void)json;
    sync();
    /* 在线系统用 systemctl reboot，走 orderly shutdown；裸 reboot(2) 在
     * Odin3/QCOM 上可能卡住 ABL/PMIC/USB。initramfs 无 systemctl 时再回退。
     * Use systemctl reboot for orderly shutdown; fall back only in initramfs. */
    if (access("/usr/bin/systemctl", X_OK) == 0) {
        execl("/usr/bin/systemctl", "systemctl", "reboot", NULL);
    }
    if (access("/bin/systemctl", X_OK) == 0) {
        execl("/bin/systemctl", "systemctl", "reboot", NULL);
    }
    if (access("/bin/armdeck-reboot-syscall", X_OK) == 0) {
        pid_t p = fork();
        if (p == 0) { execl("/bin/armdeck-reboot-syscall", "armdeck-reboot-syscall", "reboot", NULL); _exit(127); }
        if (p > 0) waitpid(p, NULL, 0);
    }
    reboot(RB_AUTOBOOT);
    return 0;
}

/* ---------------- helper ---------------- */
static int helper_main(int argc, char **argv)
{
    if (argc < 2) return 2;
    const char *sub = argv[1];
    if (!strcmp(sub, "progress")) {
        const char *title = argc > 2 ? argv[2] : "正在更新";
        const char *phase = argc > 3 ? argv[3] : "";
        int pct = argc > 4 ? atoi(argv[4]) : 0;
        const char *detail = argc > 5 ? argv[5] : "";
        progress_set("running", title, phase, pct, detail);
        return 0;
    }
    if (!strcmp(sub, "result")) {
        const char *status = argc > 2 ? argv[2] : "ok";
        int reboot = argc > 3 ? atoi(argv[3]) : 0;
        const char *slot = argc > 4 ? argv[4] : "";
        const char *msg = argc > 5 ? argv[5] : "";
        result_set(status, reboot, slot, msg, "");
        return 0;
    }
    if (!strcmp(sub, "verify-file")) {
        if (argc < 4) return 2;
        char got[65];
        if (sha256_file(argv[2], got) < 0) return 1;
        return strcmp(got, argv[3]) == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "verify-squashfs")) {
        if (argc < 3) return 2;
        int fd = open(argv[2], O_RDONLY | O_CLOEXEC);
        char magic[4];
        int ok = (fd >= 0 && read(fd, magic, 4) == 4 && !memcmp(magic, "hsqs", 4));
        if (fd >= 0) close(fd);
        return ok ? 0 : 1;
    }
    if (!strcmp(sub, "state-get")) {
        if (argc < 3) return 2;
        Ctx c; ctx_init(&c);
        if (ensure_esp(&c, 0) < 0) return 1;
        char v[256];
        int rc = state_read(&c, argv[2], v, sizeof(v));
        release_esp(&c);
        if (rc < 0) return 1;
        printf("%s\n", v);
        return 0;
    }
    if (!strcmp(sub, "state-set")) {
        if (argc < 4) return 2;
        Ctx c; ctx_init(&c);
        if (ensure_esp(&c, 1) < 0) return 1;
        int rc = state_write_one(&c, argv[2], argv[3]);
        release_esp(&c);
        return rc == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "request-get")) {
        if (argc < 3) return 2;
        Ctx c; ctx_init(&c);
        if (ensure_esp(&c, 0) < 0) return 1;
        char rp[PATH_MAX];
        snprintf(rp, sizeof(rp), "%s/armdeck-state/update-request.json", c.esp_mnt);
        char *buf = NULL; size_t len = 0;
        if (read_file_alloc(rp, &buf, &len, 65536) != 0) { release_esp(&c); return 1; }
        jtok tok[512];
        int nt = jparse(buf, (int)len, tok, 512);
        char out[512] = "";
        if (nt > 0 && tok[0].type == JT_OBJECT) {
            int t = jfind(buf, tok, nt, 0, argv[2]);
            if (t >= 0) {
                if (tok[t].type == JT_STRING) jtok_copy(buf, &tok[t], out, sizeof(out));
                else if (tok[t].type == JT_PRIMITIVE) jtok_copy(buf, &tok[t], out, sizeof(out));
            }
        }
        free(buf);
        release_esp(&c);
        printf("%s\n", out);
        return out[0] ? 0 : 1;
    }
    if (!strcmp(sub, "copy-progress")) {
        if (argc < 4) return 2;
        const char *src = argv[2], *dst = argv[3];
        int pct0 = argc > 4 ? atoi(argv[4]) : 0;
        int pct1 = argc > 5 ? atoi(argv[5]) : 100;
        const char *title = argc > 6 ? argv[6] : "正在复制";
        const char *phase = argc > 7 ? argv[7] : "";
        int in = open(src, O_RDONLY | O_CLOEXEC);
        if (in < 0) return 1;
        struct stat st; fstat(in, &st);
        int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out < 0) { close(in); return 1; }
        char buf[1 << 20]; ssize_t n; long long done = 0; int lastpct = -1;
        while ((n = read(in, buf, sizeof(buf))) > 0) {
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(out, buf + off, (size_t)(n - off));
                if (w <= 0) { close(in); close(out); return 1; }
                off += w;
            }
            done += n;
            int pct = pct0 + (int)((long double)(pct1 - pct0) * (long double)done / (long double)(st.st_size ? st.st_size : 1));
            if (pct != lastpct) {
                char d[128]; snprintf(d, sizeof(d), "%.1f / %.1f MB", (double)done/1048576.0, (double)st.st_size/1048576.0);
                progress_set("running", title, phase, pct, d);
                lastpct = pct;
            }
        }
        fsync(out); close(out); close(in);
        return 0;
    }
    if (!strcmp(sub, "tar-cat")) {
        if (argc < 4) return 2;
        int fd = open(argv[2], O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 1;
        off_t off; unsigned long long size;
        if (tar_find_member(fd, argv[3], &off, &size) <= 0) { close(fd); return 1; }
        unsigned char buf[1 << 20];
        unsigned long long done = 0;
        while (done < size) {
            size_t want = sizeof(buf);
            if ((unsigned long long)want > size - done) want = (size_t)(size - done);
            if (read_full_at(fd, off + (off_t)done, buf, want) < 0) { close(fd); return 1; }
            size_t woff = 0;
            while (woff < want) {
                ssize_t w = write(1, buf + woff, want - woff);
                if (w <= 0) { close(fd); return 1; }
                woff += (size_t)w;
            }
            done += want;
        }
        close(fd);
        return 0;
    }
    if (!strcmp(sub, "tar-extract") || !strcmp(sub, "extract-script")) {
        if (argc < 4) return 2;
        int fd = open(argv[2], O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 1;
        int rc;
        if (!strcmp(sub, "tar-extract")) rc = tar_extract_all(fd, argv[3], "解包更新包", 0, 100);
        else rc = tar_extract_selected(fd, argv[3]);
        close(fd);
        return rc == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "btrfs-create-subvol")) {
        if (argc < 3) return 2;
        return btrfs_create_subvol(argv[2]) == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "btrfs-subvol-set-ro")) {
        if (argc < 4) return 2;
        return btrfs_set_subvol_ro(argv[2], atoi(argv[3]) ? 1 : 0) == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "reboot")) return cmd_reboot(0);
    return 2;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: armdeck-update status [--json]\n"
            "       armdeck-update check [--source PATH|auto|online] [--json]\n"
            "       armdeck-update inspect PATH [--json]\n"
            "       armdeck-update install PATH|URL [--online] [--mode M] [--version V] [--json]\n"
            "       armdeck-update apply MANIFEST\n"
            "       armdeck-update commit [--json]\n"
            "       armdeck-update cancel [--json]\n"
            "       armdeck-update reboot [--json]\n"
            "       armdeck-update helper <subcommand> ...\n");
}

int main(int argc, char **argv)
{
    init_progress_paths();
    if (argc < 2) { usage(); return 2; }
    const char *cmd = argv[1];
    int json = 0;
    int online = 0;
    const char *arg = NULL;
    const char *want_mode = NULL;
    const char *want_version = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) json = 1;
        else if (!strcmp(argv[i], "--online")) online = 1;
        else if (!strcmp(argv[i], "--source") && i + 1 < argc) arg = argv[++i];
        else if (!strcmp(argv[i], "--mode") && i + 1 < argc) want_mode = argv[++i];
        else if (!strcmp(argv[i], "--version") && i + 1 < argc) want_version = argv[++i];
        else if (!strcmp(argv[i], "--help")) { usage(); return 0; }
        else if (!arg) arg = argv[i];
    }
    if (!strcmp(cmd, "helper")) return helper_main(argc - 1, argv + 1);
    if (!strcmp(cmd, "status")) return cmd_status(json);
    if (!strcmp(cmd, "check")) {
        if (online && !arg) arg = "online";
        return cmd_check(arg ? arg : "auto", json);
    }
    if (!strcmp(cmd, "inspect")) return arg ? cmd_inspect(arg, json) : 2;
    if (!strcmp(cmd, "install")) {
        if (!arg && !online) { usage(); return 2; }
        return cmd_install(arg, json, online, want_mode, want_version);
    }
    if (!strcmp(cmd, "apply")) {
        if (!arg) { usage(); return 2; }
        return apply_manifest(arg, NULL) == 0 ? 0 : 9;
    }
    if (!strcmp(cmd, "commit")) return cmd_commit(json);
    if (!strcmp(cmd, "cancel")) return cmd_cancel(json);
    if (!strcmp(cmd, "reboot")) return cmd_reboot(json);
    usage();
    return 2;
}
