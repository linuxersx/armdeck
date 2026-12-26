/**
  @file ui_port.h

  平台移植接口：**只有声明，没有实现**。

  ui_core.c 完全不调用这些函数；它们供后续的渲染层（ABL / LK 各写一份
  UiPort*.c）使用。这样菜单逻辑可以在宿主机上编译、测试，而固件只需要
  提供 7 个薄封装。

  契约：
    - 坐标是「旋转后」的逻辑像素，原点左上，X 向右、Y 向下；
    - 颜色是 0xAARRGGBB，Alpha 忽略（按不透明绘制）；
    - 所有绘制都要自己裁剪到屏幕内，越界不能写坏显存；
    - UiPortDrawText 的 (x, ytop) 是字格左上角；ytop + px 是字格底边，
      不是基线；
    - UiPortTextWidth 必须和 UiPortDrawText 使用同一套字体步进，否则
      截断/右对齐会错位；
    - UiPortFlush 只在整帧画完后调用一次；如果后端是即时写显存，可以空实现。

  ABL 映射建议：
    UiPortGetScreen     -> ArmdeckGetDisplayResolution()
    UiPortFillRect      -> ArmdeckUiFillRect()
    UiPortTextWidth     -> ArmdeckUiTextWidth()
    UiPortDrawText      -> ArmdeckUiText()
    UiPortFlush         -> 空实现（GOP Blt 即时生效）
    UiPortBlit          -> 可选，用 GOP Blt 的 BufferToVideo

  LK 映射建议：
    UiPortGetScreen     -> 读取 mt_disp 的宽高
    UiPortFillRect      -> ui_rect()
    UiPortTextWidth     -> ui_width()
    UiPortDrawText      -> ui_text() / ui_text_utf8()
    UiPortFlush         -> mt_disp_flush()（若有）
    UiPortBlit          -> 可选，直接 memcpy 到 framebuffer
**/

#ifndef UI_PORT_H
#define UI_PORT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 取当前逻辑分辨率。失败时实现应写 0,0（调用方会当作布局无效）。 */
void
UiPortGetScreen (int *w, int *h);

/* 填充矩形。宽/高 <= 0 时直接返回；实现负责裁剪。 */
void
UiPortFillRect (int x, int y, int w, int h, uint32_t argb);

/**
  可选：把一块 ARGB 像素块贴到 (x,y)。
  pixels 是行优先、每行 stride 个 uint32_t（stride 可为 0，表示 w）。
  后端没有离屏缓冲时可以不实现（但要在链接时提供一个空函数或从构建里排除）。
**/
void
UiPortBlit (int x, int y, int w, int h, const uint32_t *pixels, int stride);

/* 文本宽度（像素）。str 为 UTF-8，可为 NULL（返回 0）。 */
uint32_t
UiPortTextWidth (const char *str, int px);

/* 在 (x, ytop) 画 UTF-8 文本，字号 px，颜色 argb。 */
void
UiPortDrawText (int x, int ytop, int px, uint32_t argb, const char *str);

/* 可选的文案翻译钩子；返回当前语言下的字符串（可为静态或内部缓冲）。 */
const char *
UiPortTranslate (const char *str);

/* 整帧提交。 */
void
UiPortFlush (void);

#ifdef __cplusplus
}
#endif

/* ---- 文本度量 / 逐字格底色 / 帧编排（渲染层需要，必须与字体后端一致） ---- */

/* 一行字格的高度（ascent + descent），px 为渲染层传入的字号。 */
int
UiPortLineHeight (int px);

/* 字格顶部到基线的距离（UiPortDrawText 的 ytop + ascent = 基线）。 */
int
UiPortAscent (int px);

/* 单个码点的步进（用于按宽换行和裁剪）。 */
int
UiPortAdvance (unsigned int codepoint, int px);

/* 与 UiPortDrawText 相同，但每个字格先填 bg 再叠字（擦旧文字用，避免整片清屏）。 */
void
UiPortDrawTextBg (int x, int ytop, int px, uint32_t fg, uint32_t bg,
                  const char *str);

/* 一帧开始 / 结束。结束时应提交（后端可在此做 batch flush）。 */
void
UiPortFrameBegin (void);

void
UiPortFrameEnd (void);

/* 后端是否启用 page flip（双缓冲 + 帧边界换地址）。 */
int
UiPortFlipEnabled (void);

/**
  下一帧的换页请求：
    full != 0：整页绘制到后台缓冲，FrameEnd 时 flip（用于进入/切换页面）。
    full == 0：直接绘制到当前显示缓冲，FrameEnd 只触发刷新（用于选中/滚动）。
**/
void
UiPortFlipRequest (int full);

#endif /* UI_PORT_H */
