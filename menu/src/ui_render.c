/*
 * Armdeck 共享菜单渲染层（ABL / LK 共用）。
 *
 * 布局全部来自共享核心（lib/armdeck_menu）：
 *   UiLayoutCompute / UiRowsCollect / UiWindowClamp / UiScrollBarGeom
 * 像素全部通过 UiPort*（armdeck_menu_port.c）落到 framebuffer。
 *
 * 重绘策略：整页只在第一次绘制（或内容/尺寸变化）时画；换项只重画
 * 两条行带 + 说明卡正文 + 滚动条，避免整屏刷新造成的闪。
 * 所有绘制都包在 UiPortFrameBegin/End 里，一帧只提交一次。
 */
#include <string.h>

#include "ui_render.h"
#include <ui_core.h>
#include <ui_page.h>
#include <ui_port.h>
#include <ui_spec.h>

#define G_MAX_ROWS 64
#define G_MAX_INFO 7

/* ---- 基础绘制 ----------------------------------------------------------- */

static void
g_rect (uint32_t color, int x, int y, int w, int h)
{
  if (w <= 0 || h <= 0)
    return;
  UiPortFillRect (x, y, w, h, color);
}

static int
g_isqrt (int n)
{
  int r = 0;

  if (n <= 0)
    return 0;
  while ((r + 1) * (r + 1) <= n)
    r++;
  return r;
}

static void
g_round_rect (uint32_t color, int x, int y, int w, int h, int r)
{
  int i;

  if (w <= 0 || h <= 0)
    return;
  if (r > w / 2)
    r = w / 2;
  if (r > h / 2)
    r = h / 2;
  if (r <= 0) {
    g_rect (color, x, y, w, h);
    return;
  }
  g_rect (color, x, y + r, w, h - 2 * r);
  for (i = 0; i < r; i++) {
    int dy    = r - i;
    int inset = r - g_isqrt (r * r - dy * dy);

    g_rect (color, x + inset, y + i, w - 2 * inset, 1);
    g_rect (color, x + inset, y + h - 1 - i, w - 2 * inset, 1);
  }
}

static uint32_t
g_lerp (uint32_t a, uint32_t b, int t, int n)
{
  uint32_t out = 0;
  int      i;

  for (i = 0; i < 3; i++) {
    int sh = i * 8;
    int ca = (int)((a >> sh) & 0xff);
    int cb = (int)((b >> sh) & 0xff);

    out |= (uint32_t)(ca + (cb - ca) * t / n) << sh;
  }
  return out | 0xFF000000u;
}

static void
g_vgradient (uint32_t top, uint32_t bottom, int x, int y, int w, int h,
             int bands)
{
  int i;
  int band_h;
  int drawn = 0;

  if (w <= 0 || h <= 0)
    return;
  if (bands < 1)
    bands = 1;
  band_h = h / bands;
  if (band_h < 1)
    band_h = 1;

  for (i = 0; i < bands; i++) {
    int bh = (i == bands - 1) ? h - drawn : band_h;

    g_rect (g_lerp (top, bottom, i, (bands > 1) ? (bands - 1) : 1), x,
            y + drawn, w, bh);
    drawn += bh;
    if (drawn >= h)
      break;
  }
}

static void
g_round_rect_grad (uint32_t top, uint32_t bottom, int x, int y, int w, int h,
                   int r)
{
  int i;

  if (w <= 0 || h <= 0)
    return;
  if (r > w / 2)
    r = w / 2;
  if (r > h / 2)
    r = h / 2;

  for (i = 0; i < h; i++) {
    int      inset = 0;
    uint32_t c     = g_lerp (top, bottom, i, (h > 1) ? (h - 1) : 1);

    if (r > 0) {
      int dy = 0;

      if (i < r)
        dy = r - i;
      else if (i >= h - r)
        dy = i - (h - 1 - r);
      if (dy)
        inset = r - g_isqrt (r * r - dy * dy);
    }
    g_rect (c, x + inset, y + i, w - 2 * inset, 1);
  }
}

static void
g_card (int x, int y, int w, int h, int r)
{
  g_round_rect (UI_EDGE, x, y, w, h, r);
  g_round_rect (UI_PANEL, x + 2, y + 2, w - 4, h - 4, r - 2);
}

/* ---- 文本 --------------------------------------------------------------- */

static int
g_utf8 (const char **pp, unsigned int *cp)
{
  const unsigned char *p = (const unsigned char *)*pp;
  unsigned int         c = p[0];
  unsigned int         v;
  int                  n;
  int                  i;

  if (c < 0x80) {
    *cp = c;
    *pp += 1;
    return 1;
  } else if ((c & 0xE0) == 0xC0) {
    n = 1;
    v = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    n = 2;
    v = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    n = 3;
    v = c & 0x07;
  } else {
    *cp = 0xFFFD;
    *pp += 1;
    return 1;
  }
  for (i = 1; i <= n; i++) {
    if ((p[i] & 0xC0) != 0x80) {
      *cp = 0xFFFD;
      *pp += 1;
      return 1;
    }
    v = (v << 6) | (p[i] & 0x3F);
  }
  *cp = v;
  *pp += n + 1;
  return n + 1;
}

static void
g_text (int x, int ytop, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x, ytop, px, fg, s);
}

static void
g_text_v (int x, int top, int h, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x, top + (h - UiPortLineHeight (px)) / 2, px, fg, s);
}

static void
g_text_right (int x_right, int ytop, int px, uint32_t fg, const char *s)
{
  if (s)
    UiPortDrawText (x_right - (int)UiPortTextWidth (s, px), ytop, px, fg, s);
}

static void
g_clip (const char *s, int px, int max_w, char *out, int out_len)
{
  const char *p = s;
  int         w = 0;
  int         n = 0;

  if (!s || out_len <= 0) {
    if (out_len > 0)
      out[0] = '\0';
    return;
  }
  s = UiPortTranslate (s);
  p = s;
  while (*p) {
    const char  *start = p;
    unsigned int cp;
    int          nb  = g_utf8 (&p, &cp);
    int          adv = UiPortAdvance (cp, px);

    if (w + adv > max_w || n + nb >= out_len - 4)
      break;
    memcpy (out + n, start, (size_t)nb);
    n += nb;
    w += adv;
  }
  if (*p) {
    memcpy (out + n, "...", 3);
    n += 3;
  }
  out[n] = '\0';
}

static void
g_paragraph (int x, int ytop, int px, uint32_t fg, int max_w, int max_lines,
             const char *s)
{
  char line[192];
  int  n = 0;
  int  w = 0;
  int  y = ytop;
  int  lines = 0;
  int  gap = 6;

  if (!s)
    return;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      if ((n && (w + adv > max_w)) || (n + nb >= (int)sizeof (line) - 1)) {
        s = start;
      } else {
        memcpy (line + n, start, (size_t)nb);
        n += nb;
        w += adv;
        continue;
      }
    }

    line[n] = '\0';
    if (max_lines > 0 && lines >= max_lines)
      return;
    g_text (x, y, px, fg, line);
    y += UiPortLineHeight (px) + gap;
    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
}

/*
 * 与 g_paragraph() 相同的换行规则，只数行数不绘制。
 * 两处逻辑必须保持一致，否则分页会算错。
 */
static int
g_measure_paragraph (const char *s, int px, int max_w)
{
  int n = 0;
  int w = 0;
  int lines = 0;

  if (!s)
    return 0;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      /* 与 g_paragraph() 的 line[192] 上限一致 */
      if ((n && (w + adv > max_w)) || (n + nb >= 191)) {
        s = start;
      } else {
        n += nb;
        w += adv;
        continue;
      }
    }

    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
  return lines;
}

/* 消息页正文卡：用满标题栏和页脚之间的高度，并算出一页能放多少行。 */
static int
g_message_geometry (UI_LAYOUT *L, int sub_lines, int *card_h, int *max_w,
                    int *cap)
{
  int w = 0;
  int h = 0;
  int top;
  int bottom;
  int lh;
  int gap = 6;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, sub_lines, 0, 0, L);
  if (!L->valid)
    return 0;

  top = L->list_y;
  bottom = L->h - L->ftr_h - L->bottom_gap;
  if (bottom <= top)
    bottom = top + L->list_h;

  if (card_h)
    *card_h = bottom - top;
  if (max_w)
    *max_w = L->w - 2 * L->margin - 2 * L->text_pad;
  if (cap) {
    lh = UiPortLineHeight (UI_PX_BODY);
    if (lh <= 0)
      lh = UI_PX_BODY;
    *cap = (bottom - top - 2 * L->text_pad + gap) / (lh + gap);
    if (*cap < 1)
      *cap = 1;
  }
  return 1;
}

/* ---- 页面骨架 ----------------------------------------------------------- */

static void
g_header (const UI_LAYOUT *L, const char *title, const char *subtitle,
          const char *status)
{
  char clipped[128];
  int  max_w;

  g_vgradient (UI_HDR_TOP, UI_HDR_BOT, 0, 0, L->w, L->hdr_h, UI_HDR_BANDS);
  g_rect (UI_CYAN, 0, L->hdr_h, L->w, UI_CYAN_LINE_H);

  max_w = L->w - 2 * L->margin;
  if (status)
    max_w -= (int)UiPortTextWidth (status, UI_PX_BODY) + L->margin;
  if (max_w < 8 * L->body_px)
    max_w = 8 * L->body_px;

  g_clip (title ? title : "ARMDECK", L->title_px, max_w, clipped,
          sizeof (clipped));
  g_text (L->margin, L->title_y, L->title_px, UI_TEXT, clipped);

  if (subtitle) {
    g_clip (subtitle, UI_PX_BODY, max_w, clipped, sizeof (clipped));
    g_text (L->margin, L->sub_y, UI_PX_BODY, UI_MUTED, clipped);
  }
  if (status)
    g_text_right (L->w - L->margin, L->status_y, UI_PX_BODY, UI_CYAN, status);
}

static void
g_footer (const UI_LAYOUT *L, const char *footer, const char *footer_right)
{
  int top = L->h - L->ftr_h;

  g_rect (UI_FTR, 0, top, L->w, L->ftr_h);
  g_rect (UI_EDGE, 0, top, L->w, 2);
  if (footer)
    g_text_v (L->margin, top, L->ftr_h, UI_PX_BODY, UI_MUTED, footer);
  if (footer_right) {
    int ty = top + (L->ftr_h - UiPortLineHeight (UI_PX_BODY)) / 2;

    g_text_right (L->w - L->margin, ty, UI_PX_BODY, UI_MUTED, footer_right);
  }
}

/* 上下小三角（值框右侧的选择箭头） */
static void
g_tri (uint32_t color, int x, int y, int w, int h, int up)
{
  int i;

  for (i = 0; i < h; i++) {
    int row  = up ? i : (h - 1 - i);
    int half = ((w - 1) * row) / ((h > 1) ? (h - 1) : 1) / 2;

    g_rect (color, x + w / 2 - half, y + i, half * 2 + 1, 1);
  }
}

static void
g_row_clear (const UI_LAYOUT *L, int slot)
{
  int y   = L->row_top + slot * L->pitch;
  int gap = L->pitch - L->row_h;

  g_rect (UI_PANEL, L->list_x + 4, y - gap / 2, L->list_w - 8,
          L->row_h + gap);
}

static void
g_row_paint (const UI_LAYOUT *L, const char *label, const char *value,
             int slot, int is_option, int selected)
{
  char clipped[128];
  int  y      = L->row_top + slot * L->pitch;
  int  gap    = L->pitch - L->row_h;
  int  marker = (L->row_h / 3 < 16) ? (L->row_h / 3) : 16;
  int  lx;
  int  max_w;
  int  reserved = 0;

  if (marker < 6)
    marker = 6;

  if (is_option && selected)
    g_round_rect_grad (UI_SEL_TOP, UI_SEL_BOT, L->list_x + 6, y - gap / 2 + 1,
                       L->list_w - 12, L->row_h + gap - 2, L->row_radius);

  if (is_option) {
    g_rect (selected ? UI_ON_SEL : UI_CYAN, L->list_x + L->text_pad,
            y + (L->row_h - marker) / 2, marker, marker);
    lx = L->list_x + L->text_pad + marker + L->text_pad / 2;
  } else {
    lx = L->list_x + L->text_pad;
  }

  /* 右侧当前值：值 + 上下箭头，无边框（和设置项一致） */
  if (value && value[0]) {
    char vclip[48];
    uint32_t vfg = selected ? UI_ON_SEL : UI_MUTED;
    int  chev_w = 18;
    int  chev_h = 8;
    int  gap    = 3;
    int  vw;
    int  vx;
    int  cy_y;

    g_clip (value, UI_PX_LIST,
            L->list_w / 2 - 2 * L->text_pad - chev_w - gap, vclip,
            sizeof (vclip));
    if (vclip[0]) {
      vw  = (int)UiPortTextWidth (vclip, UI_PX_LIST);
      vx  = L->list_x + L->list_w - L->text_pad - chev_w - gap - vw;
      cy_y = y + (L->row_h - 2 * chev_h - gap) / 2;
      g_text_v (vx, y, L->row_h, UI_PX_LIST, vfg, vclip);
      g_tri (vfg, L->list_x + L->list_w - L->text_pad - chev_w, cy_y,
             chev_w, chev_h, 1);
      g_tri (vfg, L->list_x + L->list_w - L->text_pad - chev_w,
             cy_y + chev_h + gap, chev_w, chev_h, 0);
      reserved = vw + chev_w + gap + L->text_pad;
    }
  }

  max_w = L->list_x + L->list_w - L->text_pad - reserved - lx;
  if (max_w < 0)
    max_w = 0;
  g_clip (label, L->list_px, max_w, clipped, sizeof (clipped));
  g_text_v (lx, y, L->row_h, L->list_px,
            selected ? UI_ON_SEL : (is_option ? UI_TEXT : UI_MUTED), clipped);
}

static void
g_scrollbar (const UI_LAYOUT *L, int first, int visible, int total)
{
  UI_SCROLLBAR sb;

  if (!UiScrollBarGeom (L, first, visible, total, &sb) || !sb.valid)
    return;
  g_rect (UI_EDGE, sb.x, sb.y, sb.w, sb.h);
  g_round_rect (UI_CYAN, sb.x, sb.thumb_y, sb.w, sb.thumb_h,
                (sb.w > 4) ? sb.w / 2 : 2);
}

/* ---- 说明卡 ------------------------------------------------------------- */

static void
g_desc_frame (const UI_LAYOUT *L)
{
  int x;
  int w;

  if (L->desc_w <= 0 || L->desc_h <= 0)
    return;
  x = L->desc_x + L->text_pad;
  w = L->desc_w - 2 * L->text_pad;

  g_card (L->desc_x, L->desc_y, L->desc_w, L->desc_h, L->radius);
  g_text (x, L->desc_y + L->head_y, UI_PX_BODY, UI_CYAN, "说明");
  g_rect (UI_EDGE, x, L->desc_y + L->sep_y, w, 2);
}

/* 取一行（按宽度换行）。返回 1 = 有内容，0 = 结束。 */
static int
g_wrap_line (const char *s, int px, int max_w, char *out, int out_len,
             const char **next)
{
  int n = 0;
  int w = 0;

  if (!s || !*s)
    return 0;

  for (;;) {
    const char  *start = s;
    unsigned int cp;
    int          nb;
    int          adv;

    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
      break;
    }
    nb  = g_utf8 (&s, &cp);
    adv = UiPortAdvance (cp, px);
    if ((n && (w + adv > max_w)) || (n + nb >= out_len - 1)) {
      s = start;
      break;
    }
    memcpy (out + n, start, (size_t)nb);
    n += nb;
    w += adv;
  }
  out[n] = '\0';
  if (next)
    *next = s;
  return 1;
}

/* 说明卡正文：逐行"先清这一行再写"，避免整片卡闪。
 * 支持自动滚动：每 0.5s 下移一行，到底回顶部。 */
#define DESC_MAX_LINES 24
static char g_desc_lines_buf[DESC_MAX_LINES][192];
static int  g_desc_lines;	/* 正文总行数 */
static int  g_desc_cap;		/* 可见行数 */
static int  g_desc_scroll;	/* 当前首行 */

static int
desc_wrap_all (const char *body, int px, int max_w)
{
  const char *p;
  int         n = 0;

  body = UiPortTranslate (body);
  p = body ? body : "";

  while (n < DESC_MAX_LINES &&
         g_wrap_line (p, px, max_w, g_desc_lines_buf[n],
                      sizeof (g_desc_lines_buf[n]), &p))
    n++;
  return n;
}

static void
g_desc_body (const UI_LAYOUT *L, const char *body, const char *footer)
{
  char clipped[128];
  int  x      = L->desc_x + L->text_pad;
  int  w      = L->desc_w - 2 * L->text_pad;
  int  top    = L->desc_y + L->body_top;
  int  bottom = L->desc_y + L->desc_h - L->desc_foot_h;
  int  lh     = UiPortLineHeight (UI_PX_BODY);
  int  step   = lh + 6;
  int  i;

  if (L->desc_w <= 0 || L->desc_h <= 0)
    return;

  g_desc_cap   = (bottom - top) / step;
  if (g_desc_cap < 1)
    g_desc_cap = 1;
  g_desc_lines = desc_wrap_all (body, UI_PX_BODY, w);

  if (g_desc_scroll > g_desc_lines - g_desc_cap)
    g_desc_scroll = 0;
  if (g_desc_scroll < 0)
    g_desc_scroll = 0;

  for (i = 0; i < g_desc_cap; i++) {
    int y = top + i * step;

    g_rect (UI_PANEL, x - 6, y - 3, w + 12, step);
    if (g_desc_scroll + i < g_desc_lines)
      g_text (x, y, UI_PX_BODY, UI_TEXT,
              g_desc_lines_buf[g_desc_scroll + i]);
  }

  /* 底栏：小区域，一次清 + 写；整体上移 6px，避免贴住卡片下边框 */
  {
    int fb = bottom - 6;

    g_rect (UI_PANEL, x - 6, fb, w + 12, L->desc_foot_h);
    g_rect (UI_EDGE, x, fb, w, 2);
    if (footer) {
      g_clip (footer, UI_PX_BODY, w, clipped, sizeof (clipped));
      g_text_v (x, fb + 2, L->desc_foot_h - 6, UI_PX_BODY, UI_MUTED,
                clipped);
    }
  }
}

/* ---- 设备信息卡 --------------------------------------------------------- */

static void
g_info_card (const UI_LAYOUT *L, const char *const *labels,
             const char *const *values, int count)
{
  char clipped[64];
  int  x;
  int  w;
  int  label_w;
  int  i;

  if (L->info_w <= 0 || L->info_h <= 0)
    return;

  g_card (L->info_x, L->info_y, L->info_w, L->info_h, L->radius);
  x = L->info_x + L->text_pad;
  w = L->info_w - 2 * L->text_pad;
  g_text (x, L->info_y + L->head_y, UI_PX_BODY, UI_CYAN, "设备信息");
  g_rect (UI_EDGE, x, L->info_y + L->sep_y, w, 2);

  label_w = 5 * UI_PX_BODY;
  for (i = 0; i < count && i < G_MAX_INFO; i++) {
    int y = L->info_y + L->body_top + i * L->info_pitch;

    if (y + UiPortLineHeight (UI_PX_BODY) > L->info_y + L->info_h - 6)
      break;
    if (labels[i])
      g_text (x, y, UI_PX_BODY, UI_MUTED, labels[i]);
    g_clip (values[i] ? values[i] : "-", UI_PX_BODY, w - label_w, clipped,
            sizeof (clipped));
    g_text (x + label_w, y, UI_PX_BODY, UI_TEXT, clipped);
  }
}

/* ---- 主菜单：整页 / 局部 ------------------------------------------------- */

static int                g_have;
static int                g_count;
static int                g_sel;
static int                g_info_n;
static int                g_sel_src;
static int                g_first;
static const char        *g_labels[G_MAX_ROWS];
static const char        *g_titles[G_MAX_ROWS];
static const char        *g_bodies[G_MAX_ROWS];
static unsigned char      g_enabled[G_MAX_ROWS];
static char               g_values[G_MAX_ROWS][48];
static char               g_title[64];
static char               g_subtitle[64];
static char               g_status_txt[64];
static char               g_footer_txt[128];
static char               g_footer_right[128];
static char               g_info_l[G_MAX_INFO][24];
static char               g_info_v[G_MAX_INFO][48];

static int
g_same_str (const char *a, const char *b)
{
  return strncmp (a ? a : "", b ? b : "", 63) == 0;
}

static int
g_same_rows (const char *const *labels, const char *const *titles,
             const char *const *bodies, const char *const *values,
             const unsigned char *enabled, int n)
{
  int i;

  if (n != g_count)
    return 0;
  for (i = 0; i < n; i++) {
    if (labels[i] != g_labels[i] || titles[i] != g_titles[i] ||
        bodies[i] != g_bodies[i] ||
        !g_same_str (values ? values[i] : "", g_values[i]) ||
        (unsigned char)(enabled ? enabled[i] : 1) != g_enabled[i])
      return 0;
  }
  return 1;
}

static int
g_same_info (const char *const *labels, const char *const *values, int n)
{
  int i;

  if (n != g_info_n)
    return 0;
  for (i = 0; i < n; i++) {
    if (!g_same_str(labels[i], g_info_l[i]) ||
        !g_same_str(values[i], g_info_v[i]))
      return 0;
  }
  return 1;
}

static void
g_cache_info (const char *const *labels, const char *const *values, int n)
{
  int i;

  /* 存完整字符串：比较用的必须和入参一致，截断会导致永远"不相等"→整屏重画 */
  for (i = 0; i < n && i < G_MAX_INFO; i++) {
    strncpy (g_info_l[i], labels[i] ? labels[i] : "", sizeof (g_info_l[i]) - 1);
    g_info_l[i][sizeof (g_info_l[i]) - 1] = '\0';
    strncpy (g_info_v[i], values[i] ? values[i] : "", sizeof (g_info_v[i]) - 1);
    g_info_v[i][sizeof (g_info_v[i]) - 1] = '\0';
  }
  g_info_n = n;
}

/* ---- 对外入口 ----------------------------------------------------------- */

void
UiRenderMenuEx (const char *title, const char *subtitle, const char *status,
                const char *footer, const char *footer_right, int sel,
                const char *const *labels, const char *const *titles,
                const char *const *bodies, const char *const *values,
                const unsigned char *enabled,
                const char *const *info_labels,
                const char *const *info_values, int info_count, int count)
{
  UI_PAGE     page;
  UI_ROW      rows[G_MAX_ROWS];
  UI_LAYOUT   L;
  UI_ROWS     R;
  int         w = 0;
  int         h = 0;
  int         n = 0;
  int         oi = 0;
  int         osel = 0;
  int         first;
  int         partial = 0;
  int         i;
  const char *row_values[G_MAX_ROWS];

  if (!labels || count <= 0)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;
  if (info_count > G_MAX_INFO)
    info_count = G_MAX_INFO;
  if (info_count < 0)
    info_count = 0;

  UiPortGetScreen (&w, &h);
  if (w <= 0 || h <= 0)
    return;

  for (i = 0; i < count; i++) {
    int on;

    if (!labels[i])
      continue;
    on = enabled ? enabled[i] : 1;

    rows[n].label = labels[i];
    rows[n].desc  = bodies ? bodies[i] : 0;
    row_values[n] = values ? values[i] : 0;
    rows[n].color = UI_CYAN;
    rows[n].kind  = on ? UI_ROW_OPTION : UI_ROW_TEXT;
    if (on) {
      if (i == sel)
        osel = oi;
      oi++;
    }
    n++;
  }
  if (n == 0)
    return;

  memset (&page, 0, sizeof (page));
  page.title      = title;
  page.subtitle   = subtitle;
  page.rows       = rows;
  page.row_count  = n;
  page.sel        = osel;
  page.title_px   = UI_PX_TITLE;

  UiLayoutCompute (w, h, UI_PX_TITLE, subtitle ? 1 : 0, n, info_count > 0, &L);
  if (!L.valid)
    return;
  UiRowsCollect (&page, &R);
  first = UiWindowClamp (0, L.visible, R.display_count,
                         UiRowsOptionToDisplayRow (&R, osel));

  if (g_have && g_same_str (title, g_title) &&
      g_same_str (subtitle, g_subtitle) && g_same_str (status, g_status_txt) &&
      g_same_str (footer, g_footer_txt) &&
      g_same_str (footer_right, g_footer_right) &&
      g_first == first && g_same_info (info_labels, info_values, info_count) &&
      g_same_rows (labels, titles, bodies, values, enabled, n))
    partial = 1;

  UiPortFlipRequest (!partial);
  UiPortFrameBegin ();

  if (partial) {
    if (osel != g_sel) {
      g_desc_scroll = 0;
      int old_slot = (g_sel >= 0) ? UiRowsOptionToDisplayRow (&R, g_sel) - first
                                  : -1;
      /* osel 是"可选项序号"，显示行号要经过映射（中间有不可选行） */
      int new_slot = (osel >= 0)
                         ? UiRowsOptionToDisplayRow (&R, osel) - first
                         : -1;

      /* 先把两条行带都清掉，再分别画：避免相邻行带互相覆盖留残影 */
      if (old_slot >= 0 && old_slot < L.visible)
        g_row_clear (&L, old_slot);
      if (new_slot >= 0 && new_slot < L.visible && new_slot != old_slot)
        g_row_clear (&L, new_slot);
      if (old_slot >= 0 && old_slot < L.visible) {
        int dr = first + old_slot;

        g_row_paint (&L, rows[R.row_menu[dr]].label,
                     row_values[R.row_menu[dr]], old_slot,
                     R.row_option[dr] >= 0, 0);
      }
      if (new_slot >= 0 && new_slot < L.visible) {
        int dr = first + new_slot;

        g_row_paint (&L, rows[R.row_menu[dr]].label,
                     row_values[R.row_menu[dr]], new_slot,
                     R.row_option[dr] >= 0, 1);
      }

      g_desc_body (&L, (sel >= 0 && sel < count && bodies) ? bodies[sel] : 0,
                   (sel >= 0 && sel < count && titles) ? titles[sel] : 0);
      g_scrollbar (&L, first, L.visible, R.display_count);
    }
  } else {
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, footer_right);
    g_card (L.list_x, L.list_y, L.list_w, L.list_h, L.radius);

    for (i = 0; i < L.visible; i++) {
      int dr  = first + i;
      int opt = R.row_option[dr];

      g_row_clear (&L, i);
      g_row_paint (&L, rows[R.row_menu[dr]].label,
                   row_values[R.row_menu[dr]], i, opt >= 0, opt == osel);
    }

    g_desc_frame (&L);
    g_desc_body (&L, (sel >= 0 && sel < count && bodies) ? bodies[sel] : 0,
                 (sel >= 0 && sel < count && titles) ? titles[sel] : 0);
    if (info_count > 0)
      g_info_card (&L, info_labels, info_values, info_count);
    g_scrollbar (&L, first, L.visible, R.display_count);
  }

  UiPortFrameEnd ();

  /* 缓存这一帧 */
  g_count = n;
  g_sel   = osel;
  g_sel_src = sel;
  g_first = first;
  for (i = 0; i < n; i++) {
    g_labels[i]  = labels[i];
    g_titles[i]  = titles[i];
    g_bodies[i]  = bodies[i];
    g_enabled[i] = (unsigned char)(enabled ? enabled[i] : 1);
    g_values[i][0] = '\0';
    if (values && values[i])
      strncpy (g_values[i], values[i], sizeof (g_values[i]) - 1);
  }
  g_title[0] = '\0';
  if (title)
    strncpy (g_title, title, sizeof (g_title) - 1);
  g_subtitle[0] = '\0';
  if (subtitle)
    strncpy (g_subtitle, subtitle, sizeof (g_subtitle) - 1);
  g_status_txt[0] = '\0';
  if (status)
    strncpy (g_status_txt, status, sizeof (g_status_txt) - 1);
  g_footer_txt[0] = '\0';
  if (footer)
    strncpy (g_footer_txt, footer, sizeof (g_footer_txt) - 1);
  g_footer_right[0] = '\0';
  if (footer_right)
    strncpy (g_footer_right, footer_right, sizeof (g_footer_right) - 1);
  g_cache_info (info_labels, info_values, info_count);
  g_have = 1;
}

void
UiRenderMenu (const char *title, const char *subtitle, const char *status,
              const char *footer, const char *footer_right, int sel,
              const char *const *labels, const char *const *titles,
              const char *const *bodies, const unsigned char *enabled,
              const char *const *info_labels, const char *const *info_values,
              int info_count, int count)
{
  UiRenderMenuEx (title, subtitle, status, footer, footer_right, sel, labels,
                  titles, bodies, 0, enabled, info_labels, info_values,
                  info_count, count);
}

void
UiRenderInvalidate (void)
{
  g_have = 0;
}

/* ---- 通用选择页（设定机型等） -------------------------------------------- */

/* ---- 通用选择页（局部重绘，与主菜单同一套策略） ------------------------ */

static int           p_have;
static int           p_sel;
static int           p_count;
static int           p_first;
static char          p_title[64];
static char          p_sub[64];
static char          p_status[64];
static char          p_footer[128];
static char          p_note[128];
static const char   *p_labels[G_MAX_ROWS];
static const char   *p_bodies[G_MAX_ROWS];

static int
p_same_str (const char *a, const char *b)
{
  return strncmp (a ? a : "", b ? b : "", 63) == 0;
}

static int
p_same_labels (const char *const *labels, const char *const *bodies, int count)
{
  int i;

  if (count != p_count)
    return 0;
  for (i = 0; i < count; i++)
    if (labels[i] != p_labels[i] || (bodies ? bodies[i] : 0) != p_bodies[i])
      return 0;
  return 1;
}

static void
p_put_str (char *dst, int len, const char *src)
{
  dst[0] = '\0';
  if (src)
    strncpy (dst, src, len - 1);
}

/* 选择页右侧滚动条；局部重绘行时也必须重画，否则会被行清屏擦掉。 */
static void
p_scrollbar (const UI_LAYOUT *L, int x, int cw, int first, int visible,
             int count)
{
  int track_x;
  int track_y;
  int track_h;
  int thumb_h;
  int thumb_y;

  if (count <= visible)
    return;

  track_x = x + cw - 10;
  track_y = L->list_y + L->list_pad;
  track_h = visible * L->pitch - (L->pitch - L->row_h);
  thumb_h = track_h * visible / count;
  thumb_y = track_y + (track_h - thumb_h) * first / (count - visible);
  if (thumb_h < 12)
    thumb_h = 12;

  g_rect (UI_EDGE, track_x, track_y, 4, track_h);
  g_round_rect (UI_CYAN, track_x, thumb_y, 4, thumb_h, 2);
}

static void
p_row (const UI_LAYOUT *L, int x, int cw, const char *label, int slot,
       int selected)
{
  char clipped[128];
  int  y   = L->list_y + L->list_pad + slot * L->pitch;
  int  gap = L->pitch - L->row_h;
  int  mh  = 14;

  g_rect (UI_PANEL, x + 4, y - gap / 2, cw - 8, L->row_h + gap);
  if (selected)
    g_round_rect_grad (UI_SEL_TOP, UI_SEL_BOT, x + 6, y - gap / 2 + 1,
                       cw - 12, L->row_h + gap - 2, L->row_radius);

  g_rect (selected ? UI_ON_SEL : UI_CYAN, x + L->text_pad,
          y + (L->row_h - mh) / 2, mh, mh);
  g_clip (label, UI_PX_LIST, cw - 2 * L->text_pad - mh - L->text_pad, clipped,
          sizeof (clipped));
  g_text_v (x + L->text_pad + mh + L->text_pad / 2, y, L->row_h, UI_PX_LIST,
            selected ? UI_ON_SEL : UI_TEXT, clipped);
}

void
UiRenderPick2 (const char *title, const char *subtitle, const char *status,
               const char *footer, const char *note, const char *const *labels,
               const char *const *bodies, int count, int sel)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;
  int       i;
  int       visible;
  int       first;
  int       x;
  int       cw;
  int       full;
  int       redraw = 0;

  if (!labels || count <= 0)
    return;
  if (count > G_MAX_ROWS)
    count = G_MAX_ROWS;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, subtitle ? 1 : 0, count, 0, &L);
  if (!L.valid)
    return;

  if (bodies) {
    x  = L.list_x;
    cw = L.list_w;
  } else {
    x  = L.margin;
    cw = L.w - 2 * L.margin;
  }
  visible = (L.list_h - 2 * L.list_pad) / L.pitch;
  if (visible < 1)
    visible = 1;
  if (visible > count)
    visible = count;

  if (sel < 0)
    sel = 0;
  if (sel >= count)
    sel = count - 1;
  first = sel - visible / 2;
  if (first < 0)
    first = 0;
  if (first > count - visible)
    first = count - visible;

  full = !p_have || !p_same_str (title, p_title) ||
         !p_same_str (subtitle, p_sub) || !p_same_str (status, p_status) ||
         !p_same_str (footer, p_footer) ||
         !p_same_str (note, p_note) || !p_same_labels (labels, bodies, count) ||
         first != p_first;

  if (!full && sel == p_sel)
    return; /* 没有任何变化：不画、不提交 */

  UiPortFlipRequest (full);
  UiPortFrameBegin ();

  if (!full) {
    /* 只重画旧/新两行（有说明卡时再重画说明正文） */
    int old_slot = (p_sel >= 0) ? p_sel - p_first : -1;
    int new_slot = (sel >= 0) ? sel - first : -1;

    if (old_slot >= 0 && old_slot < visible)
      p_row (&L, x, cw, labels[first + old_slot], old_slot, 0);
    if (new_slot >= 0 && new_slot < visible)
      p_row (&L, x, cw, labels[first + new_slot], new_slot, 1);
    if (bodies)
      g_desc_body (&L, bodies[sel], note);
    p_scrollbar (&L, x, cw, first, visible, count);
  } else {
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, 0);
    if (bodies) {
      g_card (L.list_x, L.list_y, L.list_w, L.list_h, L.radius);
      for (i = 0; i < visible; i++)
        p_row (&L, L.list_x, L.list_w, labels[first + i], i, first + i == sel);
      g_desc_frame (&L);
      g_desc_body (&L, bodies[sel], note);
    } else {
      g_card (x, L.list_y, cw, L.list_h, L.radius);
      for (i = 0; i < visible; i++)
        p_row (&L, x, cw, labels[first + i], i, first + i == sel);
      if (note) {
        int  ny = L.list_y + L.list_h - L.desc_foot_h;
        char clipped[128];

        g_rect (UI_PANEL, x + L.text_pad - 6, ny, cw - 2 * L.text_pad + 12,
                L.desc_foot_h);
        g_rect (UI_EDGE, x + L.text_pad, ny, cw - 2 * L.text_pad, 2);
        g_clip (note, UI_PX_BODY, cw - 2 * L.text_pad, clipped,
                sizeof (clipped));
        g_text_v (x + L.text_pad, ny + 2, L.desc_foot_h - 2, UI_PX_BODY,
                  UI_MUTED, clipped);
      }
    }
    p_scrollbar (&L, x, cw, first, visible, count);
  }

  UiPortFrameEnd ();

  p_have = 1;
  g_have = 0;	/* 选择页覆盖过主菜单，下次回主菜单整页重画 */
  p_sel  = sel;
  p_count = count;
  p_first = first;
  p_put_str (p_title, sizeof (p_title), title);
  p_put_str (p_sub, sizeof (p_sub), subtitle);
  p_put_str (p_status, sizeof (p_status), status);
  p_put_str (p_footer, sizeof (p_footer), footer);
  p_put_str (p_note, sizeof (p_note), note);
  for (i = 0; i < count; i++)
    p_labels[i] = labels[i];
  for (i = 0; i < count; i++)
    p_bodies[i] = bodies ? bodies[i] : 0;
}

void
UiRenderPickInvalidate (void)
{
  p_have = 0;
}

void
UiRenderPick (const char *title, const char *subtitle, const char *footer,
              const char *note, const char *const *labels, int count, int sel)
{
  UiRenderPick2 (title, subtitle, 0, footer, note, labels, 0, count, sel);
}

/* ---- 消息页 ------------------------------------------------------------- */

/* 从 first 行开始绘制，最多 max_lines 行；返回正文总视觉行数。 */
static int
g_paragraph_scrolled (int x, int ytop, int px, uint32_t fg, int max_w,
                      int max_lines, int first, const char *s)
{
  char line[192];
  int  n = 0;
  int  w = 0;
  int  y = ytop;
  int  lines = 0;
  int  drawn = 0;
  int  gap = 6;

  if (!s)
    return 0;

  s = UiPortTranslate (s);

  for (;;) {
    if (!*s || *s == '\n') {
      if (*s == '\n')
        s++;
    } else {
      const char  *start = s;
      unsigned int cp;
      int          nb  = g_utf8 (&s, &cp);
      int          adv = UiPortAdvance (cp, px);

      if ((n && (w + adv > max_w)) || (n + nb >= (int)sizeof (line) - 1)) {
        s = start;
      } else {
        memcpy (line + n, start, (size_t)nb);
        n += nb;
        w += adv;
        continue;
      }
    }

    line[n] = '\0';
    if ((lines >= first) && (drawn < max_lines)) {
      g_text (x, y, px, fg, line);
      y += UiPortLineHeight (px) + gap;
      drawn++;
    }
    lines++;
    n = 0;
    w = 0;
    if (!*s)
      break;
  }
  return lines;
}

/* 消息页右侧滚动条：只有正文超过可见行数时才画。 */
static void
g_message_scrollbar (const UI_LAYOUT *L, int card_h, int first, int visible,
                     int total)
{
  int bar_w;
  int x;
  int track_y;
  int track_h;
  int thumb_h;
  int thumb_y;
  int max_first;

  if (total <= visible || visible <= 0)
    return;

  bar_w = (L->text_pad / 5 > 4) ? (L->text_pad / 5) : 4;
  x = L->margin + (L->w - 2 * L->margin) -
      ((L->text_pad / 2 > 10) ? (L->text_pad / 2) : 10);
  track_y = L->list_y + L->text_pad;
  track_h = card_h - 2 * L->text_pad;
  if (track_h < 8)
    return;

  thumb_h = track_h * visible / total;
  if (thumb_h < 2 * UI_PX_BODY / 3)
    thumb_h = 2 * UI_PX_BODY / 3;
  if (thumb_h > track_h)
    thumb_h = track_h;

  max_first = total - visible;
  thumb_y = track_y;
  if (max_first > 0)
    thumb_y += (track_h - thumb_h) * first / max_first;

  g_rect (UI_EDGE, x, track_y, bar_w, track_h);
  g_round_rect (UI_CYAN, x, thumb_y, bar_w, thumb_h, bar_w / 2);
}

void
UiRenderMessage (const char *title, const char *subtitle, const char *status,
                 const char *message, const char *footer)
{
  UI_LAYOUT L;
  int       card_h = 0;
  int       max_w = 0;
  int       cap = 0;

  if (!g_message_geometry (&L, subtitle ? 1 : 0, &card_h, &max_w, &cap))
    return;

  UiPortFlipRequest (1);
  UiPortFrameBegin ();
  g_rect (UI_BG, 0, 0, L.w, L.h);
  g_header (&L, title, subtitle, status);
  g_footer (&L, footer, 0);
  g_card (L.margin, L.list_y, L.w - 2 * L.margin, card_h, L.radius);
  g_paragraph (L.margin + L.text_pad, L.list_y + L.text_pad, UI_PX_BODY,
               UI_TEXT, max_w, cap, message);
  UiPortFrameEnd ();

  g_have = 0;
  p_have = 0;	/* 消息页覆盖过选择页，下次选择页整页重画 */
}

void
UiRenderMessageScroll (const char *title, const char *subtitle,
                       const char *status, const char *message, int first,
                       int full_redraw, const char *footer, int *out_total,
                       int *out_visible)
{
  UI_LAYOUT L;
  int       card_h = 0;
  int       max_w = 0;
  int       cap = 0;
  int       total;
  int       cr;

  if (!g_message_geometry (&L, subtitle ? 1 : 0, &card_h, &max_w, &cap)) {
    if (out_total)
      *out_total = 0;
    if (out_visible)
      *out_visible = 0;
    return;
  }

  total = g_measure_paragraph (message, UI_PX_BODY, max_w);
  if (first < 0)
    first = 0;
  if (total > cap) {
    if (first > total - cap)
      first = total - cap;
  } else {
    first = 0;
  }

  UiPortFlipRequest (full_redraw);
  UiPortFrameBegin ();
  if (full_redraw) {
    g_rect (UI_BG, 0, 0, L.w, L.h);
    g_header (&L, title, subtitle, status);
    g_footer (&L, footer, 0);
    g_card (L.margin, L.list_y, L.w - 2 * L.margin, card_h, L.radius);
  } else {
    /* 单缓冲：滚动时只重画卡片内部，头栏/页脚/边框保持不动。 */
    cr = L.radius - 2;
    if (cr < 0)
      cr = 0;
    g_round_rect (UI_PANEL, L.margin + 2, L.list_y + 2,
                  L.w - 2 * L.margin - 4, card_h - 4, cr);
  }
  g_paragraph_scrolled (L.margin + L.text_pad, L.list_y + L.text_pad,
                        UI_PX_BODY, UI_TEXT, max_w, cap, first, message);
  g_message_scrollbar (&L, card_h, first, (total < cap) ? total : cap, total);
  UiPortFrameEnd ();

  if (out_total)
    *out_total = total;
  if (out_visible)
    *out_visible = (total < cap) ? total : cap;

  g_have = 0;
  p_have = 0;	/* 消息页覆盖过选择页，下次选择页整页重画 */
}

/* 0.5s 一步：下移一行，到底回顶部并只重画说明正文。 */
void
UiRenderDescScrollStep (void)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;

  if (!g_have || g_desc_lines <= g_desc_cap)
    return;

  /* flip 模式下不能只画说明正文（另一块缓冲会不同步）：整帧重画 */
  if (UiPortFlipEnabled ()) {
    const char   *labels[G_MAX_ROWS];
    const char   *titles[G_MAX_ROWS];
    const char   *bodies[G_MAX_ROWS];
    const char   *values[G_MAX_ROWS];
    const char   *info_l[G_MAX_INFO];
    const char   *info_v[G_MAX_INFO];
    unsigned char enabled[G_MAX_ROWS];
    int           i;

    for (i = 0; i < g_count; i++) {
      labels[i] = g_labels[i];
      titles[i] = g_titles[i];
      bodies[i] = g_bodies[i];
      values[i] = g_values[i][0] ? g_values[i] : 0;
      enabled[i] = g_enabled[i];
    }
    for (i = 0; i < g_info_n && i < G_MAX_INFO; i++) {
      info_l[i] = g_info_l[i];
      info_v[i] = g_info_v[i];
    }

    g_desc_scroll++;
    if (g_desc_scroll > g_desc_lines - g_desc_cap)
      g_desc_scroll = 0;

    UiRenderMenuEx (g_title, g_subtitle, g_status_txt, g_footer_txt,
                    g_footer_right, g_sel_src, labels, titles, bodies, values,
                    enabled, info_l, info_v, g_info_n, g_count);
    return;
  }

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, g_subtitle[0] ? 1 : 0, g_count,
                   g_info_n > 0, &L);
  if (!L.valid)
    return;

  g_desc_scroll++;
  if (g_desc_scroll > g_desc_lines - g_desc_cap)
    g_desc_scroll = 0;

  UiPortFlipRequest (0);
  UiPortFrameBegin ();
  g_desc_body (&L, g_bodies[g_sel_src], g_titles[g_sel_src]);
  UiPortFrameEnd ();
}


/* ---- 居中覆盖卡（fastboot / USB 传输提示，不整页重画） ------------------ */

void
UiRenderOverlay (const char *title, const char *body)
{
  UI_LAYOUT L;
  int       w = 0;
  int       h = 0;
  int       cw, ch, cx, cy;

  UiPortGetScreen (&w, &h);
  UiLayoutCompute (w, h, UI_PX_TITLE, 0, 0, 0, &L);
  if (!L.valid)
    return;

  cw = w * 3 / 5;
  ch = h / 3;
  if (cw < 320)
    cw = 320;
  if (ch < 160)
    ch = 160;
  cx = (w - cw) / 2;
  cy = (h - ch) / 2;

  UiPortFlipRequest (0);
  UiPortFrameBegin ();
  g_card (cx, cy, cw, ch, L.radius);
  if (title)
    g_text (cx + L.text_pad, cy + L.head_y, UI_PX_BODY, UI_CYAN, title);
  g_rect (UI_EDGE, cx + L.text_pad, cy + L.head_y + L.body_px + 4,
          cw - 2 * L.text_pad, 2);
  g_paragraph (cx + L.text_pad, cy + L.head_y + L.body_px + 12, UI_PX_BODY,
               UI_TEXT, cw - 2 * L.text_pad, 6, body);
  UiPortFrameEnd ();

  /* 下面是菜单，不需要让渲染层下次整页重画 */
}
