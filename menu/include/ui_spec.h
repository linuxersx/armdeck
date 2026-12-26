/**
  @file ui_spec.h

  Armdeck 菜单的**唯一视觉真源**。

  这里只有两类东西：
    1. 调色板与字号档位（与分辨率无关的绝对设计值）；
    2. 版面比例（全部是万分比，运行时乘短边/长边得到像素）。

  本文件不允许出现任何具体分辨率；几何计算见
  src/ui_core.c 的 UiLayoutCompute()。

  与 ABL 当前实现的对应关系：
    - 调色板 / 字号：QcomModulePkg/Include/Library/ArmdeckUiRender.h
    - 比例常量：   QcomModulePkg/Library/BootLib/ArmdeckUiRender.c 顶部
      UI_PCT_* / UI_*_MIN / UI_ROW_PITCH_MAX
  两边的数值与 ABL b417 完全一致；改这里就等于同时改两套菜单。

  ARGB 约定：0xAARRGGBB，Alpha 被忽略（固件绘制按不透明处理）。
**/

#ifndef UI_SPEC_H
#define UI_SPEC_H

#include <stdint.h>

/* ---- 调色板（GBA 靛蓝）------------------------------------------------- */

#define UI_BG        0xFF171532u /* 页面底色 */
#define UI_PANEL     0xFF231F47u /* 卡片 / 列表填充 */
#define UI_EDGE      0xFF443C88u /* 边框 / 分隔线 */
#define UI_HDR_TOP   0xFF5B4CC6u /* 头栏渐变上端 */
#define UI_HDR_BOT   0xFF272152u /* 头栏渐变下端 */
#define UI_FTR       0xFF1D1939u /* 底部操作条 */
#define UI_SEL_TOP   0xFF9486FFu /* 选中条渐变上端 */
#define UI_SEL_BOT   0xFF5B4BD8u /* 选中条渐变下端 */
#define UI_TEXT      0xFFEFEDFFu /* 正文 / 未选中行文字 */
#define UI_MUTED     0xFF9E98D4u /* 次要文字 */
#define UI_CYAN      0xFF5FD3F3u /* GBA 青色强调 / 滚动条拇指 */
#define UI_ON_SEL    0xFFFFFFFFu /* 选中条上的文字 */
#define UI_GREEN     0xFF4ADE80u /* 状态色：成功 */
#define UI_RED       0xFFFF6B6Bu /* 状态色：错误 */
#define UI_YELLOW    0xFFFFD166u /* 状态色：警告 */
#define UI_ORANGE    0xFFFFA94Du /* 状态色：注意 */

/* ---- 字号档位（像素字格高度，固定，不随分辨率缩放）-------------------- */

#define UI_PX_BODY   30 /* 说明卡 / 信息卡 / 页脚（ABL armdeck2x） */
#define UI_PX_LIST   36 /* 列表选项标签（ABL armdecklistx） */
#define UI_PX_TITLE  42 /* 页面标题（ABL armdecktitle） */

/* ---- 版面比例（万分比，基准 = 屏幕短边；另有说明的除外）---------------- */

#define UI_PCT_MARGIN       407  /* 页面左右边距 */
#define UI_PCT_PAD          74   /* 通用上下留白 */
#define UI_PCT_HDR          890  /* 头栏最小高度 */
#define UI_PCT_FTR          520  /* 底部条最小高度 */
#define UI_PCT_CONTENT_GAP  407  /* 头栏 → 内容 */
#define UI_PCT_BOTTOM_GAP   260  /* 内容 → 底部条 */
#define UI_PCT_CARD_GAP     240  /* 横屏左右两列间距 */
#define UI_PCT_CARD_GAP_V   185  /* 卡片之间的上下间距 */
#define UI_PCT_ROW_GAP      74   /* 列表行条之间的间隙（弹框用） */
#define UI_PCT_ROW_PAD_V    65   /* 列表行上下内边距 */
#define UI_PCT_LIST_GAP     148  /* 列表行之间空隙（夹在 MIN/MAX 之间） */
#define UI_PCT_TEXT_PAD     296  /* 卡片内文字缩进 */
#define UI_PCT_LIST_PAD     111  /* 列表卡上下内留白 */
#define UI_PCT_LINE_PITCH   74   /* 正文额外行距 */
#define UI_PCT_INFO_PITCH   130  /* 信息行额外行距 */
#define UI_PCT_DESC_FOOT    130  /* 说明卡底栏额外高度 */
#define UI_PCT_CARD_RADIUS  130  /* 卡片圆角 */
#define UI_PCT_ROW_RADIUS   111  /* 行条圆角 */

/* 横屏右列宽 = 35.72% × 页面宽（基准是长边 W，不是短边）。 */
#define UI_PCT_DESC_W       3572

/* 横屏说明卡高 = 46.70% × 内容可用高度（基准是内容高度，不是短边）。 */
#define UI_PCT_DESC_H       4670

/* 竖屏列表卡高 = 44.00% × 内容可用高度（基准是内容高度，不是短边）。 */
#define UI_PCT_LIST_H       4400

/* ---- 像素下限 / 上限（跟随字号，保证 30/36/42px 字永远有位置）----------- */

#define UI_LIST_PAD_MIN   6
#define UI_TEXT_PAD_MIN   12
#define UI_ROW_GAP_MIN    4
#define UI_ROW_PAD_MIN    2
#define UI_LIST_GAP_MIN   12
#define UI_LIST_GAP_MAX   20

/* 行距上限 = 3 个列表字高：大屏上不让菜单被拉成一条条"孤岛"。 */
#define UI_ROW_PITCH_MAX  (3 * UI_PX_LIST)

/* ---- 数据容量 ----------------------------------------------------------- */

/* 单页最多显示行数。ABL 的 UI_MAX_ROWS（主菜单 10 项；卸载列表 26 项；
 * ESP 预切片窗口也用它）。列表缓存按这个上限分配。 */
#define UI_MAX_ROWS       32

/* UI_INFO_ROW.value 的字节容量（含结尾 NUL）。 */
#define UI_INFO_VALUE_MAX 48

/* ---- 绘制层常量（渲染器用，核心不依赖）-------------------------------- */

#define UI_HDR_BANDS     13 /* 头栏渐变带数（ABL UI_HDR_BANDS） */
#define UI_CYAN_LINE_H   3  /* 头栏下方青色分隔线高度 */

#endif /* UI_SPEC_H */
