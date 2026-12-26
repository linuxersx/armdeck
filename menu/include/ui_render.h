/**
  @file ui_render.h

  平台无关的菜单渲染层：把 UI_PAGE 里的“这一页显示什么”画成像素。

  只通过 ui_port.h 的契约出像素，不含任何 EDK2 / MTK / 字体细节。
  布局来自 ui_core.h；本层负责：
    - 卡片 / 圆角 / 渐变 / 分隔线
    - 文本裁剪、按宽换行、垂直居中、右对齐
    - 头栏 / 页脚 / 列表行 / 说明卡 / 设备信息卡 / 滚动条
    - 主菜单的局部重绘（换项只重画两条行带 + 说明正文 + 滚动条）
    - 通用选择页
**/
#ifndef UI_RENDER_H
#define UI_RENDER_H

#include <stdint.h>

#include "ui_core.h"
#include "ui_page.h"
#include "ui_port.h"
#include "ui_spec.h"

/**
  画主菜单页。

  labels/titles/bodies/enabled 是**并列数组**（同一批菜单项）：
    - labels[i] 为 NULL 表示该槽位不存在（跳过）；
    - titles[i] 是说明卡底部的小字（可 NULL）；
    - bodies[i] 是说明卡正文（可 NULL，'\n' 分段）；
    - enabled[i] 为 0 时该项显示为不可选（灰字、无高亮、不可选中）。
  info_labels/info_values 是设备信息卡（两列），info_count 为 0 时该卡不画。

  内部缓存上一帧：只有内容真正变化才整页重画，换项走局部重绘。
**/
void
UiRenderMenu (const char *title, const char *subtitle, const char *status,
              const char *footer, const char *footer_right, int sel,
              const char *const *labels, const char *const *titles,
              const char *const *bodies, const unsigned char *enabled,
              const char *const *info_labels, const char *const *info_values,
              int info_count, int count);

/**
  同 UiRenderMenu，额外支持每行右侧的值框（values[i]，可 NULL）。

  值框用于“设置项当前值”一类展示：例如「启动选项 (SD) → ROCKNIX KERNEL」。
  未选择时调用方传 "未配置" 等占位文本即可。
**/
void
UiRenderMenuEx (const char *title, const char *subtitle, const char *status,
                const char *footer, const char *footer_right, int sel,
                const char *const *labels, const char *const *titles,
                const char *const *bodies, const char *const *values,
                const unsigned char *enabled,
                const char *const *info_labels,
                const char *const *info_values, int info_count, int count);

/** 丢弃上一帧缓存：下次 UiRenderMenu 整页重画（其它页面覆盖过菜单后调用）。 */
void
UiRenderInvalidate (void);

/** 消息页：头栏 + 居中正文 + 页脚。 */
void
UiRenderMessage (const char *title, const char *subtitle, const char *status,
                 const char *message, const char *footer);

/**
  可滚动的消息页：从视觉行 first 开始显示。
  full_redraw 非 0 时整页重画；为 0 时只重画卡片内部正文和滚动条
  （单缓冲下滚动时避免整屏闪烁）。
  正文超过一屏时右侧绘制滚动条。
  out_total / out_visible 返回正文总行数和当前可见行数（可传 NULL）。
**/
void
UiRenderMessageScroll (const char *title, const char *subtitle,
                       const char *status, const char *message, int first,
                       int full_redraw, const char *footer, int *out_total,
                       int *out_visible);

/** 居中提示卡：只画卡片区域，不清屏（用于 fastboot/USB 传输提示）。 */
void
UiRenderOverlay (const char *title, const char *body);

/** 说明卡自动滚动一步（每 0.5s 调一次；到底回顶部，只重画正文）。 */
void
UiRenderDescScrollStep (void);

/** 丢弃选择页缓存：每次进入选择页都要调用，否则会沿用上一页的“已画过”状态。 */
void
UiRenderPickInvalidate (void);

/** 通用选择页：一列标签 + 底部 note。 */
void
UiRenderPick (const char *title, const char *subtitle, const char *footer,
              const char *note, const char *const *labels, int count, int sel);

/**
  带说明卡的选择页：左侧列表 + 右侧说明卡（bodies[sel]），note 作为说明卡底栏。
  bodies 为 NULL 时等价于 UiRenderPick()。
**/
void
UiRenderPick2 (const char *title, const char *subtitle, const char *status,
               const char *footer, const char *note, const char *const *labels,
               const char *const *bodies, int count, int sel);

#endif /* UI_RENDER_H */
