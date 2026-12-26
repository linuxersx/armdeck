/**
  @file ui_core.h

  菜单项核心的公开接口：布局、行收集、选择移动、滚动窗口、滚动条几何、
  显示行 ↔ 可选项映射。

  这些函数**只做算术**：不画像素、不调用 UiPort*、不读屏幕、不依赖
  EDK2 / MTK / libc。输入是整数 + UI_PAGE，输出是整数 + 几何结构体。

  坐标系：已旋转后的逻辑像素，原点在屏幕左上角，X 向右、Y 向下。
**/

#ifndef UI_CORE_H
#define UI_CORE_H

#include "ui_page.h"

/* 整页几何。字段名与 ABL ArmdeckUiRender.c 的 UI_PAGE 保持一致，
 * 便于移植时逐项对照。所有坐标都是逻辑像素。 */
typedef struct {
  int valid;        /* 1 = W/H 有效，几何已算出 */
  int w;
  int h;
  int short_edge;   /* min(w, h) */

  /* 页面骨架 */
  int margin;       /* 左右页边 */
  int pad;          /* 通用上下留白 */
  int hdr_h;        /* 头栏高度 */
  int ftr_h;        /* 底部条高度 */
  int content_gap;  /* 头栏 → 内容 */
  int bottom_gap;   /* 内容 → 底部条 */
  int card_gap_x;   /* 横屏左右两列间距 */
  int card_gap_y;   /* 卡片上下间距 */

  /* 列表节奏 */
  int row_gap;      /* 行条间隙（弹框 / 滚动条计算用） */
  int text_pad;     /* 卡片内文字缩进 */
  int list_pad;     /* 列表卡上下内留白 */
  int row_h;        /* 行条高度 */
  int pitch;        /* 行距 = 行条 + 固定空隙 */

  /* 卡片内部节奏 */
  int line_pitch;   /* 说明卡正文行距 */
  int info_pitch;   /* 信息卡行距 */
  int desc_foot_h;  /* 说明卡底栏高度 */
  int radius;       /* 卡片圆角 */
  int row_radius;   /* 行条圆角 */
  int head_y;       /* 卡片标题文字 Y 偏移 */
  int sep_y;        /* 卡片标题分隔线 Y 偏移 */
  int body_top;     /* 卡片正文起始 Y 偏移 */

  /* 字号（已归一化；title_px 最小 UI_PX_BODY） */
  int title_px;
  int body_px;
  int list_px;

  /* 头栏 / 页脚文字位置 */
  int title_y;
  int sub_y;        /* subtitle 第 1 行 */
  int sub2_y;       /* subtitle2 第 2 行 */
  int status_y;     /* 右上角状态文字（30px） */
  int footer_y;     /* 页脚文字 YTop */

  /* 左列列表（横屏在左，竖屏在上） */
  int list_x;
  int list_y;
  int list_w;
  int list_h;
  int row_top;      /* 第一个行槽位的 Y */
  int visible;      /* 本次 rows 参数下的可见行数（0 = 空列表） */
  int top;          /* 初始滚动窗口第一行（无 sel 信息，恒为 0） */

  /* 右列说明卡（横屏在右，竖屏在下） */
  int desc_x;
  int desc_y;
  int desc_w;
  int desc_h;

  /* 设备信息卡（have_info = 0 时全为 0） */
  int info_x;
  int info_y;
  int info_w;
  int info_h;

  int rows;         /* 调用方传入的列表行数（UI_MAX_ROWS 之外的由调用方截断） */
} UI_LAYOUT;

/* UiRowsCollect() 的结果：显示行 ↔ 源行 ↔ 可选项序号。 */
typedef struct {
  int         display_count;             /* 显示行数（含 TEXT / SEP） */
  int         option_count;              /* 可选项数（只数 OPTION） */
  int         truncated;                 /* 1 = 源行超过 UI_MAX_ROWS，已截断 */
  UI_ROW_KIND kind[UI_MAX_ROWS];         /* 每个显示行的类型 */
  int         row_menu[UI_MAX_ROWS];     /* 显示行 → page->rows[] 下标 */
  int         row_option[UI_MAX_ROWS];   /* 显示行 → 可选项序号；-1 = 不可选 */
} UI_ROWS;

/* 滚动条几何：轨道 + 拇指。valid = 0 时不画。 */
typedef struct {
  int valid;
  int x;        /* 轨道左上角 / 宽度 */
  int y;
  int w;
  int h;
  int thumb_y;  /* 拇指 Y / 高度（X/宽度与轨道相同） */
  int thumb_h;
} UI_SCROLLBAR;

/**
  按运行时 W/H 计算整页几何（对应 ABL 的 UiComputeLayout）。

  @param[in]  w         逻辑宽（> 0）
  @param[in]  h         逻辑高（> 0）
  @param[in]  title_px  标题字号；< UI_PX_BODY 时按 UI_PX_BODY 处理
  @param[in]  sub_lines 副标题行数；夹在 0..2
  @param[in]  rows      本页列表行数（0 = 非列表页；影响 visible）
  @param[in]  have_info 非 0 = 右列拆成说明卡 + 信息卡
  @param[out] out       结果；w/h <= 0 时 out->valid = 0

  布局规则与 ABL b417 一致：
    - 行高固定 = 列表字高 + 上下内边距；行距 = 行高 + 固定空隙；
    - 列表卡与右列等高（横屏），顶部对齐；
    - 竖屏列表卡占内容可用高度的 44%；
    - 行数放不下只减少 visible（滚动），不压缩行距。
**/
void
UiLayoutCompute (int w, int h, int title_px, int sub_lines, int rows,
                 int have_info, UI_LAYOUT *out);

/**
  当前布局最多能放多少行（对应 ABL ArmdeckUiListCapacity）。
  至少返回 1（卡片再小也留一行），最多 UI_MAX_ROWS；layout 无效返回 0。
  空列表的 visible 不要用它，UiLayoutCompute 会直接给 0。
**/
int
UiListCapacity (const UI_LAYOUT *layout);

/**
  把 UI_PAGE->rows[] 过滤成显示行，并建立双向映射。
  返回显示行数（= out->display_count）。page / out 为 NULL 时返回 0。

  只收集 OPTION / TEXT / SEP；超过 UI_MAX_ROWS 的部分截断并置
  out->truncated = 1。option_count 只数 UI_ROW_OPTION。
**/
int
UiRowsCollect (const UI_PAGE *page, UI_ROWS *out);

/**
  在当前选中项上移动 delta 步（+1 / -1，也接受其它整数）。
  只在 UI_ROW_OPTION 之间移动；TEXT / SEP 永远选不到。

  @param[in,out] page  更新 page->sel，并返回新值
  @param[in]     delta 步数，正 = 向下
  @param[in]     wrap  非 0 = 首尾循环；0 = 到边界停住
  @return 新选中序号；没有可选项时返回 -1（page->sel 不变）
**/
int
UiSelStep (UI_PAGE *page, int delta, int wrap);

/**
  滚动窗口夹取（对应 ABL UiListBegin / ArmdeckUiHighlightRows 的 Top 计算）。

  先保证 first ∈ [0, count-visible]，再保证 sel 落在
  [first, first+visible) 内；两者冲突时优先让 sel 可见。
  count <= 0 或 visible <= 0 时返回 0。

  @param[in] first   期望的窗口第一行
  @param[in] visible 可见行数
  @param[in] count   总显示行数
  @param[in] sel     需要可见的显示行；< 0 表示不做 sel 夹取
**/
int
UiWindowClamp (int first, int visible, int count, int sel);

/**
  滚动条几何（对应 ABL UiDrawScrollBarRange 的普通列表用法）。

  轨道固定在列表卡顶部（row_top），高度 = Pitch*shown - RowGap；
  拇指高度按 shown/total 比例，最小 2*UI_PX_BODY/3；
  拇指位置按 first/(total-shown) 插值。
  total <= shown（不需要滚动）、shown == 0、布局无效时返回 0。

  @param[in]  layout 布局
  @param[in]  first  滚动窗口第一行（UiWindowClamp 的返回值）
  @param[in]  shown  窗口内可见行数
  @param[in]  total  总行数
  @param[out] out    几何结果（valid = 0 时不要画）
  @return 1 = 需要画，0 = 不需要
**/
int
UiScrollBarGeom (const UI_LAYOUT *layout, int first, int shown, int total,
                 UI_SCROLLBAR *out);

/**
  预切片列表（ABL 的 ESP / 机型页）专用：窗口占显示行
  first_row..first_row+shown-1，滚动位置是 top。轨道从
  RowTop + first_row*Pitch 开始。普通列表用上面的 UiScrollBarGeom 即可。
**/
int
UiScrollBarGeomAt (const UI_LAYOUT *layout, int first_row, int shown,
                   int total, int top, UI_SCROLLBAR *out);

/**
  可选项序号 → 显示行号；没有该选项返回 -1。
  例：rows = [OPTION, TEXT, OPTION]，option 1 → 显示行 2。
**/
int
UiOptionToDisplayRow (const UI_PAGE *page, int option);

/**
  显示行号 → 可选项序号；TEXT / SEP / 越界返回 -1。
**/
int
UiDisplayRowToOption (const UI_PAGE *page, int display_row);

/* 已经收集过 UI_ROWS 时，用下面两个避免重复扫描。 */
int
UiRowsOptionToDisplayRow (const UI_ROWS *rows, int option);

int
UiRowsDisplayRowToOption (const UI_ROWS *rows, int display_row);

/**
  page->subtitle / subtitle2 里非空的行数（0..2），可直接喂给
  UiLayoutCompute 的 sub_lines。
**/
int
UiPageSubLines (const UI_PAGE *page);

#endif /* UI_CORE_H */
