-- Konkr (MT6785 / mediatek-drm): 硬件 cursor 平面不接受 panvk 导出的 dmabuf，
-- drmModeAddFB2WithModifiers / drmModeAddFB2 都返回 EINVAL；gamescope 随后在
-- cursor 提交路径上段错误（SIGSEGV），整个会话被带崩。
--
-- 关掉 cursor 平面，让 gamescope 把光标合成进主画面（软件光标）。
local current = gamescope.convars.paint_cursor_plane.value
info("Disable hardware cursor plane: " .. tostring(current) .. " -> false")
gamescope.convars.paint_cursor_plane.value = false
