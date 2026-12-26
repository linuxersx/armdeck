/*
 * armdeck-recovery - ArmDeck initramfs Recovery 的 framebuffer UI 与按键检测。
 * armdeck-recovery - framebuffer UI and key detector for ArmDeck initramfs Recovery.
 *
 * 用法 / Usage:
 *   armdeck-recovery --rotate 0|1|2|3 --spec SPEC --choice CHOICE
 *   armdeck-recovery --check-key SCAN_MS HOLD_MS CODE [CODE...]
 *
 * 设计原则 / Design:
 *   - 不依赖 LVGL/字体库/输入库，只使用 /dev/fb0、recovery-font.raw 和 evdev。
 *     No LVGL/font/input library; only /dev/fb0, recovery-font.raw and evdev.
 *   - 菜单内容由 initramfs 的 init 通过 SPEC 文件提供，UI 只负责显示与选择。
 *     The initramfs init supplies the menu through SPEC; this UI only draws and selects.
 *   - --check-key 用 EVIOCGKEY 查询“当前是否按住”，因此开机前已按住的键也能识别。
 *     --check-key uses EVIOCGKEY to query the held key state, so a key held at boot works.
 *
 * Copyright (c) 2026 ArmDeck
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "armdeck-recovery-font.h"

/* 画布最大尺寸与 splashdraw 保持一致 / Keep canvas limits aligned with splashdraw. */
#define MAXW 2560
#define MAXH 1600
#define MAX_ITEMS 16
#define MAX_STATUS 8
#define MAX_NOTICE 12
#define MAX_FIELD 512
#define MAX_SPEC_LINE 1536
#define MAX_TEXT_LINE 384
#define MAX_INPUT_DEVS 24

typedef struct {
    char id[48];
    char label[256];
    char confirm[512];
    char confirm2[512];
    int red; /* 危险操作用红色字体并要求二次确认 / red label + double confirm */
} Item;

static unsigned char g_canvas[MAXW * MAXH * 4];
/* 抗锯齿字形图集：中英文共用 /recovery-font.raw，每字 48x48 灰度。
 * Antialiased glyph atlas shared by Chinese and English, loaded from /recovery-font.raw. */
static unsigned char g_font[RECOVERY_FONT_COUNT][RECOVERY_FONT_CELL * RECOVERY_FONT_CELL];
static int g_lang; /* 0=中文, 1=English */

static const char *ui_t(const char *zh, const char *en)
{
    return g_lang ? en : zh;
}

static int g_W, g_H;
static int g_rotate;
static int g_fb_fd = -1;
static int g_fb_use_write;
static int g_fb_xres, g_fb_yres;
static unsigned int g_fb_line_length;
static size_t g_fb_maplen;
static unsigned char *g_fb_out;

static char g_title[256] = "ArmDeck Recovery";
static char g_status[MAX_STATUS][384];
static int g_nstatus;
static char g_notice[MAX_NOTICE][384];
static int g_nnotice;
static Item g_items[MAX_ITEMS];
static int g_nitems;
static char g_hint[384] = "D-PAD / VOL  Up Down    A / Enter  Select    B / Esc  Cancel";
static char g_default[48];

static int g_sel;
static int g_top;                /* 菜单滚动首项 / first visible menu row */
static int g_max_rows;           /* 当前分辨率可见菜单行数 / visible menu rows */
static int g_modal;              /* 0=menu, 1=notice, 2=confirm */
static int g_modal_item = -1;
static int g_modal_sel;          /* 0=Cancel, 1=Confirm */
static int g_last_key = -1;
static long long g_last_key_ms;

/* 颜色按帧缓冲实际字节序存放：canvas 中依次为 B,G,R,A。
 * Colors are stored in framebuffer byte order: B,G,R,A in canvas. */

static unsigned int col_rgb(int r, int g, int b)
{
    return ((unsigned int)b) | ((unsigned int)g << 8) |
           ((unsigned int)r << 16) | 0xff000000u;
}

static void put_px(int x, int y, unsigned int c)
{
    if (x < 0 || y < 0 || x >= g_W || y >= g_H)
        return;
    unsigned char *p = g_canvas + ((size_t)y * g_W + x) * 4;
    p[0] = (unsigned char)(c & 0xff);
    p[1] = (unsigned char)((c >> 8) & 0xff);
    p[2] = (unsigned char)((c >> 16) & 0xff);
    p[3] = 0xff;
}

static void fill_rect(int x, int y, int w, int h, unsigned int c)
{
    if (w <= 0 || h <= 0)
        return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > g_W ? g_W : x + w;
    int y1 = y + h > g_H ? g_H : y + h;
    if (x0 >= x1 || y0 >= y1)
        return;
    unsigned char b = (unsigned char)(c & 0xff);
    unsigned char g = (unsigned char)((c >> 8) & 0xff);
    unsigned char r = (unsigned char)((c >> 16) & 0xff);
    for (int yy = y0; yy < y1; yy++) {
        unsigned char *p = g_canvas + ((size_t)yy * g_W + x0) * 4;
        for (int xx = x0; xx < x1; xx++) {
            p[0] = b; p[1] = g; p[2] = r; p[3] = 0xff;
            p += 4;
        }
    }
}

static void put_px_blend(int x, int y, unsigned int c, int alpha);

/* 用有向距离场绘制抗锯齿圆角矩形。
 * Draw antialiased rounded rectangles with a signed distance field. */
static void fill_round_rect(int x, int y, int w, int h, int r, unsigned int c)
{
    if (w <= 0 || h <= 0)
        return;
    int maxr = (w < h ? w : h) / 2;
    if (r > maxr) r = maxr;
    if (r < 0) r = 0;
    double hw = w * 0.5;
    double hh = h * 0.5;
    double rr = (double)r;
    double cx = x + hw;
    double cy = y + hh;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > g_W ? g_W : x + w;
    int y1 = y + h > g_H ? g_H : y + h;
    for (int yy = y0; yy < y1; yy++) {
        double py = (double)yy + 0.5 - cy;
        for (int xx = x0; xx < x1; xx++) {
            double px = (double)xx + 0.5 - cx;
            double qx = fabs(px) - (hw - rr);
            double qy = fabs(py) - (hh - rr);
            double ax = qx > 0.0 ? qx : 0.0;
            double ay = qy > 0.0 ? qy : 0.0;
            double d = sqrt(ax * ax + ay * ay);
            double m = qx > qy ? qx : qy;
            d += (m < 0.0 ? m : 0.0) - rr;
            double a = 0.5 - d;
            if (a <= 0.0)
                continue;
            if (a >= 1.0)
                put_px(xx, yy, c);
            else
                put_px_blend(xx, yy, c, (int)(a * 255.0 + 0.5));
        }
    }
}

static void dim_screen(int alpha)
{
    /* alpha 0..255：覆盖层把原画面压暗，突出模态卡片。
     * alpha 0..255 dims the frame to make the modal card stand out. */
    int keep = 255 - alpha;
    for (int y = 0; y < g_H; y++) {
        unsigned char *p = g_canvas + (size_t)y * g_W * 4;
        for (int x = 0; x < g_W; x++) {
            p[0] = (unsigned char)((p[0] * keep) / 255);
            p[1] = (unsigned char)((p[1] * keep) / 255);
            p[2] = (unsigned char)((p[2] * keep) / 255);
            p += 4;
        }
    }
}

static int font_index(uint32_t cp)
{
    int lo = 0, hi = RECOVERY_FONT_COUNT - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        uint32_t v = g_font_codepoints[mid];
        if (v == cp) return mid;
        if (v < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static uint32_t utf8_next(const char **pp)
{
    const unsigned char *s = (const unsigned char *)*pp;
    uint32_t cp;
    int len;
    if (s[0] < 0x80) {
        *pp += 1;
        return s[0];
    }
    if ((s[0] & 0xe0) == 0xc0 && s[1]) {
        cp = s[0] & 0x1f; len = 2;
    } else if ((s[0] & 0xf0) == 0xe0 && s[1] && s[2]) {
        cp = s[0] & 0x0f; len = 3;
    } else if ((s[0] & 0xf8) == 0xf0 && s[1] && s[2] && s[3]) {
        cp = s[0] & 0x07; len = 4;
    } else {
        *pp += 1;
        return '?';
    }
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xc0) != 0x80) {
            *pp += 1;
            return '?';
        }
        cp = (cp << 6) | (s[i] & 0x3f);
    }
    *pp += len;
    return cp;
}

static int glyph_advance(uint32_t cp, int th)
{
    /* 中文按全角推进；英文按 TTF 源 advance 缩放后加少量字距，避免粘连。
     * CJK uses full-width advance; Latin scales source advance plus light tracking. */
    if (cp >= 0x80)
        return th;
    if (cp == ' ') {
        int sp = (int)(th * 0.30 + 0.5);
        return sp < 3 ? 3 : sp;
    }
    int idx = font_index(cp);
    if (idx < 0)
        return (th * 6 + 9) / 10;
    int adv = ((int)g_font_advance[idx] * th + RECOVERY_FONT_CELL / 2) /
              RECOVERY_FONT_CELL;
    int tracking = (int)(th * 0.08 + 0.5);
    if (tracking < 1) tracking = 1;
    adv += tracking;
    return adv > 1 ? adv : 1;
}

static int load_font(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/recovery-font.raw", dir);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t need = sizeof(g_font);
    size_t got = 0;
    while (got < need) {
        ssize_t r = read(fd, (unsigned char *)g_font + got, need - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != need) {
        memset(g_font, 0, sizeof(g_font));
        return -1;
    }
    return 0;
}

static void put_px_blend(int x, int y, unsigned int c, int alpha)
{
    if (alpha <= 0 || x < 0 || y < 0 || x >= g_W || y >= g_H)
        return;
    if (alpha >= 255) {
        put_px(x, y, c);
        return;
    }
    unsigned char *p = g_canvas + ((size_t)y * g_W + x) * 4;
    int ia = 255 - alpha;
    int cb = (int)(c & 0xff);
    int cg = (int)((c >> 8) & 0xff);
    int cr = (int)((c >> 16) & 0xff);
    p[0] = (unsigned char)((p[0] * ia + cb * alpha) / 255);
    p[1] = (unsigned char)((p[1] * ia + cg * alpha) / 255);
    p[2] = (unsigned char)((p[2] * ia + cr * alpha) / 255);
    p[3] = 0xff;
}

/* 用面积平均滤波缩放 48x48 灰度字模，保证小字号和高分屏都平滑。
 * Area-average the 48x48 grayscale cell so both 1x and 2x text stay smooth. */
static void draw_glyph_cp(uint32_t cp, int x0, int y0, int th, unsigned int c)
{
    int idx = font_index(cp);
    int cell = RECOVERY_FONT_CELL;
    if (idx < 0) {
        for (int i = 0; i < th; i++) {
            put_px_blend(x0 + i, y0, c, 160);
            put_px_blend(x0 + i, y0 + th - 1, c, 160);
            put_px_blend(x0, y0 + i, c, 160);
            put_px_blend(x0 + th - 1, y0 + i, c, 160);
        }
        return;
    }
    const unsigned char *g = g_font[idx];
    double sc = (double)cell / (double)th;
    for (int yy = 0; yy < th; yy++) {
        int py = y0 + yy;
        if (py < 0 || py >= g_H) continue;
        double sy0 = yy * sc;
        double sy1 = (yy + 1) * sc;
        int iy0 = (int)sy0;
        int iy1 = (int)sy1;
        if ((double)iy1 < sy1) iy1++;
        if (iy1 > cell) iy1 = cell;
        for (int xx = 0; xx < th; xx++) {
            int px = x0 + xx;
            if (px < 0 || px >= g_W) continue;
            double sx0 = xx * sc;
            double sx1 = (xx + 1) * sc;
            int ix0 = (int)sx0;
            int ix1 = (int)sx1;
            if ((double)ix1 < sx1) ix1++;
            if (ix1 > cell) ix1 = cell;
            double acc = 0.0, wsum = 0.0;
            for (int sy = iy0; sy < iy1; sy++) {
                double wy = fmin(sy1, sy + 1.0) - fmax(sy0, (double)sy);
                if (wy <= 0.0) continue;
                for (int sx = ix0; sx < ix1; sx++) {
                    double wx = fmin(sx1, sx + 1.0) - fmax(sx0, (double)sx);
                    if (wx <= 0.0) continue;
                    double w = wx * wy;
                    acc += g[sy * cell + sx] * w;
                    wsum += w;
                }
            }
            if (wsum <= 0.0) continue;
            int val = (int)(acc / wsum + 0.5);
            if (val > 0) put_px_blend(px, py, c, val);
        }
    }
}

static int text_width(const char *s, int th)
{
    int w = 0;
    const char *p = s;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        w += glyph_advance(cp, th);
    }
    return w;
}

static void draw_text(const char *s, int x, int y, int th, unsigned int c)
{
    const char *p = s;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        draw_glyph_cp(cp, x, y, th, c);
        x += glyph_advance(cp, th);
    }
}

static void draw_text_centered(const char *s, int cx, int y, int th, unsigned int c)
{
    int w = text_width(s, th);
    draw_text(s, cx - w / 2, y, th, c);
}

static void draw_text_clipped(const char *s, int x, int y, int th, int maxw, unsigned int c)
{
    if (maxw <= 0)
        return;
    int used = 0;
    const char *p = s;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        int adv = glyph_advance(cp, th);
        if (used + adv > maxw)
            break;
        draw_glyph_cp(cp, x + used, y, th, c);
        used += adv;
    }
}

/* 按像素宽度折行，支持 UTF-8 中英文混排；显式换行保留。
 * Wrap by pixel width for mixed UTF-8 Chinese/English; preserve explicit newlines. */
static int wrap_text(const char *src, int maxw, int th,
                     char out[][MAX_TEXT_LINE], int maxout)
{
    int space_w = glyph_advance(' ', th);
    if (maxw < th) maxw = th;
    int n = 0;
    char cur[MAX_TEXT_LINE];
    int clen = 0;
    int cw = 0;
    cur[0] = '\0';

    const char *p = src;
    while (*p && n < maxout) {
        if (*p == '\n') {
            if (clen > 0) {
                snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
                clen = 0;
                cw = 0;
                cur[0] = '\0';
            }
            p++;
            continue;
        }
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (!*p) break;
        if (*p == '\n') continue;

        const char *ws = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            p++;
        const char *we = p;

        int ww = 0;
        const char *q = ws;
        while (q < we) {
            uint32_t cp = utf8_next(&q);
            ww += glyph_advance(cp, th);
        }
        if (clen > 0 && cw + space_w + ww > maxw) {
            snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
            clen = 0;
            cw = 0;
            cur[0] = '\0';
            if (n >= maxout) break;
        }
        if (ww > maxw) {
            if (clen > 0) {
                snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
                clen = 0;
                cw = 0;
                cur[0] = '\0';
                if (n >= maxout) break;
            }
            q = ws;
            while (q < we && n < maxout) {
                const char *cs = q;
                uint32_t cp = utf8_next(&q);
                int bytes = (int)(q - cs);
                int adv = glyph_advance(cp, th);
                if (clen > 0 && cw + adv > maxw) {
                    snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
                    clen = 0;
                    cw = 0;
                    cur[0] = '\0';
                    if (n >= maxout) break;
                }
                if (clen + bytes < MAX_TEXT_LINE - 1) {
                    memcpy(cur + clen, cs, (size_t)bytes);
                    clen += bytes;
                    cur[clen] = '\0';
                    cw += adv;
                }
            }
            continue;
        }
        if (clen > 0) {
            if (clen + 1 >= MAX_TEXT_LINE - 1) {
                snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
                clen = 0;
                cw = 0;
                cur[0] = '\0';
                if (n >= maxout) break;
            } else {
                cur[clen++] = ' ';
                cur[clen] = '\0';
                cw += space_w;
            }
        }
        int wbytes = (int)(we - ws);
        if (clen + wbytes >= MAX_TEXT_LINE)
            wbytes = MAX_TEXT_LINE - 1 - clen;
        if (wbytes > 0) {
            memcpy(cur + clen, ws, (size_t)wbytes);
            clen += wbytes;
            cur[clen] = '\0';
            cw += ww;
        }
    }
    if (clen > 0 && n < maxout)
        snprintf(out[n++], MAX_TEXT_LINE, "%s", cur);
    return n;
}

static void draw_background(void)
{
    unsigned int top = col_rgb(13, 17, 24);
    unsigned int bot = col_rgb(22, 29, 40);
    for (int y = 0; y < g_H; y++) {
        int t = g_H > 1 ? y * 255 / (g_H - 1) : 0;
        int r = (int)((top >> 16) & 0xff) * (255 - t) / 255 +
                (int)((bot >> 16) & 0xff) * t / 255;
        int g = (int)((top >> 8) & 0xff) * (255 - t) / 255 +
                (int)((bot >> 8) & 0xff) * t / 255;
        int b = (int)(top & 0xff) * (255 - t) / 255 +
                (int)(bot & 0xff) * t / 255;
        fill_rect(0, y, g_W, 1, col_rgb(r, g, b));
    }
    /* 顶部细强调线 / Thin top accent line. */
    fill_rect(0, 0, g_W, 3, col_rgb(94, 234, 212));
}

typedef struct {
    int mx, my, content_w;
    int th, body_h;
    int title_th;
    int panel_y, panel_h, panel_pad;
    int menu_y, row_h, row_gap;
    int footer_y;
} Layout;

/* 按屏幕短边/高度比例选择正文大小，兼容 3:2、4:3、16:10、16:9 与高分屏。
 * Pick body size from both width and height for 3:2, 4:3, 16:10, 16:9 and HiDPI. */
static int ui_body_font(void)
{
    double sw = (double)g_W * 0.0205;
    double sh = (double)g_H * 0.0350;
    double s = sw < sh ? sw : sh;
    int th = (int)(s + 0.5);
    if (th < 16) th = 16;
    if (th > 48) th = 48;
    return th;
}

static void compute_layout(Layout *L, int nitems)
{
    int th = ui_body_font();
    int margin_x = (int)(g_W * 0.05 + 0.5);
    if (margin_x < 16) margin_x = 16;
    int margin_y = (int)(g_H * 0.025 + 0.5);
    if (margin_y < 10) margin_y = 10;
    memset(L, 0, sizeof(*L));
    L->th = th;
    /* 超宽屏时限制内容列宽并居中，避免行被拉得过长。
     * Constrain and center the content column on ultrawide screens. */
    int max_w = th * 56;
    int avail_w = g_W - margin_x * 2;
    L->content_w = avail_w < max_w ? avail_w : max_w;
    if (L->content_w < 100) L->content_w = g_W;
    L->mx = (g_W - L->content_w) / 2;
    L->my = margin_y;
    L->title_th = (int)(th * 1.45 + 0.5);
    L->body_h = th + (int)(th * 0.24 + 0.5);
    L->panel_pad = (int)(th * 0.35 + 0.5);
    if (L->panel_pad < 8) L->panel_pad = 8;
    int ns = g_nstatus > 0 ? g_nstatus : 1;
    L->panel_y = L->my + L->title_th + (int)(th * 0.30 + 0.5);
    L->panel_h = L->panel_pad * 2 + ns * L->body_h;
    int label_y = L->panel_y + L->panel_h + (int)(th * 0.30 + 0.5);
    L->menu_y = label_y + th + (int)(th * 0.20 + 0.5);
    L->footer_y = g_H - margin_y - th;
    L->row_gap = (int)(th * 0.08 + 0.5);
    if (L->row_gap < 2) L->row_gap = 2;
    int footer_gap = (int)(th * 0.30 + 0.5);
    int avail = L->footer_y - footer_gap - L->menu_y;
    if (avail < th * 2) avail = th * 2;
    L->row_h = th + (int)(th * 0.18 + 0.5);
    if (nitems > 0) {
        int needed = L->row_h * nitems + L->row_gap * (nitems - 1);
        int min_h = th + (th >= 28 ? 6 : 4);
        if (needed > avail) {
            int fit = (avail - L->row_gap * (nitems - 1)) / nitems;
            if (fit >= min_h)
                L->row_h = fit;
        } else {
            /* 空间富余时适度拉高行距，让菜单在高分辨率上更均衡。
             * Use spare height for airier rows on high-res screens. */
            int fit = (avail - L->row_gap * (nitems - 1)) / nitems;
            int cap = (int)(th * 1.5 + 0.5);
            if (fit > cap) fit = cap;
            if (fit > L->row_h)
                L->row_h = fit;
        }
    }
    int rows = (avail + L->row_gap) / (L->row_h + L->row_gap);
    if (rows < 1) rows = 1;
    g_max_rows = rows;
}

static void clamp_scroll(void)
{
    if (g_max_rows < 1)
        g_max_rows = 1;
    if (g_sel < g_top)
        g_top = g_sel;
    if (g_sel >= g_top + g_max_rows)
        g_top = g_sel - g_max_rows + 1;
    if (g_top < 0)
        g_top = 0;
    if (g_top > g_nitems - g_max_rows)
        g_top = g_nitems - g_max_rows;
    if (g_top < 0)
        g_top = 0;
}

static void draw_modal_card(const char *heading, const char *body,
                            const char *btn0, const char *btn1,
                            int selected_btn, int danger)
{
    int th = ui_body_font();
    int cth = th;
    int pad = (int)(th * 1.5 + 0.5);
    if (pad < 20) pad = 20;
    int max_card = th * 40 + pad * 2;
    int card_w = (int)(g_W * 0.76 + 0.5);
    if (card_w > max_card) card_w = max_card;
    if (card_w > g_W - 32) card_w = g_W - 32;
    if (card_w < 320) card_w = g_W - 24;
    int inner = card_w - pad * 2;
    char lines[16][MAX_TEXT_LINE];
    int nl = wrap_text(body && *body ? body : "", inner, th, lines, 16);

    int btn_h = th + (int)(th * 0.95 + 0.5);
    int btn_gap = (int)(th * 0.7 + 0.5);
    if (btn_gap < 10) btn_gap = 10;
    int label_w0 = text_width(btn0 ? btn0 : "", th);
    int label_w1 = (btn1 && *btn1) ? text_width(btn1, th) : 0;
    int max_label_w = label_w0 > label_w1 ? label_w0 : label_w1;
    int btn_w = max_label_w + th * 2;
    if (btn_w < th * 5) btn_w = th * 5;
    int buttons_w = btn1 && *btn1 ? btn_w * 2 + btn_gap : btn_w;
    int gap_s = (int)(th * 0.875 + 0.5);
    int gap_m = (int)(th * 0.44 + 0.5);
    int card_h = pad + cth + gap_s + 1 + gap_s + nl * (th + gap_m) +
                 (nl > 0 ? gap_s : 0) + btn_h + pad;
    int radius = th >= 28 ? 24 : 18;

    int cx = (g_W - card_w) / 2;
    int cy = (g_H - card_h) / 2;
    fill_round_rect(cx + 4, cy + 7, card_w, card_h, radius + 2,
                    col_rgb(4, 7, 12));
    fill_round_rect(cx - 1, cy - 1, card_w + 2, card_h + 2, radius + 1,
                    col_rgb(47, 61, 82));
    fill_round_rect(cx, cy, card_w, card_h, radius, col_rgb(25, 33, 46));
    int accent_w = th * 2;
    if (accent_w < 26) accent_w = 26;
    fill_round_rect(cx + pad, cy + pad, accent_w, th >= 28 ? 5 : 4,
                    th >= 28 ? 2 : 2, col_rgb(94, 234, 212));

    draw_text(heading ? heading : "", cx + pad, cy + pad + gap_s, cth,
              col_rgb(94, 234, 212));
    int y = cy + pad + gap_s + cth + gap_s;
    fill_rect(cx + pad, y, card_w - pad * 2, 1, col_rgb(51, 65, 85));
    y += gap_s;
    for (int i = 0; i < nl; i++) {
        draw_text_clipped(lines[i], cx + pad, y, th, inner,
                          col_rgb(226, 232, 240));
        y += th + gap_m;
    }
    if (nl > 0)
        y += gap_s;

    int bx = cx + card_w - pad - buttons_w;
    int by = y;
    for (int b = 0; b < (btn1 && *btn1 ? 2 : 1); b++) {
        const char *label = b == 0 ? btn0 : btn1;
        int x = bx + b * (btn_w + btn_gap);
        int selected = btn1 && *btn1 ? (b == selected_btn) : 1;
        int danger_btn = danger && selected && btn1 && *btn1 && b == 1;
        unsigned int bg = selected
            ? (danger_btn ? col_rgb(239, 68, 68) : col_rgb(94, 234, 212))
            : col_rgb(40, 52, 69);
        unsigned int fg = selected
            ? (danger_btn ? col_rgb(254, 242, 242) : col_rgb(10, 20, 24))
            : col_rgb(203, 213, 225);
        if (!selected)
            fill_round_rect(x - 1, by - 1, btn_w + 2, btn_h + 2, btn_h / 2 + 1,
                            col_rgb(65, 82, 105));
        fill_round_rect(x, by, btn_w, btn_h, btn_h / 2, bg);
        draw_text_centered(label ? label : "", x + btn_w / 2,
                           by + (btn_h - th) / 2, th, fg);
    }
}

static void draw_frame(void)
{
    Layout L;
    compute_layout(&L, g_nitems);
    clamp_scroll();
    draw_background();

    unsigned int c_text = col_rgb(236, 242, 248);
    unsigned int c_muted = col_rgb(143, 160, 181);
    unsigned int c_accent = col_rgb(94, 234, 212);
    unsigned int c_panel = col_rgb(24, 32, 45);
    unsigned int c_sel = col_rgb(30, 55, 61);
    unsigned int c_line = col_rgb(45, 58, 77);

    /* 页眉 / Header. */
    draw_text(g_title, L.mx, L.my, L.title_th, c_text);
    const char *tag = ui_t("系统恢复", "RECOVERY");
    int tag_w = text_width(tag, L.th);
    draw_text(tag, L.mx + L.content_w - tag_w,
              L.my + (L.title_th - L.th) / 2, L.th, c_accent);

    /* 状态卡片 / Status card. */
    int radius = L.th >= 28 ? 20 : 14;
    fill_round_rect(L.mx - 1, L.panel_y - 1, L.content_w + 2,
                    L.panel_h + 2, radius + 1, col_rgb(43, 56, 75));
    fill_round_rect(L.mx, L.panel_y, L.content_w, L.panel_h, radius, c_panel);
    int bar_w = L.th / 4;
    if (bar_w < 3) bar_w = 3;
    fill_round_rect(L.mx + L.panel_pad, L.panel_y + L.panel_pad,
                    bar_w, L.panel_h - L.panel_pad * 2,
                    bar_w / 2, c_accent);
    int sy = L.panel_y + L.panel_pad;
    int sx = L.mx + L.panel_pad + 18;
    int maxw = L.content_w - L.panel_pad * 2 - 18;
    int key_col = L.th * 4 + 24;
    for (int i = 0; i < g_nstatus; i++) {
        const char *line = g_status[i];
        const char *colon = strchr(line, ':');
        if (colon) {
            char key[128];
            int klen = (int)(colon - line);
            if (klen >= (int)sizeof(key)) klen = (int)sizeof(key) - 1;
            memcpy(key, line, (size_t)klen);
            key[klen] = '\0';
            draw_text_clipped(key, sx, sy, L.th, key_col - 14, c_muted);
            const char *val = colon + 1;
            while (*val == ' ') val++;
            draw_text_clipped(val, sx + key_col, sy, L.th,
                              maxw - key_col, c_text);
        } else {
            draw_text_clipped(line, sx, sy, L.th, maxw, c_text);
        }
        sy += L.body_h;
    }

    /* 选项标题 / Section label. */
    int label_y = L.panel_y + L.panel_h + (int)(L.th * 0.30 + 0.5);
    const char *section = ui_t("可用操作", "AVAILABLE ACTIONS");
    draw_text(section, L.mx + 2, label_y, L.th, c_muted);
    int line_x0 = L.mx + 2 + text_width(section, L.th) + 14;
    int line_x1 = L.mx + L.content_w - 2;
    if (g_nitems > g_max_rows) {
        char pos[32];
        snprintf(pos, sizeof(pos), "%d-%d / %d", g_top + 1,
                 g_top + g_max_rows < g_nitems ? g_top + g_max_rows : g_nitems,
                 g_nitems);
        int pw = text_width(pos, L.th);
        draw_text(pos, L.mx + L.content_w - pw, label_y, L.th, c_muted);
        line_x1 -= pw + 14;
    }
    if (line_x1 > line_x0)
        fill_rect(line_x0, label_y + L.th / 2, line_x1 - line_x0, 1, c_line);

    /* 菜单项 / Menu rows. */
    clamp_scroll();
    int row_w = L.content_w;
    int y = L.menu_y;
    int shown = 0;
    int row_radius = L.th >= 28 ? 14 : 10;
    int row_text_x = (int)(L.th * 1.5 + 0.5);
    if (row_text_x < 20) row_text_x = 20;
    for (int i = g_top; i < g_nitems && shown < g_max_rows; i++) {
        int selected = (i == g_sel);
        int is_red = g_items[i].red;
        unsigned int row_accent = is_red ? col_rgb(248, 113, 113) : c_accent;
        unsigned int row_sel = is_red ? col_rgb(66, 28, 34) : c_sel;
        if (selected) {
            fill_round_rect(L.mx - 1, y - 1, row_w + 2, L.row_h + 2,
                            row_radius + 1,
                            is_red ? col_rgb(153, 27, 27) : col_rgb(45, 78, 84));
            fill_round_rect(L.mx, y, row_w, L.row_h, row_radius, row_sel);
            int bar_h = L.row_h - 14;
            if (bar_h < 4) bar_h = 4;
            int bar_x = L.mx + (int)(L.th * 0.375 + 0.5);
            fill_round_rect(bar_x, y + (L.row_h - bar_h) / 2,
                            bar_w, bar_h, bar_w / 2, row_accent);
        }
        int ty = y + (L.row_h - L.th) / 2;
        unsigned int row_fg;
        if (is_red)
            row_fg = selected ? col_rgb(254, 202, 202) : col_rgb(248, 113, 113);
        else
            row_fg = selected ? c_text : col_rgb(203, 213, 225);
        draw_text_clipped(g_items[i].label, L.mx + row_text_x, ty, L.th,
                          row_w - row_text_x * 2 - L.th, row_fg);
        if (selected)
            draw_text(">", L.mx + row_w - L.th - 12, ty, L.th, row_accent);
        y += L.row_h + L.row_gap;
        shown++;
    }
    if (shown == 0 && g_nitems > 0) {
        draw_text_clipped(g_items[g_sel].label, L.mx + row_text_x, L.menu_y,
                          L.th, row_w - row_text_x * 2, c_text);
    }

    /* 页脚操作提示 / Footer hint. */
    draw_text_clipped(g_hint, L.mx + 2, L.footer_y, L.th,
                      L.content_w - 4, c_muted);

    /* 模态层 / Modal overlay. */
    if (g_modal == 1) {
        dim_screen(150);
        if (g_nnotice > 0) {
            char body[4096];
            body[0] = '\0';
            size_t used = 0;
            for (int i = 0; i < g_nnotice; i++) {
                size_t l = strlen(g_notice[i]);
                if (used + l + 2 >= sizeof(body))
                    break;
                if (i > 0)
                    body[used++] = '\n';
                memcpy(body + used, g_notice[i], l);
                used += l;
                body[used] = '\0';
            }
            draw_modal_card(ui_t("提示", "NOTICE"), body,
                            ui_t("确定", "OK"), NULL, 0, 0);
        }
    } else if (g_modal == 2 && g_modal_item >= 0 && g_modal_item < g_nitems) {
        dim_screen(150);
        draw_modal_card(ui_t("确认操作", "CONFIRM ACTION"),
                        g_items[g_modal_item].confirm,
                        ui_t("取消", "Cancel"), ui_t("确认", "Confirm"),
                        g_modal_sel, g_items[g_modal_item].red);
    } else if (g_modal == 3 && g_modal_item >= 0 && g_modal_item < g_nitems) {
        dim_screen(150);
        const char *body = g_items[g_modal_item].confirm2;
        if (!body[0]) {
            body = ui_t("再次确认删除？此操作不可恢复，删除后无法回滚或切换到该槽。",
                        "Confirm deletion again? This cannot be undone and the slot cannot be rolled back or switched to.");
        }
        draw_modal_card(ui_t("再次确认删除", "CONFIRM DELETION AGAIN"), body,
                        ui_t("取消", "Cancel"), ui_t("确认删除", "Delete"),
                        g_modal_sel, 1);
    }
}

static void flush_fb(void)
{
    if (g_fb_fd < 0 || !g_fb_out)
        return;
    memset(g_fb_out, 0, g_fb_maplen);
    for (int ly = 0; ly < g_H; ly++) {
        for (int lx = 0; lx < g_W; lx++) {
            int fx, fy;
            switch (g_rotate) {
            case 0:
                fx = lx; fy = ly;
                break;
            case 2:
                fx = g_W - 1 - lx; fy = g_H - 1 - ly;
                break;
            case 3:
                fx = ly; fy = (g_W - 1) - lx;
                break;
            default:
                fx = (g_H - 1) - ly; fy = lx;
                break;
            }
            if (fx < 0 || fx >= g_fb_xres || fy < 0 || fy >= g_fb_yres)
                continue;
            const unsigned char *s = g_canvas + ((size_t)ly * g_W + lx) * 4;
            unsigned char *d = g_fb_out + (size_t)fy * g_fb_line_length + fx * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 0xff;
        }
    }

    if (g_fb_use_write) {
        size_t off = 0;
        while (off < g_fb_maplen) {
            ssize_t wr = pwrite(g_fb_fd, g_fb_out + off, g_fb_maplen - off,
                                (off_t)off);
            if (wr <= 0)
                break;
            off += (size_t)wr;
        }
        if (off == g_fb_maplen)
            return;
    }
    unsigned char *fbp = mmap(NULL, g_fb_maplen, PROT_READ | PROT_WRITE,
                              MAP_SHARED, g_fb_fd, 0);
    if (fbp == MAP_FAILED)
        return;
    memcpy(fbp, g_fb_out, g_fb_maplen);
    munmap(fbp, g_fb_maplen);
}

static void render(void)
{
    draw_frame();
    flush_fb();
}

static int init_fb(void)
{
    g_fb_fd = open("/dev/fb0", O_RDWR);
    if (g_fb_fd < 0)
        return -1;
    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    if (ioctl(g_fb_fd, FBIOGET_VSCREENINFO, &vi) ||
        ioctl(g_fb_fd, FBIOGET_FSCREENINFO, &fi)) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }
    if (vi.bits_per_pixel != 32) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }
    /* Recovery 始终使用横屏逻辑画布：竖屏 raw fb 强制用 1/3 旋转，横屏 raw fb
     * 保持 0/2；即使 cmdline 或 fbcon 给出意外 rotate 值也不会变成竖屏界面。
     * Recovery always uses a landscape logical canvas: portrait raw fb rotates
     * by 1/3, landscape raw fb keeps 0/2, so bad rotate input cannot yield portrait UI. */
    if (vi.yres_virtual > vi.xres_virtual) {
        if (g_rotate != 1 && g_rotate != 3)
            g_rotate = 1;
    } else if (vi.xres_virtual > vi.yres_virtual) {
        if (g_rotate == 1 || g_rotate == 3)
            g_rotate = 0;
    }
    if (g_rotate == 0 || g_rotate == 2) {
        g_W = vi.xres_virtual;
        g_H = vi.yres_virtual;
    } else {
        g_W = vi.yres_virtual;
        g_H = vi.xres_virtual;
    }
    if (g_W > MAXW) g_W = MAXW;
    if (g_H > MAXH) g_H = MAXH;
    if (g_W <= 0 || g_H <= 0) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }
    g_fb_xres = vi.xres_virtual;
    g_fb_yres = vi.yres_virtual;
    g_fb_line_length = fi.line_length;
    g_fb_maplen = (size_t)fi.line_length * vi.yres_virtual;
    g_fb_out = calloc(1, g_fb_maplen);
    if (!g_fb_out) {
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }
    char name[64] = "";
    int nfd = open("/sys/class/graphics/fb0/name", O_RDONLY);
    if (nfd >= 0) {
        ssize_t n = read(nfd, name, sizeof(name) - 1);
        close(nfd);
        if (n > 0 && strstr(name, "msm"))
            g_fb_use_write = 1;
    }
    fprintf(stderr, "armdeck-recovery: fb=%ux%u virtual=%ux%u rotate=%d logical=%dx%d\n",
            vi.xres, vi.yres, vi.xres_virtual, vi.yres_virtual,
            g_rotate, g_W, g_H);
    return 0;
}

/* ---------------- SPEC 解析 / spec parsing ---------------- */

static void trim_line(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

static int split_fields(char *line, char fields[][MAX_FIELD], int maxfields)
{
    int n = 0;
    char *p = line;
    while (n < maxfields) {
        char *bar = strchr(p, '|');
        if (bar)
            *bar = '\0';
        snprintf(fields[n], MAX_FIELD, "%s", p);
        n++;
        if (!bar)
            break;
        p = bar + 1;
    }
    return n;
}

static void join_fields(char *out, size_t outn,
                        char fields[][MAX_FIELD], int from, int nf)
{
    size_t used = 0;
    out[0] = '\0';
    for (int i = from; i < nf && used + 2 < outn; i++) {
        if (i > from && used + 1 < outn)
            out[used++] = '|';
        size_t l = strlen(fields[i]);
        if (used + l >= outn)
            l = outn - used - 1;
        memcpy(out + used, fields[i], l);
        used += l;
        out[used] = '\0';
    }
}

static int load_spec(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[MAX_SPEC_LINE];
    char value[MAX_SPEC_LINE];
    while (fgets(line, sizeof(line), f)) {
        trim_line(line);
        if (line[0] == '\0')
            continue;
        char fields[6][MAX_FIELD];
        int nf = split_fields(line, fields, 6);
        if (!strcmp(fields[0], "TITLE") && nf >= 2) {
            join_fields(value, sizeof(value), fields, 1, nf);
            snprintf(g_title, sizeof(g_title), "%s", value);
        } else if (!strcmp(fields[0], "STATUS") && nf >= 2) {
            join_fields(value, sizeof(value), fields, 1, nf);
            if (g_nstatus < MAX_STATUS)
                snprintf(g_status[g_nstatus++], sizeof(g_status[0]), "%s", value);
        } else if (!strcmp(fields[0], "NOTICE") && nf >= 2) {
            join_fields(value, sizeof(value), fields, 1, nf);
            if (g_nnotice < MAX_NOTICE)
                snprintf(g_notice[g_nnotice++], sizeof(g_notice[0]), "%s", value);
        } else if (!strcmp(fields[0], "HINT") && nf >= 2) {
            join_fields(value, sizeof(value), fields, 1, nf);
            snprintf(g_hint, sizeof(g_hint), "%s", value);
        } else if (!strcmp(fields[0], "DEFAULT") && nf >= 2) {
            snprintf(g_default, sizeof(g_default), "%s", fields[1]);
        } else if (!strcmp(fields[0], "LANG") && nf >= 2) {
            g_lang = (!strcmp(fields[1], "en")) ? 1 : 0;
            if (!strcmp(fields[1], "en"))
                snprintf(g_hint, sizeof(g_hint),
                         "D-PAD / VOL  Up Down    A / Enter  Select    B / Esc  Cancel");
            else
                snprintf(g_hint, sizeof(g_hint),
                         "方向键 / 音量键  上下选择    A / 回车  确认    B / Esc  取消");
        } else if (!strcmp(fields[0], "ITEM") && nf >= 3) {
            if (g_nitems < MAX_ITEMS) {
                Item *it = &g_items[g_nitems++];
                memset(it, 0, sizeof(*it));
                snprintf(it->id, sizeof(it->id), "%s", fields[1]);
                snprintf(it->label, sizeof(it->label), "%s", fields[2]);
                /* 支持两种格式：
                 * ITEM|id|label|confirm|red|confirm2 （red 在固定第 5 字段）
                 * ITEM|id|label|confirm|red           （兼容旧格式）
                 * Support fixed red field + optional confirm2, plus legacy trailing red.
                 */
                if (nf >= 5 && (!strcmp(fields[4], "red") ||
                                !strcmp(fields[4], "danger"))) {
                    it->red = 1;
                    join_fields(value, sizeof(value), fields, 3, 4);
                    snprintf(it->confirm, sizeof(it->confirm), "%s", value);
                    if (nf >= 6) {
                        join_fields(value, sizeof(value), fields, 5, nf);
                        snprintf(it->confirm2, sizeof(it->confirm2), "%s", value);
                    }
                } else {
                    int confirm_end = nf;
                    if (nf >= 4 && (!strcmp(fields[nf - 1], "red") ||
                                    !strcmp(fields[nf - 1], "danger"))) {
                        it->red = 1;
                        confirm_end = nf - 1;
                    }
                    if (confirm_end > 3) {
                        join_fields(value, sizeof(value), fields, 3, confirm_end);
                        snprintf(it->confirm, sizeof(it->confirm), "%s", value);
                    }
                }
            }
        }
    }
    fclose(f);
    if (g_nitems <= 0)
        return -1;
    if (g_default[0]) {
        for (int i = 0; i < g_nitems; i++) {
            if (!strcmp(g_items[i].id, g_default)) {
                g_sel = i;
                break;
            }
        }
    }
    return 0;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int read_choice_file(const char *path, char *out, size_t n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    char buf[128];
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0)
        return 0;
    buf[r] = '\0';
    char *nl = strpbrk(buf, "\r\n");
    if (nl) *nl = '\0';
    if (buf[0] == '\0')
        return 0;
    snprintf(out, n, "%s", buf);
    return 1;
}

static int write_choice_file(const char *path, const char *id)
{
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    dprintf(fd, "%s\n", id);
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* ---------------- 输入设备 / input devices ---------------- */

static int g_devs[MAX_INPUT_DEVS];
static int g_ndevs;

static void close_devs(void)
{
    for (int i = 0; i < g_ndevs; i++)
        close(g_devs[i]);
    g_ndevs = 0;
}

static void open_devs(void)
{
    DIR *d = opendir("/dev/input");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && g_ndevs < MAX_INPUT_DEVS) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
            g_devs[g_ndevs++] = fd;
    }
    closedir(d);
}

static int is_up_key(int c)
{
    return c == KEY_UP || c == BTN_DPAD_UP || c == KEY_VOLUMEUP;
}

static int is_down_key(int c)
{
    return c == KEY_DOWN || c == BTN_DPAD_DOWN || c == KEY_VOLUMEDOWN;
}

static int is_left_key(int c)
{
    return c == KEY_LEFT || c == BTN_DPAD_LEFT;
}

static int is_right_key(int c)
{
    return c == KEY_RIGHT || c == BTN_DPAD_RIGHT;
}

static int is_confirm_key(int c)
{
    return c == KEY_ENTER || c == KEY_KPENTER || c == KEY_OK ||
           c == BTN_SOUTH || c == BTN_START || c == BTN_SELECT;
}

static int is_cancel_key(int c)
{
    return c == KEY_ESC || c == KEY_BACK || c == KEY_BACKSPACE ||
           c == BTN_EAST || c == KEY_DELETE;
}

static void activate_item(int idx, int *chosen)
{
    if (idx < 0 || idx >= g_nitems)
        return;
    if (g_items[idx].confirm[0]) {
        g_modal = 2;
        g_modal_item = idx;
        g_modal_sel = 0; /* 危险操作默认停在取消 / Default to Cancel for safety. */
        render();
        return;
    }
    /* 普通菜单项直接返回选择，由 init 执行动作。
     * Non-confirm items return the selection immediately for init to execute. */
    *chosen = idx;
}

static void close_modal(void)
{
    if (g_modal == 2 || g_modal == 3)
        g_modal_item = -1;
    g_modal = 0;
    render();
}

static void handle_key(int code, int *chosen)
{
    long long t = now_ms();
    /* 去抖：部分手柄会同时上报多个相同按键事件。
     * Debounce duplicate key events from composite gamepads. */
    if (code == g_last_key && t - g_last_key_ms < 120)
        return;
    g_last_key = code;
    g_last_key_ms = t;

    if (g_modal == 1) {
        if (is_confirm_key(code) || is_cancel_key(code))
            close_modal();
        return;
    }
    if (g_modal == 2 || g_modal == 3) {
        if (is_left_key(code) || is_right_key(code) || is_up_key(code) || is_down_key(code)) {
            g_modal_sel = !g_modal_sel;
            render();
        } else if (is_confirm_key(code)) {
            if (g_modal_sel == 1) {
                if (g_modal == 2 && g_items[g_modal_item].red) {
                    /* 红色危险项必须二次确认，默认仍停在取消。
                     * Red destructive items require a second confirmation, default Cancel. */
                    g_modal = 3;
                    g_modal_sel = 0;
                    render();
                } else {
                    *chosen = g_modal_item;
                    g_modal = 0;
                }
            } else {
                close_modal();
            }
        } else if (is_cancel_key(code)) {
            close_modal();
        }
        return;
    }

    if (is_up_key(code)) {
        g_sel = (g_sel - 1 + g_nitems) % g_nitems;
        render();
    } else if (is_down_key(code)) {
        g_sel = (g_sel + 1) % g_nitems;
        render();
    } else if (is_confirm_key(code)) {
        activate_item(g_sel, chosen);
    } else if (is_cancel_key(code)) {
        /* 菜单按取消不退出，避免误按 B 直接启动。
         * Cancel in the menu is a no-op; avoid booting by an accidental B press. */
    }
}

static int run_ui(const char *spec, const char *choice_path)
{
    if (load_font("/") != 0)
        return 1;
    if (load_spec(spec) != 0)
        return 1;
    if (init_fb() != 0)
        return 1;

    if (g_nnotice > 0) {
        g_modal = 1;
    } else {
        g_modal = 0;
    }
    if (g_sel < 0 || g_sel >= g_nitems)
        g_sel = 0;

    open_devs();
    render();

    long long last_scan = now_ms();
    long long last_choice = now_ms();
    int chosen = -1;

    while (chosen < 0) {
        if (g_ndevs == 0) {
            /* 等待输入设备出现，同时每隔一段时间检查外部 choice 文件。
             * Wait for input devices and poll the external choice file. */
            usleep(80 * 1000);
            long long t = now_ms();
            if (t - last_scan >= 400) {
                open_devs();
                last_scan = t;
            }
            if (t - last_choice >= 150) {
                char cbuf[64];
                if (read_choice_file(choice_path, cbuf, sizeof(cbuf)))
                    return 0;
                last_choice = t;
            }
            continue;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;
        for (int i = 0; i < g_ndevs; i++) {
            FD_SET(g_devs[i], &rfds);
            if (g_devs[i] > maxfd) maxfd = g_devs[i];
        }
        struct timeval tv = { 0, 150 * 1000 };
        int rc = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (rc > 0) {
            for (int i = 0; i < g_ndevs; i++) {
                if (!FD_ISSET(g_devs[i], &rfds))
                    continue;
                struct input_event ev;
                while (read(g_devs[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                    if (ev.type == EV_KEY && ev.value == 1) {
                        handle_key(ev.code, &chosen);
                    } else if (ev.type == EV_ABS) {
                        if (ev.code == ABS_HAT0Y) {
                            if (ev.value < 0) handle_key(KEY_UP, &chosen);
                            else if (ev.value > 0) handle_key(KEY_DOWN, &chosen);
                        } else if (ev.code == ABS_HAT0X) {
                            if (ev.value < 0) handle_key(KEY_LEFT, &chosen);
                            else if (ev.value > 0) handle_key(KEY_RIGHT, &chosen);
                        }
                    }
                }
            }
        } else if (rc < 0 && errno != EINTR) {
            close_devs();
        }

        long long t = now_ms();
        if (t - last_choice >= 150) {
            char cbuf[64];
            if (read_choice_file(choice_path, cbuf, sizeof(cbuf)))
                return 0;
            last_choice = t;
        }
        if (t - last_scan >= 2000) {
            close_devs();
            open_devs();
            last_scan = t;
        }
    }

    if (chosen >= 0 && chosen < g_nitems) {
        const char *id = g_items[chosen].id;
        write_choice_file(choice_path, id);
        printf("%s\n", id);
        fflush(stdout);
    }
    close_devs();
    if (g_fb_out) {
        free(g_fb_out);
        g_fb_out = NULL;
    }
    if (g_fb_fd >= 0) {
        close(g_fb_fd);
        g_fb_fd = -1;
    }
    return 0;
}

/* ---------------- 更新进度界面 / update progress screen ---------------- */
static void read_progress_fields(const char *path, char *title, size_t tn,
                                 char *phase, size_t pn, int *percent,
                                 char *detail, size_t dn, char *state, size_t sn,
                                 char *error, size_t en)
{
    FILE *f = fopen(path, "r");
    char line[1024];
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *bar = strchr(line, '|');
        if (!bar) continue;
        *bar = 0;
        const char *v = bar + 1;
        if (!strcmp(line, "TITLE") && title) snprintf(title, tn, "%s", v);
        else if (!strcmp(line, "PHASE") && phase) snprintf(phase, pn, "%s", v);
        else if (!strcmp(line, "PERCENT") && percent) *percent = atoi(v);
        else if (!strcmp(line, "DETAIL") && detail) snprintf(detail, dn, "%s", v);
        else if (!strcmp(line, "STATE") && state) snprintf(state, sn, "%s", v);
        else if (!strcmp(line, "ERROR") && error) snprintf(error, en, "%s", v);
    }
    fclose(f);
}

static int run_progress(const char *progress_file)
{
    if (load_font("/") != 0)
        return 1;
    if (init_fb() != 0)
        return 1;
    char title[256] = "正在更新", phase[256] = "准备中", detail[512] = "";
    char state[32] = "running", error[512] = "";
    int percent = 0;
    for (;;) {
        read_progress_fields(progress_file, title, sizeof(title), phase, sizeof(phase),
                             &percent, detail, sizeof(detail), state, sizeof(state),
                             error, sizeof(error));
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        draw_background();
        unsigned int c_text = col_rgb(236, 242, 248);
        unsigned int c_muted = col_rgb(143, 160, 181);
        unsigned int c_accent = col_rgb(94, 234, 212);
        unsigned int c_panel = col_rgb(24, 32, 45);
        unsigned int c_err = col_rgb(255, 120, 120);
        int th = ui_body_font();
        int title_th = th + 12;
        if (title_th > 52) title_th = 52;
        int mx = g_W / 8;
        if (mx < 48) mx = 48;
        int cw = g_W - mx * 2;
        int y = g_H / 5;
        draw_text(title, mx, y, title_th, c_text);
        y += title_th + th;
        draw_text(phase, mx, y, th, c_muted);
        y += th * 2;
        int cwid = cw;
        int panel_h = th * 10;
        fill_round_rect(mx - 1, y - 1, cwid + 2, panel_h + 2, 18,
                        col_rgb(43, 56, 75));
        fill_round_rect(mx, y, cwid, panel_h, 17, c_panel);
        int pad = th;
        int bar_x = mx + pad;
        int bar_y = y + pad + th;
        int bar_w = cwid - pad * 2;
        int bar_h = th < 24 ? 24 : th;
        fill_round_rect(bar_x, bar_y, bar_w, bar_h, bar_h / 2, col_rgb(45, 58, 77));
        int fill_w = bar_w * percent / 100;
        if (fill_w > 0) {
            if (fill_w < bar_h) fill_w = bar_h;
            fill_round_rect(bar_x, bar_y, fill_w, bar_h, bar_h / 2, c_accent);
        }
        char pctxt[32];
        snprintf(pctxt, sizeof(pctxt), "%d%%", percent);
        draw_text_centered(pctxt, g_W / 2, bar_y + bar_h + th / 2, th + 8, c_text);
        if (!strcmp(state, "error") && error[0])
            draw_text_clipped(error, mx, y + panel_h + th, th, cwid, c_err);
        else if (detail[0])
            draw_text_clipped(detail, mx, y + panel_h + th, th, cwid, c_muted);
        draw_text_centered("请勿断电或拔出存储设备 / Do not power off",
                           g_W / 2, g_H - th * 3, th, c_muted);
        flush_fb();
        if (!strcmp(state, "done") || !strcmp(state, "error")) {
            usleep(250 * 1000);
            break;
        }
        usleep(150 * 1000);
    }
    if (g_fb_out) { free(g_fb_out); g_fb_out = NULL; }
    if (g_fb_fd >= 0) { close(g_fb_fd); g_fb_fd = -1; }
    return !strcmp(state, "error") ? 1 : 0;
}

/* ---------------- 开机按住按键检测 / boot key hold detection ---------------- */

static void key_open_devs(int *fds, int *n)
{
    *n = 0;
    DIR *d = opendir("/dev/input");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && *n < MAX_INPUT_DEVS) {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
            fds[(*n)++] = fd;
    }
    closedir(d);
}

static int key_is_down(int fd, int code)
{
    unsigned char bits[(KEY_MAX + 8) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGKEY(sizeof(bits)), bits) < 0)
        return 0;
    if (code < 0 || code > KEY_MAX)
        return 0;
    return (bits[code / 8] & (1u << (code % 8))) != 0;
}

static int check_key(int scan_ms, int hold_ms, const int *codes, int ncodes)
{
    int fds[MAX_INPUT_DEVS];
    int nfds = 0;
    key_open_devs(fds, &nfds);

    long long start = now_ms();
    long long held_since = 0;
    int last_scan = 0;

    /* 扫描窗口内发现按住后继续等到 hold_ms，不因扫描窗口先结束而漏判。
     * Once a key is seen, keep waiting for hold_ms even if scan_ms is shorter. */
    while (now_ms() - start < scan_ms || held_since != 0) {
        long long now = now_ms();
        if (nfds == 0 && now - last_scan >= 50) {
            key_open_devs(fds, &nfds);
            last_scan = (int)now;
        }
        int down = 0;
        for (int i = 0; i < nfds && !down; i++) {
            for (int c = 0; c < ncodes; c++) {
                if (key_is_down(fds[i], codes[c])) {
                    down = 1;
                    break;
                }
            }
        }
        if (down) {
            if (held_since == 0)
                held_since = now;
            if (now - held_since >= hold_ms) {
                for (int i = 0; i < nfds; i++) close(fds[i]);
                return 0;
            }
        } else {
            held_since = 0;
        }
        usleep(25 * 1000);
    }
    for (int i = 0; i < nfds; i++)
        close(fds[i]);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--check-key")) {
        if (argc < 5) {
            fprintf(stderr, "usage: %s --check-key SCAN_MS HOLD_MS CODE [CODE...]\n", argv[0]);
            return 2;
        }
        int scan_ms = atoi(argv[2]);
        int hold_ms = atoi(argv[3]);
        int codes[16];
        int ncodes = 0;
        for (int i = 4; i < argc && ncodes < 16; i++)
            codes[ncodes++] = atoi(argv[i]);
        if (scan_ms < 1 || hold_ms < 0 || ncodes <= 0)
            return 2;
        return check_key(scan_ms, hold_ms, codes, ncodes);
    }

    const char *spec = "/tmp/recovery.spec";
    const char *choice = "/tmp/recovery-choice";
    const char *progress_file = NULL;
    g_rotate = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--rotate") && i + 1 < argc) {
            g_rotate = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--spec") && i + 1 < argc) {
            spec = argv[++i];
        } else if (!strcmp(argv[i], "--choice") && i + 1 < argc) {
            choice = argv[++i];
        } else if (!strcmp(argv[i], "--progress-file") && i + 1 < argc) {
            progress_file = argv[++i];
        } else if (!strcmp(argv[i], "--help")) {
            printf("usage: %s --rotate N --spec FILE --choice FILE\n", argv[0]);
            printf("       %s --rotate N --progress-file FILE\n", argv[0]);
            printf("       %s --check-key SCAN_MS HOLD_MS CODE [CODE...]\n", argv[0]);
            return 0;
        }
    }
    if (g_rotate < 0 || g_rotate > 3)
        g_rotate = 1;
    if (progress_file)
        return run_progress(progress_file);
    return run_ui(spec, choice);
}
