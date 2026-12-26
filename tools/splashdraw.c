/*
 * splashdraw - 在 initramfs 里把 ARMDECK 开机画面和启动进度画到 framebuffer。
 *
 * 用法:
 *   splashdraw [--rotate 0|1|2|3] [--line "text"]...
 *
 * 画面尺寸从 framebuffer 推导：raw fb 是竖屏（如 640x960），逻辑画面旋转后
 * 为横屏 W=fh、H=fw（Konkr 960x640，Air Mini 1280x960）。
 * 图片按逻辑尺寸自动挑：
 *   <SPLASH_DIR>/splash-<W>x<H>.raw  精确尺寸（构建时按该比例居中裁剪生成，不变形）
 *   <SPLASH_DIR>/splash.raw          兜底，运行时等比 cover 缩放
 * 字体 <SPLASH_DIR>/font8x16.raw：256 个 8x16 点阵，每字 16 字节，高位在左。
 * SPLASH_DIR 默认 "/"（initramfs 行为不变）；rootfs 里由 data-init 设为
 * /usr/share/armdeck/splash。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

#define MAXW 1920
#define MAXH 1280

static unsigned char img[MAXW * MAXH * 4];
static unsigned char font[4096];
static unsigned char canvas[MAXW * MAXH * 4];
static int W, H;

/* 资产目录：环境变量 SPLASH_DIR，未设置时沿用 initramfs 的根目录。 */
static const char *splash_dir(void)
{
    const char *d = getenv("SPLASH_DIR");
    return (d && *d) ? d : "/";
}

static void splash_path(char *buf, size_t n, const char *name)
{
    const char *d = splash_dir();
    size_t l = strlen(d);
    if (l > 0 && d[l - 1] == '/')
        snprintf(buf, n, "%s%s", d, name);
    else
        snprintf(buf, n, "%s/%s", d, name);
}

static int load_exact(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t need = (size_t)W * H * 4;
    ssize_t n = read(fd, img, need);
    close(fd);
    return (n == (ssize_t)need) ? 0 : -1;
}

/* 等比 cover：放大到铺满 WxH，居中裁剪（不改变长宽比） */
static int load_cover(const char *path, int sw, int sh)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    static unsigned char src[MAXW * MAXH * 4];
    size_t need = (size_t)sw * sh * 4;
    ssize_t n = read(fd, src, need);
    close(fd);
    if (n != (ssize_t)need) return -1;

    double sc = (double)W / sw;
    if ((double)H / sh > sc) sc = (double)H / sh;
    int nw = (int)(sw * sc + 0.5), nh = (int)(sh * sc + 0.5);
    int ox = (nw - W) / 2, oy = (nh - H) / 2;

    for (int y = 0; y < H; y++) {
        int sy = (int)((y + oy) / sc);
        if (sy < 0) sy = 0;
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < W; x++) {
            int sx = (int)((x + ox) / sc);
            if (sx < 0) sx = 0;
            if (sx >= sw) sx = sw - 1;
            memcpy(canvas + ((size_t)y * W + x) * 4,
                   src + ((size_t)sy * sw + sx) * 4, 4);
        }
    }
    return 0;
}

/* 把 8x16 点阵按目标字高采样成 tw x th，用于缩小字号 */
static void draw_glyph(int ch, int x0, int y0, int tw, int th,
                       unsigned char r, unsigned char g, unsigned char b)
{
    if (ch < 0 || ch > 255) return;
    const unsigned char *gdat = font + ch * 16;
    for (int y = 0; y < th; y++) {
        int sy = y * 16 / th;
        unsigned char row = gdat[sy];
        int py = y0 + y;
        if (py < 0 || py >= H) continue;
        for (int x = 0; x < tw; x++) {
            int sx = x * 8 / tw;
            if (!(row & (0x80 >> sx))) continue;
            int px = x0 + x;
            if (px < 0 || px >= W) continue;
            unsigned char *p = canvas + ((size_t)py * W + px) * 4;
            p[0] = b; p[1] = g; p[2] = r;
        }
    }
}

/* 左对齐，带 1px 阴影 */
static void draw_line(const char *s, int x, int y, int tw, int th)
{
    for (int i = 0; s[i]; i++)
        draw_glyph((unsigned char)s[i], x + i * tw + 1, y + 1, tw, th, 0, 0, 0);
    for (int i = 0; s[i]; i++)
        draw_glyph((unsigned char)s[i], x + i * tw, y, tw, th, 0xdf, 0xdf, 0xdf);
}

int main(int argc, char **argv)
{
    int rotate = 1;
    const char *lines[16];
    int nlines = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--rotate") && i + 1 < argc) {
            rotate = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--line") && i + 1 < argc) {
            if (nlines < 16) lines[nlines++] = argv[++i];
        }
    }

    char fpath[512];
    splash_path(fpath, sizeof(fpath), "font8x16.raw");
    int fdf = open(fpath, O_RDONLY);
    if (fdf >= 0) {
        if (read(fdf, font, sizeof(font)) != (ssize_t)sizeof(font))
            memset(font, 0, sizeof(font));
        close(fdf);
    }

    int fb = open("/dev/fb0", O_RDWR);
    if (fb < 0) { perror("open /dev/fb0"); return 1; }

    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    if (ioctl(fb, FBIOGET_VSCREENINFO, &vi) || ioctl(fb, FBIOGET_FSCREENINFO, &fi)) {
        perror("fb ioctl");
        close(fb);
        return 1;
    }
    if (vi.bits_per_pixel != 32) {
        fprintf(stderr, "unsupported bpp %u\n", vi.bits_per_pixel);
        close(fb);
        return 1;
    }

    /* 逻辑画面：raw fb 竖屏旋转后变成横屏 */
    /* rotate=0：横屏面板，逻辑画面 = 物理画面；
     * rotate=1/3：竖屏面板，逻辑画面 = 旋转 90° 后（宽高互换）。 */
    if (rotate == 0) {
        W = vi.xres_virtual;
        H = vi.yres_virtual;
    } else {
        W = vi.yres_virtual;
        H = vi.xres_virtual;
    }
    if (W > MAXW) W = MAXW;
    if (H > MAXH) H = MAXH;

    char path[512], cpath[512];
    snprintf(path, sizeof(path), "splash-%dx%d.raw", W, H);
    splash_path(cpath, sizeof(cpath), path);
    if (load_exact(cpath) != 0) {
        /* 母图 1920x1080：cover 缩放并居中裁剪，适配 4:3 / 3:2 / 16:9 */
        splash_path(cpath, sizeof(cpath), "splash.raw");
        if (load_cover(cpath, 1920, 1080) != 0) {
            fprintf(stderr, "no splash image for %dx%d\n", W, H);
            close(fb);
            return 1;
        }
    } else {
        memcpy(canvas, img, (size_t)W * H * 4);
    }

    /* 字高约为屏幕高度的 1/53（640 高时 12px），约为原来 32px 的三分之一 */
    int th = H * 18 / 640;   /* 按屏幕高度等比：640 -> 18px */
    if (th < 8) th = 8;
    if (th > 40) th = 40;
    int tw = (th + 1) / 2;
    int line_h = th + 5;
    int first_y = H * 68 / 100;
    /* 整块居中，块内各行左对齐（[ OK ] 对齐成一列） */
    int maxlen = 0;
    for (int i = 0; i < nlines; i++) {
        int l = (int)strlen(lines[i]);
        if (l > maxlen) maxlen = l;
    }
    int left_x = (W - maxlen * tw) / 2;
    if (left_x < 0) left_x = 0;
    for (int i = 0; i < nlines; i++)
        draw_line(lines[i], left_x, first_y + i * line_h, tw, th);

    size_t maplen = (size_t)fi.line_length * vi.yres_virtual;
    unsigned char *out = calloc(1, maplen);
    if (!out) { perror("calloc fb"); close(fb); return 1; }

    for (int ly = 0; ly < H; ly++) {
        for (int lx = 0; lx < W; lx++) {
            int fx, fy;
            if (rotate == 0)      { fx = lx; fy = ly; }
            else if (rotate == 3) { fx = ly; fy = (W - 1) - lx; }
            else                  { fx = (H - 1) - ly; fy = lx; }
            if (fx < 0 || fx >= (int)vi.xres_virtual) continue;
            if (fy < 0 || fy >= (int)vi.yres_virtual) continue;
            const unsigned char *s = canvas + ((size_t)ly * W + lx) * 4;
            unsigned char *d = out + (size_t)fy * fi.line_length + fx * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 0xff;
        }
    }

    /*
     * msmdrmfb maps the GEM buffer directly for mmap, bypassing fb_deferred_io.
     * mmap writes do not raise DRM damage, so only part of the framebuffer
     * reaches the panel.  write() goes through msm_fbdev_defio_write() and
     * drm_fb_helper_damage_range(), which flushes the whole area.
     */
    int use_write = 0;
    {
        char name[64] = "";
        int nfd = open("/sys/class/graphics/fb0/name", O_RDONLY);
        if (nfd >= 0) {
            ssize_t n = read(nfd, name, sizeof(name) - 1);
            close(nfd);
            if (n > 0 && strstr(name, "msm"))
                use_write = 1;
        }
    }
    if (use_write) {
        size_t off = 0;
        while (off < maplen) {
            ssize_t wr = pwrite(fb, out + off, maplen - off, (off_t)off);
            if (wr <= 0)
                break;
            off += (size_t)wr;
        }
        if (off == maplen) {
            free(out);
            close(fb);
            return 0;
        }
        fprintf(stderr, "fb write short: %zu/%zu\n", off, maplen);
    }

    unsigned char *fbp = mmap(NULL, maplen, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fb, 0);
    if (fbp == MAP_FAILED) { free(out); perror("mmap fb"); close(fb); return 1; }
    memcpy(fbp, out, maplen);
    munmap(fbp, maplen);
    free(out);
    close(fb);
    return 0;
}
