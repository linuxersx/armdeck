/**
  @file test_ui_core.c

  宿主机测试：只编译 ui_core.c，不链接 EDK2 / MTK / libc 之外的任何东西。
  验证：
    1. 三种分辨率 × 四种列表长度的 pitch/row_h/list_h/visible/滚动起点；
    2. 头栏/页脚/说明卡/信息卡的几何；
    3. UI_ROW_TEXT 可显示但不可选、UI_ROW_SEP 不产生可选项；
    4. 选择在首尾 wrap / 不 wrap；
    5. 跨窗口滚动 + 滚动条拇指比例/位置；
    6. 空列表 / 无效分辨率不崩。

  期望值与 ABL b417 的 ArmdeckUiRender.c 手工对照得出：
    - 标题 42px、副标题 1 行（主菜单配置）；
    - 1080 短边：row_h 50 / pitch 66 / 说明卡等；
    - 720 短边： row_h 46 / pitch 58。
**/

#include <stdio.h>

#include "ui_core.h"

static int gPass;
static int gFail;
static int gVerbose;

static void
CheckTrue (const char *what, int cond)
{
  if (cond) {
    gPass++;
    if (gVerbose) {
      printf ("PASS  %s\n", what);
    }
  } else {
    gFail++;
    printf ("FAIL  %s\n", what);
  }
}

static void
CheckEq (const char *what, int got, int want)
{
  if (got == want) {
    gPass++;
    if (gVerbose) {
      printf ("PASS  %-58s got=%d\n", what, got);
    }
  } else {
    gFail++;
    printf ("FAIL  %-58s got=%d want=%d\n", what, got, want);
  }
}

static void
GroupSummary (const char *name, int pass_before, int fail_before)
{
  int passed = gPass - pass_before;
  int failed = gFail - fail_before;

  if (failed == 0) {
    printf ("PASS  %-24s (%d checks)\n", name, passed);
  } else {
    printf ("FAIL  %-24s (%d checks, %d failed)\n", name, passed, failed);
  }
}

/* ---- 分辨率 × 行数矩阵 ------------------------------------------------ */

typedef struct {
  int w;
  int h;
  int pitch;
  int row_h;
  int list_h;
  int capacity;
} SCREEN_CASE;

static const SCREEN_CASE mScreens[] = {
  { 1920, 1080, 66, 50, 856, 12 },
  { 1080, 1920, 66, 50, 746, 10 },
  { 1280, 720,  58, 46, 545,  9 },
};

static const int mCounts[] = { 10, 26, 2, 5 };

/* visible 的期望值，按 mScreens[] × mCounts[] 排列。 */
static const int mVisible[3][4] = {
  { 10, 12, 2, 5 },
  { 10, 10, 2, 5 },
  {  9,  9, 2, 5 },
};

static void
TestMatrix (void)
{
  int s;
  int c;
  int count;
  int first_last;
  int cap;

  for (s = 0; s < (int)(sizeof (mScreens) / sizeof (mScreens[0])); s++) {
    const SCREEN_CASE *sc = &mScreens[s];

    for (c = 0; c < (int)(sizeof (mCounts) / sizeof (mCounts[0])); c++) {
      UI_LAYOUT layout;
      UI_SCROLLBAR bar;
      char      msg[160];
      int       fail_before;
      int       need_bar;
      int       bar_ok;

      count       = mCounts[c];
      need_bar    = 0;
      fail_before = gFail;
      UiLayoutCompute (sc->w, sc->h, UI_PX_TITLE, 1, count, 0, &layout);

      snprintf (msg, sizeof (msg), "%dx%d rows=%d valid", sc->w, sc->h, count);
      CheckTrue (msg, layout.valid == 1);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d pitch", sc->w, sc->h, count);
      CheckEq (msg, layout.pitch, sc->pitch);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d row_h", sc->w, sc->h, count);
      CheckEq (msg, layout.row_h, sc->row_h);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d list_h", sc->w, sc->h, count);
      CheckEq (msg, layout.list_h, sc->list_h);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d visible", sc->w, sc->h, count);
      CheckEq (msg, layout.visible, mVisible[s][c]);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d top(sel=0)", sc->w, sc->h, count);
      CheckEq (msg, layout.top, 0);

      cap = UiListCapacity (&layout);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d capacity", sc->w, sc->h, count);
      CheckEq (msg, cap, sc->capacity);

      /* 滚动到最后一个选项时，窗口起点 = count - visible。 */
      first_last = UiWindowClamp (0, layout.visible, count, count - 1);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d first(sel=%d)",
                sc->w, sc->h, count, count - 1);
      CheckEq (msg, first_last,
               (count > layout.visible) ? (count - layout.visible) : 0);

      /* 只有放不下的项数需要滚动条。 */
      need_bar = (count > layout.visible) ? 1 : 0;
      bar_ok = UiScrollBarGeom (&layout, first_last, layout.visible, count, &bar);
      snprintf (msg, sizeof (msg), "%dx%d rows=%d scrollbar needed",
                sc->w, sc->h, count);
      CheckEq (msg, bar_ok, need_bar);
      if (need_bar) {
        snprintf (msg, sizeof (msg), "%dx%d rows=%d bar track/thumb",
                  sc->w, sc->h, count);
        CheckTrue (msg, (bar.h > 0) && (bar.thumb_h > 0) &&
                        (bar.thumb_y >= bar.y) &&
                        (bar.thumb_y + bar.thumb_h == bar.y + bar.h));
      }

      if (gFail == fail_before) {
        printf ("PASS  %dx%-4d rows=%-2d pitch=%d row_h=%d list_h=%d "
                "cap=%-2d visible=%-2d first@last=%-2d bar=%d/%d\n",
                sc->w, sc->h, count, layout.pitch, layout.row_h, layout.list_h,
                cap, layout.visible, first_last,
                need_bar ? bar.h : 0, need_bar ? bar.thumb_h : 0);
      } else {
        printf ("FAIL  %dx%d rows=%d (see detail above)\n",
                sc->w, sc->h, count);
      }
    }
  }
}

static void
TestScreenConstants (void)
{
  UI_LAYOUT l;

  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 10, 0, &l);
  CheckEq ("1920x1080 short_edge", l.short_edge, 1080);
  CheckEq ("1920x1080 margin", l.margin, 44);
  CheckEq ("1920x1080 pad", l.pad, 8);
  CheckEq ("1920x1080 hdr_h", l.hdr_h, 96);
  CheckEq ("1920x1080 ftr_h", l.ftr_h, 56);
  CheckEq ("1920x1080 content_gap", l.content_gap, 44);
  CheckEq ("1920x1080 bottom_gap", l.bottom_gap, 28);
  CheckEq ("1920x1080 card_gap_x", l.card_gap_x, 26);
  CheckEq ("1920x1080 card_gap_y", l.card_gap_y, 20);
  CheckEq ("1920x1080 row_gap", l.row_gap, 8);
  CheckEq ("1920x1080 text_pad", l.text_pad, 32);
  CheckEq ("1920x1080 list_pad", l.list_pad, 12);
  CheckEq ("1920x1080 line_pitch", l.line_pitch, 38);
  CheckEq ("1920x1080 info_pitch", l.info_pitch, 44);
  CheckEq ("1920x1080 desc_foot_h", l.desc_foot_h, 44);
  CheckEq ("1920x1080 radius", l.radius, 14);
  CheckEq ("1920x1080 row_radius", l.row_radius, 12);
  CheckEq ("1920x1080 head_y", l.head_y, 20);
  CheckEq ("1920x1080 sep_y", l.sep_y, 64);
  CheckEq ("1920x1080 body_top", l.body_top, 80);
  CheckEq ("1920x1080 title_y", l.title_y, 8);
  CheckEq ("1920x1080 sub_y", l.sub_y, 58);
  CheckEq ("1920x1080 status_y", l.status_y, 14);
  CheckEq ("1920x1080 footer_y", l.footer_y, 1037);
  CheckEq ("1920x1080 list_x", l.list_x, 44);
  CheckEq ("1920x1080 list_y", l.list_y, 140);
  CheckEq ("1920x1080 list_w", l.list_w, 1120);
  CheckEq ("1920x1080 desc_x", l.desc_x, 1190);
  CheckEq ("1920x1080 desc_w", l.desc_w, 686);
  CheckEq ("1920x1080 row_top", l.row_top, 152);

  UiLayoutCompute (1280, 720, UI_PX_TITLE, 1, 10, 0, &l);
  CheckEq ("1280x720 hdr_h", l.hdr_h, 87);
  CheckEq ("1280x720 ftr_h", l.ftr_h, 40);
  CheckEq ("1280x720 margin", l.margin, 29);
  CheckEq ("1280x720 pad", l.pad, 5);
  CheckEq ("1280x720 text_pad", l.text_pad, 21);
  CheckEq ("1280x720 list_pad", l.list_pad, 8);
  CheckEq ("1280x720 row_gap", l.row_gap, 5);
  CheckEq ("1280x720 radius", l.radius, 9);
  CheckEq ("1280x720 row_radius", l.row_radius, 8);
  CheckEq ("1280x720 line_pitch", l.line_pitch, 35);
  CheckEq ("1280x720 title_y", l.title_y, 5);
  CheckEq ("1280x720 sub_y", l.sub_y, 52);
  CheckEq ("1280x720 status_y", l.status_y, 11);
  CheckEq ("1280x720 footer_y", l.footer_y, 685);
  CheckEq ("1280x720 list_x", l.list_x, 29);
  CheckEq ("1280x720 list_y", l.list_y, 116);
  CheckEq ("1280x720 list_w", l.list_w, 748);
  CheckEq ("1280x720 desc_w", l.desc_w, 457);
  CheckEq ("1280x720 row_top", l.row_top, 124);
}

/* ---- 说明卡 / 信息卡 ---------------------------------------------------- */

static void
TestCards (void)
{
  UI_LAYOUT l;

  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 10, 1, &l);
  CheckEq ("1920x1080+info desc_y", l.desc_y, 140);
  CheckEq ("1920x1080+info desc_h", l.desc_h, 400);
  CheckEq ("1920x1080+info info_y", l.info_y, 560);
  CheckEq ("1920x1080+info info_h", l.info_h, 436);
  CheckEq ("1920x1080+info info_w", l.info_w, 686);
  CheckEq ("1920x1080+info list_h", l.list_h, 856);

  UiLayoutCompute (1080, 1920, UI_PX_TITLE, 1, 10, 1, &l);
  CheckEq ("1080x1920+info list_h", l.list_h, 746);
  CheckEq ("1080x1920+info desc_y", l.desc_y, 906);
  CheckEq ("1080x1920+info desc_h", l.desc_h, 455);
  CheckEq ("1080x1920+info info_y", l.info_y, 1381);
  CheckEq ("1080x1920+info info_h", l.info_h, 455);

  /* 只有说明卡、没有列表：仍然算出完整页面，visible = 0。 */
  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 0, 0, &l);
  CheckEq ("desc-only visible", l.visible, 0);
  CheckEq ("desc-only rows", l.rows, 0);
  CheckEq ("desc-only desc_h", l.desc_h, 856);
  CheckTrue ("desc-only capacity still usable", UiListCapacity (&l) == 12);

  /* 无效分辨率：安全返回。 */
  UiLayoutCompute (0, 0, UI_PX_TITLE, 1, 10, 0, &l);
  CheckEq ("invalid layout valid", l.valid, 0);
  CheckEq ("invalid layout visible", l.visible, 0);
  CheckEq ("invalid layout capacity", UiListCapacity (&l), 0);
}

/* ---- 行收集 / 映射 / 选择 ---------------------------------------------- */

static const UI_ROW mRows[] = {
  { "Boot",     "boot desc", UI_GREEN,  UI_ROW_OPTION },
  { "Note",     0,           0,         UI_ROW_TEXT   },
  { "Fastboot", "fb desc",   UI_CYAN,   UI_ROW_OPTION },
  { 0,          0,           0,         UI_ROW_SEP    },
  { "Settings", "set desc",  UI_MUTED,  UI_ROW_OPTION },
};

static void
TestRowsAndSelection (void)
{
  UI_PAGE page;
  UI_ROWS rows;
  int     n;

  page.title       = "Test";
  page.subtitle    = "line 1";
  page.subtitle2   = "line 2";
  page.footer      = "VOL/POWER";
  page.footer_right = 0;
  page.desc_heading = "Info";
  page.desc_body   = "body";
  page.rows        = mRows;
  page.row_count   = (int)(sizeof (mRows) / sizeof (mRows[0]));
  page.info        = 0;
  page.info_count  = 0;
  page.sel         = 0;
  page.title_px    = UI_PX_TITLE;

  n = UiRowsCollect (&page, &rows);
  CheckEq ("rows display_count", n, 5);
  CheckEq ("rows option_count", rows.option_count, 3);
  CheckEq ("rows truncated", rows.truncated, 0);
  CheckEq ("rows kind[1] is TEXT", rows.kind[1], UI_ROW_TEXT);
  CheckEq ("rows kind[3] is SEP", rows.kind[3], UI_ROW_SEP);
  CheckEq ("rows row_menu[2]", rows.row_menu[2], 2);
  CheckEq ("rows row_option[0]", rows.row_option[0], 0);
  CheckEq ("rows row_option[1] (TEXT)", rows.row_option[1], -1);
  CheckEq ("rows row_option[2]", rows.row_option[2], 1);
  CheckEq ("rows row_option[3] (SEP)", rows.row_option[3], -1);
  CheckEq ("rows row_option[4]", rows.row_option[4], 2);

  CheckEq ("option 0 -> display 0", UiOptionToDisplayRow (&page, 0), 0);
  CheckEq ("option 1 -> display 2", UiOptionToDisplayRow (&page, 1), 2);
  CheckEq ("option 2 -> display 4", UiOptionToDisplayRow (&page, 2), 4);
  CheckEq ("option 3 -> none", UiOptionToDisplayRow (&page, 3), -1);
  CheckEq ("display 1 -> not selectable", UiDisplayRowToOption (&page, 1), -1);
  CheckEq ("display 3 -> not selectable", UiDisplayRowToOption (&page, 3), -1);
  CheckEq ("display 2 -> option 1", UiDisplayRowToOption (&page, 2), 1);
  CheckEq ("display 5 -> out of range", UiDisplayRowToOption (&page, 5), -1);

  /* 不 wrap：首尾停住。 */
  page.sel = 0;
  CheckEq ("sel 0 step +1 no-wrap", UiSelStep (&page, 1, 0), 1);
  CheckEq ("sel 1 step +1 no-wrap", UiSelStep (&page, 1, 0), 2);
  CheckEq ("sel 2 step +1 no-wrap (stay)", UiSelStep (&page, 1, 0), 2);
  CheckEq ("sel 2 step -1 no-wrap", UiSelStep (&page, -1, 0), 1);
  CheckEq ("sel 1 step -1 no-wrap", UiSelStep (&page, -1, 0), 0);
  CheckEq ("sel 0 step -1 no-wrap (stay)", UiSelStep (&page, -1, 0), 0);

  /* wrap：首尾循环。 */
  page.sel = 0;
  CheckEq ("sel 0 step -1 wrap", UiSelStep (&page, -1, 1), 2);
  CheckEq ("sel 2 step +1 wrap", UiSelStep (&page, 1, 1), 0);
  page.sel = 0;
  CheckEq ("sel 0 step +1 wrap", UiSelStep (&page, 1, 1), 1);
  CheckEq ("sel 1 step +2 wrap", UiSelStep (&page, 2, 1), 0);
  page.sel = 1;
  CheckEq ("sel 1 step +3 wrap (full cycle)", UiSelStep (&page, 3, 1), 1);

  /* 选中序号永远映射到 OPTION 行，TEXT/SEP 永远选不到。 */
  page.sel = 0;
  CheckEq ("sel maps to display 0", UiOptionToDisplayRow (&page, page.sel), 0);
  UiSelStep (&page, 1, 1);
  CheckEq ("after step sel maps to display 2",
           UiOptionToDisplayRow (&page, page.sel), 2);
  UiSelStep (&page, 1, 1);
  CheckEq ("after step sel maps to display 4",
           UiOptionToDisplayRow (&page, page.sel), 4);
  CheckEq ("sel is never a TEXT row", UiDisplayRowToOption (&page, 1), -1);

  /* 副标题行数。 */
  CheckEq ("sub_lines both", UiPageSubLines (&page), 2);
  page.subtitle2 = 0;
  CheckEq ("sub_lines one", UiPageSubLines (&page), 1);
  page.subtitle = 0;
  CheckEq ("sub_lines none", UiPageSubLines (&page), 0);

  /* 只有 TEXT / SEP：没有可选项。 */
  {
    UI_ROW  no_opt[] = {
      { "Note", 0, 0, UI_ROW_TEXT },
      { 0,      0, 0, UI_ROW_SEP  },
    };
    UI_PAGE p2;

    p2 = page;
    p2.rows      = no_opt;
    p2.row_count = 2;
    p2.sel       = 0;
    CheckEq ("text/sep display rows", UiRowsCollect (&p2, &rows), 2);
    CheckEq ("text/sep option_count", rows.option_count, 0);
    CheckEq ("text/sep sel step", UiSelStep (&p2, 1, 1), -1);
    CheckEq ("text/sep option->row", UiOptionToDisplayRow (&p2, 0), -1);
  }
}

/* ---- 截断 / 空列表 ------------------------------------------------------ */

static void
TestLimitsAndEmpty (void)
{
  UI_ROW  many[40];
  UI_PAGE page;
  UI_ROWS rows;
  UI_LAYOUT layout;
  UI_SCROLLBAR bar;
  int     i;

  for (i = 0; i < 40; i++) {
    many[i].label = "item";
    many[i].desc  = 0;
    many[i].color = 0;
    many[i].kind  = UI_ROW_OPTION;
  }

  page.title      = "Many";
  page.subtitle   = 0;
  page.subtitle2  = 0;
  page.footer     = 0;
  page.footer_right = 0;
  page.desc_heading = 0;
  page.desc_body  = 0;
  page.rows       = many;
  page.row_count  = 40;
  page.info       = 0;
  page.info_count = 0;
  page.sel        = 0;
  page.title_px   = UI_PX_TITLE;

  CheckEq ("40 rows display_count capped", UiRowsCollect (&page, &rows), UI_MAX_ROWS);
  CheckEq ("40 rows option_count capped", rows.option_count, UI_MAX_ROWS);
  CheckEq ("40 rows truncated flag", rows.truncated, 1);
  page.sel = UI_MAX_ROWS - 1;
  CheckEq ("last option step +1 wrap", UiSelStep (&page, 1, 1), 0);

  /* 空列表：所有入口都不崩。 */
  page.rows       = 0;
  page.row_count  = 0;
  page.sel        = 0;
  CheckEq ("empty collect", UiRowsCollect (&page, &rows), 0);
  CheckEq ("empty option_count", rows.option_count, 0);
  CheckEq ("empty sel step", UiSelStep (&page, 1, 1), -1);
  CheckEq ("empty option->row", UiOptionToDisplayRow (&page, 0), -1);
  CheckEq ("empty display->option", UiDisplayRowToOption (&page, 0), -1);
  CheckEq ("empty window clamp", UiWindowClamp (5, 10, 0, 0), 0);

  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 0, 0, &layout);
  CheckEq ("empty layout visible", layout.visible, 0);
  CheckEq ("empty layout rows", layout.rows, 0);
  CheckEq ("empty scrollbar", UiScrollBarGeom (&layout, 0, 0, 0, &bar), 0);
  CheckEq ("empty scrollbar valid", bar.valid, 0);

  CheckEq ("window clamp visible<=0", UiWindowClamp (3, 0, 10, 5), 0);
  CheckEq ("window clamp count<=0", UiWindowClamp (3, 5, 0, 0), 0);
}

/* ---- 滚动窗口 / 滚动条 -------------------------------------------------- */

static void
TestScrolling (void)
{
  UI_LAYOUT   layout;
  UI_SCROLLBAR bar;
  int         first;

  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 26, 0, &layout);
  CheckEq ("scroll 1920x1080 visible", layout.visible, 12);

  CheckEq ("clamp sel 0", UiWindowClamp (0, 12, 26, 0), 0);
  CheckEq ("clamp sel 5", UiWindowClamp (0, 12, 26, 5), 0);
  CheckEq ("clamp sel 11", UiWindowClamp (0, 12, 26, 11), 0);
  CheckEq ("clamp sel 12", UiWindowClamp (0, 12, 26, 12), 1);
  CheckEq ("clamp sel 20", UiWindowClamp (0, 12, 26, 20), 9);
  CheckEq ("clamp sel 25", UiWindowClamp (0, 12, 26, 25), 14);
  CheckEq ("clamp back to sel 0", UiWindowClamp (14, 12, 26, 0), 0);
  CheckEq ("clamp sel 5 after scroll", UiWindowClamp (14, 12, 26, 5), 5);
  CheckEq ("clamp sel 100", UiWindowClamp (0, 12, 26, 100), 14);
  CheckEq ("clamp visible>count", UiWindowClamp (0, 30, 10, 9), 0);
  CheckEq ("clamp visible>count sel 5", UiWindowClamp (0, 30, 10, 5), 0);

  /* 1920x1080, 26 项：轨道 784px，拇指随 14 个滚动步进 423px。 */
  CheckEq ("bar 1080p valid", UiScrollBarGeom (&layout, 0, 12, 26, &bar), 1);
  CheckEq ("bar 1080p x", bar.x, 1148);
  CheckEq ("bar 1080p y", bar.y, 152);
  CheckEq ("bar 1080p w", bar.w, 6);
  CheckEq ("bar 1080p h", bar.h, 784);
  CheckEq ("bar 1080p thumb_h", bar.thumb_h, 361);
  CheckEq ("bar 1080p thumb_y top", bar.thumb_y, 152);
  CheckEq ("bar 1080p thumb_y mid", UiScrollBarGeom (&layout, 7, 12, 26, &bar),
           1);
  CheckEq ("bar 1080p thumb_y mid value", bar.thumb_y, 363);
  CheckEq ("bar 1080p thumb_y max", UiScrollBarGeom (&layout, 14, 12, 26, &bar),
           1);
  CheckEq ("bar 1080p thumb_y max value", bar.thumb_y, 575);
  CheckEq ("bar 1080p thumb bottom aligns",
           bar.thumb_y + bar.thumb_h, bar.y + bar.h);

  /* 竖屏：10 行可见，track 652px，拇指 250px，最大滚动 16 行。 */
  UiLayoutCompute (1080, 1920, UI_PX_TITLE, 1, 26, 0, &layout);
  CheckEq ("scroll 1080x1920 visible", layout.visible, 10);
  CheckEq ("bar portrait valid", UiScrollBarGeom (&layout, 0, 10, 26, &bar), 1);
  CheckEq ("bar portrait x", bar.x, 1020);
  CheckEq ("bar portrait y", bar.y, 152);
  CheckEq ("bar portrait h", bar.h, 652);
  CheckEq ("bar portrait thumb_h", bar.thumb_h, 250);
  CheckEq ("bar portrait thumb_y max",
           UiScrollBarGeom (&layout, 16, 10, 26, &bar), 1);
  CheckEq ("bar portrait thumb_y max value", bar.thumb_y, 554);
  CheckEq ("bar portrait bottom aligns",
           bar.thumb_y + bar.thumb_h, bar.y + bar.h);

  /* 720p：9 行可见，拇指 178px，最大滚动 17 行。 */
  UiLayoutCompute (1280, 720, UI_PX_TITLE, 1, 26, 0, &layout);
  CheckEq ("scroll 1280x720 visible", layout.visible, 9);
  CheckEq ("bar 720p valid", UiScrollBarGeom (&layout, 0, 9, 26, &bar), 1);
  CheckEq ("bar 720p x", bar.x, 767);
  CheckEq ("bar 720p y", bar.y, 124);
  CheckEq ("bar 720p w", bar.w, 4);
  CheckEq ("bar 720p h", bar.h, 517);
  CheckEq ("bar 720p thumb_h", bar.thumb_h, 178);
  CheckEq ("bar 720p thumb_y max",
           UiScrollBarGeom (&layout, 17, 9, 26, &bar), 1);
  CheckEq ("bar 720p thumb_y max value", bar.thumb_y, 463);
  CheckEq ("bar 720p bottom aligns",
           bar.thumb_y + bar.thumb_h, bar.y + bar.h);

  /* total <= shown 时不画滚动条（10 项在 1080p 能全显示）。 */
  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 10, 0, &layout);
  CheckEq ("bar not needed", UiScrollBarGeom (&layout, 0, 10, 10, &bar), 0);
  CheckEq ("bar not needed valid", bar.valid, 0);

  /* 预切片（ESP）窗口：轨道从 first_row 槽位开始，Top 独立。 */
  UiLayoutCompute (1920, 1080, UI_PX_TITLE, 1, 12, 0, &layout);
  CheckEq ("bar preset valid",
           UiScrollBarGeomAt (&layout, 2, 5, 12, 5, &bar), 1);
  CheckEq ("bar preset y", bar.y, 152 + 2 * 66);
  CheckEq ("bar preset h", bar.h, 5 * 66 - 8);
  CheckEq ("bar preset thumb_y", bar.thumb_y,
           152 + 2 * 66 + ((5 * 66 - 8) - (5 * 66 - 8) * 5 / 12) * 5 / 7);

  /* 用 UiWindowClamp 模拟逐项移动：窗口只在选项越过边界时滚动。 */
  first = 0;
  for (int i = 0; i < 26; i++) {
    first = UiWindowClamp (first, 12, 26, i);
    if (i < 12) {
      CheckEq ("scroll walk first@<12", first, 0);
    } else {
      CheckEq ("scroll walk first@>=12", first, i - 11);
    }
  }
}

int
main (int argc, char **argv)
{
  int pass_before;
  int fail_before;

  if ((argc > 1) && (argv[1][0] == '-')) {
    gVerbose = 1;
  }

  printf ("Armdeck menu core host test\n");
  printf ("UI_PX_BODY=%d UI_PX_LIST=%d UI_PX_TITLE=%d UI_MAX_ROWS=%d\n\n",
          UI_PX_BODY, UI_PX_LIST, UI_PX_TITLE, UI_MAX_ROWS);

  pass_before = gPass;
  fail_before = gFail;
  CheckEq ("UI_PX_BODY is 30", UI_PX_BODY, 30);
  CheckEq ("UI_PX_LIST is 36", UI_PX_LIST, 36);
  CheckEq ("UI_PX_TITLE is 42", UI_PX_TITLE, 42);
  CheckEq ("UI_BG alpha", (int)(UI_BG >> 24), 0xFF);
  CheckEq ("UI_CYAN value", (int)(UI_CYAN & 0xFFFFFF), 0x5FD3F3);
  GroupSummary ("spec constants", pass_before, fail_before);

  printf ("\n-- resolution x item-count matrix (title 42px, subtitle 1 line) --\n");
  pass_before = gPass;
  fail_before = gFail;
  TestMatrix ();
  GroupSummary ("layout matrix", pass_before, fail_before);

  printf ("\n");
  pass_before = gPass;
  fail_before = gFail;
  TestScreenConstants ();
  GroupSummary ("screen geometry", pass_before, fail_before);

  pass_before = gPass;
  fail_before = gFail;
  TestCards ();
  GroupSummary ("desc/info cards", pass_before, fail_before);

  pass_before = gPass;
  fail_before = gFail;
  TestRowsAndSelection ();
  GroupSummary ("rows/selection", pass_before, fail_before);

  pass_before = gPass;
  fail_before = gFail;
  TestLimitsAndEmpty ();
  GroupSummary ("limits/empty", pass_before, fail_before);

  pass_before = gPass;
  fail_before = gFail;
  TestScrolling ();
  GroupSummary ("scrolling", pass_before, fail_before);

  printf ("\n%s: %d passed, %d failed\n",
          (gFail == 0) ? "ALL PASS" : "FAILED", gPass, gFail);
  return (gFail == 0) ? 0 : 1;
}
