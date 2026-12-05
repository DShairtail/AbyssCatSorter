// house_overlay.h — P4a: ImGui overlay via Gdi32!SwapBuffers IAT hook.
// 2026-12-03. 只在游戏进程内；overlay 不可用时不拖垮游戏。
#pragma once

// 安装 SwapBuffers IAT hook（在 init_thread 中调用，DllMain 之后）。
// 真正的 ImGui 初始化推迟到第一次 SwapBuffers（此时 GL context 当前、窗口已存在）。
void overlay_init();
