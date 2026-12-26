/**
  @file ui_core.c

  菜单项核心：布局 / 行收集 / 选择移动 / 滚动窗口 / 滚动条几何 / 命中映射。

  纯算术实现。只用到 <stdint.h> 和 ui_string.h，不画像素，不调用 UiPort*，
  不依赖 EDK2 / MTK / libc。行为与 ABL b417 的 ArmdeckUiRender.c 对齐：

    UiLayoutCompute   <-> UiComputeLayout
    UiListCapacity    <-> ArmdeckUiListCapacity
    UiRowsCollect     <-> ArmdeckUiMenuShow 里的 mRowMenu[]/mRowOption[]
    UiSelStep         <-> 可选项序号 +1/-1（TEXT 行不参与）
    UiWindowClamp     <-> UiListBegin / ArmdeckUiHighlightRows 的 Top
    UiScrollBarGeom   <-> UiDrawScrollBarRange
**/

#include "ui_core.h"
#include "ui_string.h"

/* ---- 小工具 ------------------------------------------------------------- */

static void
UiZeroMem (void *ptr, unsigned int len)
{
  unsigned char *p = (unsigned char *)ptr;
  unsigned int   i;

  for (i = 0; i < len; i++) {
    p[i] = 0;
  }
}

static int
UiMinInt (int a, int b)
{
  return (a < b) ? a : b;
}

static int
UiMaxInt (int a, int b)
{
  return (a > b) ? a : b;
}

/* 与 ABL 的 UiClamp 完全一致：High < Low 时返回 High（不是 Low）。 */
static int
UiClampInt (int value, int low, int high)
{
  if (high < low) {
    return high;
  }
  if (value < low) {
    return low;
  }
  if (value > high) {
    return high;
  }
  return value;
}

/* 短边/长边 × 万分比 → 像素，四舍五入。 */
static int
UiRatio (int base, int permyriad)
{
  return (int)(((int64_t)base * (int64_t)permyriad + 5000) / 10000);
}

/* ---- 布局 --------------------------------------------------------------- */

void
UiLayoutCompute (int w, int h, int title_px, int sub_lines, int rows,
                 int have_info, UI_LAYOUT *out)
{
  int short_edge;
  int pad;
  int margin;
  int hdr_h;
  int ftr_h;
  int content_gap;
  int bottom_gap;
  int card_gap_x;
  int card_gap_y;
  int row_gap;
  int text_pad;
  int list_pad;
  int row_pad_v;
  int list_gap;
  int min_pitch;
  int head_gap;
  int block_h;
  int avail;
  int desc_w;
  int list_w;
  int right_x;
  int desc_h;
  int rest;

  if (out == 0) {
    return;
  }
  UiZeroMem (out, (unsigned int)sizeof (*out));
  if ((w <= 0) || (h <= 0)) {
    return;
  }

  out->valid      = 1;
  out->w          = w;
  out->h          = h;
  out->short_edge = UiMinInt (w, h);

  if (title_px < UI_PX_BODY) {
    title_px = UI_PX_BODY;
  }
  if (sub_lines < 0) {
    sub_lines = 0;
  }
  if (sub_lines > 2) {
    sub_lines = 2;
  }

  short_edge = out->short_edge;
  pad        = UiMaxInt (4, UiRatio (short_edge, UI_PCT_PAD));
  margin     = UiMaxInt (16, UiRatio (short_edge, UI_PCT_MARGIN));

  /* 头栏 = 上下留白 + 标题 + N 行副标 + N 个行距；不低于设计比例。 */
  head_gap = UiMaxInt (4, margin / 5);
  hdr_h = UiMaxInt (2 * pad + title_px + sub_lines * (UI_PX_BODY + head_gap),
                    UiRatio (short_edge, UI_PCT_HDR));
  ftr_h = UiMaxInt (UI_PX_BODY + 2 * pad,
                    UiRatio (short_edge, UI_PCT_FTR));

  content_gap = UiMaxInt (2 * pad, UiRatio (short_edge, UI_PCT_CONTENT_GAP));
  bottom_gap  = UiMaxInt (2 * pad, UiRatio (short_edge, UI_PCT_BOTTOM_GAP));
  card_gap_x  = UiMaxInt (2 * pad, UiRatio (short_edge, UI_PCT_CARD_GAP));
  card_gap_y  = UiMaxInt (2 * pad, UiRatio (short_edge, UI_PCT_CARD_GAP_V));

  row_gap  = UiMaxInt (UI_ROW_GAP_MIN, UiRatio (short_edge, UI_PCT_ROW_GAP));
  text_pad = UiMaxInt (UI_TEXT_PAD_MIN, UiRatio (short_edge, UI_PCT_TEXT_PAD));
  list_pad = UiMaxInt (UI_LIST_PAD_MIN, UiRatio (short_edge, UI_PCT_LIST_PAD));

  row_pad_v = UiMaxInt (4, UiRatio (short_edge, UI_PCT_ROW_PAD_V));
  list_gap  = UiClampInt (UiRatio (short_edge, UI_PCT_LIST_GAP),
                          UI_LIST_GAP_MIN, UI_LIST_GAP_MAX);

  /* b410/b417: 行高、行距固定；行数放不下只滚动，不压缩行距。 */
  out->row_h = UI_PX_LIST + 2 * row_pad_v;
  min_pitch  = UI_PX_LIST + 2 * UiMaxInt (UI_ROW_PAD_MIN, row_gap / 2);
  out->pitch = UiClampInt (out->row_h + list_gap, min_pitch, UI_ROW_PITCH_MAX);

  out->margin      = margin;
  out->pad         = pad;
  out->hdr_h       = hdr_h;
  out->ftr_h       = ftr_h;
  out->content_gap = content_gap;
  out->bottom_gap  = bottom_gap;
  out->card_gap_x  = card_gap_x;
  out->card_gap_y  = card_gap_y;
  out->row_gap     = row_gap;
  out->text_pad    = text_pad;
  out->list_pad    = list_pad;

  out->line_pitch  = UI_PX_BODY + UiMaxInt (4, UiRatio (short_edge, UI_PCT_LINE_PITCH));
  out->info_pitch  = UI_PX_BODY + UiMaxInt (6, UiRatio (short_edge, UI_PCT_INFO_PITCH));
  out->desc_foot_h = UI_PX_BODY + UiMaxInt (8, UiRatio (short_edge, UI_PCT_DESC_FOOT));
  out->radius      = UiClampInt (UiRatio (short_edge, UI_PCT_CARD_RADIUS), 8, 28);
  out->row_radius  = UiClampInt (UiRatio (short_edge, UI_PCT_ROW_RADIUS), 6, 24);

  /* 卡片标题 / 分隔线 / 正文的纵向节奏，由字体行高推出来。 */
  out->head_y   = text_pad * 5 / 8;
  out->sep_y    = UiMaxInt (2 * text_pad, out->head_y + UI_PX_BODY + 4);
  out->body_top = out->sep_y + UiMaxInt (6, text_pad / 2);

  out->title_px = title_px;
  out->body_px  = UI_PX_BODY;
  out->list_px  = UI_PX_LIST;

  if (w >= h) {
    /* 横屏：左列表 + 右列（说明卡在上，信息卡在下）。 */
    out->list_x = margin;
    out->list_y = hdr_h + content_gap;
    avail = (h > out->list_y + ftr_h + bottom_gap)
                ? (h - out->list_y - ftr_h - bottom_gap)
                : (4 * UI_PX_LIST);
    out->list_h = avail;

    desc_w = UiClampInt (UiRatio (w, UI_PCT_DESC_W),
                         4 * UI_PX_BODY, w / 2);
    list_w = (w > 2 * margin + card_gap_x + desc_w)
                 ? (w - 2 * margin - card_gap_x - desc_w)
                 : 0;
    if (list_w < 8 * UI_PX_BODY) {
      list_w = 8 * UI_PX_BODY;
      desc_w = (w > 2 * margin + card_gap_x + list_w)
                   ? (w - 2 * margin - card_gap_x - list_w)
                   : desc_w;
    }
    out->list_w = list_w;

    right_x     = out->list_x + out->list_w + card_gap_x;
    out->desc_x = right_x;
    out->desc_y = out->list_y;
    out->desc_w = (w > right_x + margin) ? (w - right_x - margin) : desc_w;

    if (have_info) {
      /* 右列不随列表卡缩小：说明卡 + 信息卡填满可用高度。 */
      desc_h = UiRatio (avail, UI_PCT_DESC_H);
      desc_h = UiClampInt (desc_h, 3 * UI_PX_BODY + out->desc_foot_h,
                           avail - card_gap_y);
      out->info_x = right_x;
      out->info_w = out->desc_w;
      out->info_y = out->desc_y + desc_h + card_gap_y;
      out->info_h = (avail > desc_h + card_gap_y)
                        ? (avail - desc_h - card_gap_y)
                        : (2 * UI_PX_BODY);
    } else {
      desc_h = avail;
      desc_h = UiClampInt (desc_h, 3 * UI_PX_BODY + out->desc_foot_h, avail);
      out->info_x = 0;
      out->info_w = 0;
      out->info_y = 0;
      out->info_h = 0;
    }
    out->desc_h = desc_h;
  } else {
    /* 竖屏：列表在上；说明卡 / 信息卡在下面按剩余高度分块。 */
    out->list_x = margin;
    out->list_y = hdr_h + content_gap;
    out->list_w = (w > 2 * margin) ? (w - 2 * margin) : w;

    avail = (h > out->list_y + ftr_h + bottom_gap)
                ? (h - out->list_y - ftr_h - bottom_gap)
                : (4 * UI_PX_LIST);
    out->list_h = UiRatio (avail, UI_PCT_LIST_H);
    out->list_h = UiClampInt (out->list_h, 4 * UI_PX_LIST, avail);

    out->desc_x = out->list_x;
    out->desc_w = out->list_w;
    out->desc_y = out->list_y + out->list_h + card_gap_y;

    rest = (h > out->desc_y + ftr_h + bottom_gap)
               ? (h - out->desc_y - ftr_h - bottom_gap)
               : 0;

    if (have_info) {
      desc_h = (rest > card_gap_y) ? ((rest - card_gap_y) / 2)
                                   : (3 * UI_PX_BODY);
      out->info_x = out->desc_x;
      out->info_w = out->desc_w;
      out->info_y = out->desc_y + desc_h + card_gap_y;
      out->info_h = (rest > desc_h + card_gap_y)
                        ? (rest - desc_h - card_gap_y)
                        : (2 * UI_PX_BODY);
    } else {
      desc_h = rest;
      out->info_x = 0;
      out->info_w = 0;
      out->info_y = 0;
      out->info_h = 0;
    }
    out->desc_h = UiClampInt (desc_h, 3 * UI_PX_BODY + out->desc_foot_h,
                              (rest != 0) ? rest : (3 * UI_PX_BODY));
  }

  out->row_top = out->list_y + out->list_pad;

  /* 标题 / 副标题 / 状态文字 / 页脚：与 ABL UiPageBeginEx 一致。 */
  block_h    = title_px + sub_lines * UI_PX_BODY + sub_lines * head_gap;
  out->title_y = (hdr_h > block_h) ? ((hdr_h - block_h) / 2) : 4;
  out->sub_y   = out->title_y + title_px + head_gap;
  out->sub2_y  = out->sub_y + UI_PX_BODY + head_gap;
  out->status_y = out->title_y;
  if (title_px > UI_PX_BODY) {
    out->status_y += (title_px - UI_PX_BODY) / 2;
  }
  out->footer_y = h - ftr_h + (ftr_h - UI_PX_BODY) / 2;

  /* 行数 → 可见行数（初始窗口从 0 开始；sel 夹取交给 UiWindowClamp）。 */
  out->rows = (rows > UI_MAX_ROWS) ? UI_MAX_ROWS : ((rows > 0) ? rows : 0);
  if (out->rows == 0) {
    out->visible = 0;
    out->top     = 0;
  } else {
    int cap = UiListCapacity (out);

    out->visible = UiMinInt (out->rows, cap);
    out->top     = 0;
  }
}

/* ---- 容量 / 窗口 -------------------------------------------------------- */

int
UiListCapacity (const UI_LAYOUT *layout)
{
  int budget;
  int cap;

  if ((layout == 0) || !layout->valid || (layout->pitch <= 0)) {
    return 0;
  }

  budget = (layout->list_h > 2 * layout->list_pad)
               ? (layout->list_h - 2 * layout->list_pad)
               : layout->list_h;
  if (budget < layout->pitch) {
    return 1; /* ABL 行为：卡片再小也至少留一行 */
  }

  cap = budget / layout->pitch;
  return UiMinInt (cap, UI_MAX_ROWS);
}

int
UiWindowClamp (int first, int visible, int count, int sel)
{
  int max_first;

  if ((count <= 0) || (visible <= 0)) {
    return 0;
  }
  if (visible > count) {
    visible = count;
  }
  max_first = count - visible;

  first = UiClampInt (first, 0, max_first);

  if (sel >= 0) {
    if (sel < first) {
      first = sel;
    } else if (sel >= first + visible) {
      first = sel - visible + 1;
    }
  }

  return UiClampInt (first, 0, max_first);
}

/* ---- 行收集 / 选择 ------------------------------------------------------ */

int
UiRowsCollect (const UI_PAGE *page, UI_ROWS *out)
{
  int          i;
  int          display;
  int          options;
  int          truncated;
  UI_ROW_KIND  kind;

  if (out == 0) {
    return 0;
  }
  UiZeroMem (out, (unsigned int)sizeof (*out));
  for (i = 0; i < UI_MAX_ROWS; i++) {
    out->row_option[i] = -1;
  }

  if ((page == 0) || (page->rows == 0) || (page->row_count <= 0)) {
    return 0;
  }

  display   = 0;
  options   = 0;
  truncated = 0;

  for (i = 0; i < page->row_count; i++) {
    kind = page->rows[i].kind;
    if ((kind != UI_ROW_OPTION) && (kind != UI_ROW_TEXT) &&
        (kind != UI_ROW_SEP)) {
      continue;
    }
    if (display >= UI_MAX_ROWS) {
      truncated = 1;
      break;
    }

    out->kind[display]       = kind;
    out->row_menu[display]   = i;
    out->row_option[display] = (kind == UI_ROW_OPTION) ? options : -1;
    if (kind == UI_ROW_OPTION) {
      options++;
    }
    display++;
  }

  out->display_count = display;
  out->option_count  = options;
  out->truncated     = truncated;
  return display;
}

int
UiRowsOptionToDisplayRow (const UI_ROWS *rows, int option)
{
  int i;

  if ((rows == 0) || (option < 0)) {
    return -1;
  }
  for (i = 0; i < rows->display_count; i++) {
    if (rows->row_option[i] == option) {
      return i;
    }
  }
  return -1;
}

int
UiRowsDisplayRowToOption (const UI_ROWS *rows, int display_row)
{
  if ((rows == 0) || (display_row < 0) ||
      (display_row >= rows->display_count)) {
    return -1;
  }
  return rows->row_option[display_row];
}

int
UiOptionToDisplayRow (const UI_PAGE *page, int option)
{
  UI_ROWS rows;

  UiRowsCollect (page, &rows);
  return UiRowsOptionToDisplayRow (&rows, option);
}

int
UiDisplayRowToOption (const UI_PAGE *page, int display_row)
{
  UI_ROWS rows;

  UiRowsCollect (page, &rows);
  return UiRowsDisplayRowToOption (&rows, display_row);
}

int
UiSelStep (UI_PAGE *page, int delta, int wrap)
{
  UI_ROWS rows;
  int     count;
  int     sel;

  if (page == 0) {
    return -1;
  }

  UiRowsCollect (page, &rows);
  count = rows.option_count;
  if (count <= 0) {
    return -1;
  }

  sel = page->sel;
  if ((sel < 0) || (sel >= count)) {
    sel = 0;
  }

  if (delta != 0) {
    if (wrap) {
      sel = (sel + delta) % count;
      if (sel < 0) {
        sel += count;
      }
    } else {
      sel += delta;
      if (sel < 0) {
        sel = 0;
      }
      if (sel >= count) {
        sel = count - 1;
      }
    }
  }

  page->sel = sel;
  return sel;
}

/* ---- 滚动条 ------------------------------------------------------------- */

int
UiScrollBarGeomAt (const UI_LAYOUT *layout, int first_row, int shown,
                   int total, int top, UI_SCROLLBAR *out)
{
  int x;
  int track_y;
  int track_h;
  int bar_w;
  int thumb_h;
  int thumb_y;
  int max_top;
  int used;

  if (out == 0) {
    return 0;
  }
  UiZeroMem (out, (unsigned int)sizeof (*out));

  if ((layout == 0) || !layout->valid || (shown <= 0) || (total <= shown) ||
      (layout->pitch <= 0) || (first_row < 0) || (first_row >= UI_MAX_ROWS)) {
    return 0;
  }

  used    = layout->pitch * shown;
  track_h = (used > layout->row_gap) ? (used - layout->row_gap) : used;
  if (track_h < 8) {
    return 0;
  }
  track_y = layout->row_top + first_row * layout->pitch;
  x       = layout->list_x + layout->list_w -
            UiMaxInt (10, layout->text_pad / 2);
  bar_w   = UiMaxInt (4, layout->text_pad / 5);

  thumb_h = track_h * shown / total;
  thumb_h = UiMaxInt (2 * UI_PX_BODY / 3, thumb_h);
  if (thumb_h > track_h) {
    thumb_h = track_h;
  }

  max_top = total - shown;
  top     = UiClampInt (top, 0, max_top);

  thumb_y = track_y;
  if (max_top != 0) {
    thumb_y += (track_h - thumb_h) * top / max_top;
  }

  out->valid   = 1;
  out->x       = x;
  out->y       = track_y;
  out->w       = bar_w;
  out->h       = track_h;
  out->thumb_y = thumb_y;
  out->thumb_h = thumb_h;
  return 1;
}

int
UiScrollBarGeom (const UI_LAYOUT *layout, int first, int shown, int total,
                 UI_SCROLLBAR *out)
{
  /* 普通列表：轨道固定在列表卡顶部，first 就是滚动位置。 */
  return UiScrollBarGeomAt (layout, 0, shown, total, first, out);
}

/* ---- 页面辅助 ----------------------------------------------------------- */

int
UiPageSubLines (const UI_PAGE *page)
{
  int lines = 0;

  if (page == 0) {
    return 0;
  }
  if (UiStrLen (page->subtitle) != 0) {
    lines++;
  }
  if (UiStrLen (page->subtitle2) != 0) {
    lines++;
  }
  return lines;
}
