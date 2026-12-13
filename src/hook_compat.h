// hook_compat.h — 统一的 hook 后端：装了 Mewjector v3 就用它的链式 hook，
// 没装（或版本不对）就退回内置 MinHook，自己 inline patch。
// 2026-12-13：社区反馈 "Mewjector v3 missing" —— mod 不再强依赖外部 loader。
#pragma once
#include <stdint.h>

// 探测并初始化后端（Mewjector 优先，失败退 MinHook）。false = 无可用后端。
bool hc_init();

// 主模块基址，等价于 GetModuleHandleA(NULL)。
uintptr_t hc_game_base();

// 安装一个 inline hook。参数与 Mewjector 的 MJ_InstallHook 同形：
//   rva    相对主模块的 RVA
//   stolen 0 = 让后端自己算（Mewjector 用 LDE；MinHook 也自动算）
//   fn     detour 函数
//   out_orig 出参：调用原函数（或链中下一个）的 trampoline
//   pri    Mewjector 链优先级（100 = observer 区间）
// 返回 1 = 成功。
int hc_install(uintptr_t rva, int stolen, void* fn, void** out_orig, int pri,
               const char* owner);

// 实际使用的后端名："mewjector" / "internal(minhook)" / "none"
const char* hc_backend();

// 退回内置后端时的原因（无 fallback 时为空串），只用于启动日志。
const char* hc_backend_reason();
