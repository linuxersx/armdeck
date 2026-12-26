/**
  @file ui_page.h

  平台无关的菜单页数据模型。

  宿主（ABL / LK）只负责把「这一页要显示什么」填进 UI_PAGE；位置、滚动、
  选中映射全部由 ui_core.c 的纯逻辑算出来。页面数据里没有像素坐标，也没有
  任何 EDK2 / MTK 类型。

  行（UI_ROW）的语义：
    UI_ROW_OPTION  可选中项。`sel` 计的就是这一类行的序号（从 0 开始），
                   不是 `rows[]` 的下标，也不是显示行号。
    UI_ROW_TEXT    只显示、不可选中（对应 ABL 的 LIST_TEXT）。例如说明文字、
                   "当前：xxx"、警告行。
    UI_ROW_SEP     分隔行。占一个显示槽位，但永远不是可选项；渲染器可以画成
                   一条细分隔线或留白。不会影响 `sel` 的序号。

  显示行号（display row）是 UiRowsCollect() 过滤/压缩后的行号：
    - 只有 UI_ROW_OPTION / UI_ROW_TEXT / UI_ROW_SEP 会进入显示行；
    - 其它 kind 值被忽略；
    - 最多 UI_MAX_ROWS 行，超出部分截断（`UI_ROWS.truncated` = 1）。

  动态行由调用方填好：UI_PAGE 只持有指针，不拥有内存。菜单项很多时
  （例如分区列表），调用方先把自己的数据整理成 UI_ROW[] 再传进来。
**/

#ifndef UI_PAGE_H
#define UI_PAGE_H

#include <stdint.h>

#include "ui_spec.h"

typedef enum {
  UI_ROW_OPTION = 0, /* 可选中 */
  UI_ROW_TEXT   = 1, /* 只显示，不可选 */
  UI_ROW_SEP    = 2  /* 分隔行，不可选 */
} UI_ROW_KIND;

typedef struct {
  const char  *label; /* 主标签（UTF-8） */
  const char  *desc;  /* 该项的说明正文，可 NULL（说明卡用） */
  uint32_t     color; /* 行首色标 ARGB；0 表示用默认色 */
  UI_ROW_KIND  kind;
} UI_ROW;

typedef struct {
  const char *label;                 /* 左列标签，可 NULL */
  char        value[UI_INFO_VALUE_MAX]; /* 右列值；空串显示 "-" */
} UI_INFO_ROW;

typedef struct {
  /* 页框 */
  const char *title;
  const char *subtitle;      /* 头栏副标题第 1 行，可 NULL */
  const char *subtitle2;     /* 头栏副标题第 2 行，可 NULL */
  const char *footer;        /* 页脚左侧：按键提示，可 NULL */
  const char *footer_right;  /* 页脚右侧：说明/免责声明，可 NULL */

  /* 说明卡（只有说明卡的页面把 rows 留 NULL 即可） */
  const char *desc_heading;
  const char *desc_body;

  /* 列表：可为 NULL / row_count = 0（无列表页） */
  const UI_ROW *rows;
  int           row_count;

  /* 设备信息卡：可为 NULL / info_count = 0 */
  const UI_INFO_ROW *info;
  int                info_count;

  /* 当前选中：UI_ROW_OPTION 的序号（0..option_count-1），不是显示行号。
   * 空列表时调用方可设为 0 或 -1；核心函数会安全处理。 */
  int sel;

  /* 标题字号：0 = UI_PX_BODY；主菜单用 UI_PX_TITLE。 */
  int title_px;
} UI_PAGE;

#endif /* UI_PAGE_H */
