// hook_compat.cpp — 见 hook_compat.h。
// 设计：对外只暴露 hc_*；probe.cpp 里不允许再出现 g_mj.InstallHook。
// Mewjector 存在且 API v3 可用 -> 用它的链式 hook（多 mod 共存，和 0.3 一样）。
// 否则 -> MinHook 自己 patch（玩家没装 loader 也能用；独占场景）。
#include "hook_compat.h"
#include "mewjector.h"
#include "MinHook.h"
#include <windows.h>

#define HC_OWNER "mewobs"

static MewjectorAPI g_mj;
static int g_backend = 0;   // 0=未初始化 1=Mewjector 2=MinHook
static const char* g_reason = "";

bool hc_init() {
    HMODULE hm = GetModuleHandleA("version.dll");
    if (hm && GetProcAddress(hm, "MJ_GetVersion")) {
        if (MJ_Require(HC_OWNER) && MJ_Resolve(&g_mj)) {
            g_backend = 1;
            return true;
        }
        g_reason = "version.dll is Mewjector but its API version is not v3";
    } else if (hm) {
        g_reason = "version.dll is not Mewjector (no MJ_GetVersion export)";
    } else {
        g_reason = "version.dll not loaded in this process";
    }
    MH_STATUS s = MH_Initialize();
    if (s == MH_OK || s == MH_ERROR_ALREADY_INITIALIZED) {
        g_backend = 2;
        return true;
    }
    g_backend = 0;
    return false;
}

uintptr_t hc_game_base() { return (uintptr_t)GetModuleHandleA(nullptr); }

const char* hc_backend() {
    if (g_backend == 1) return "mewjector";
    if (g_backend == 2) return "internal(minhook)";
    return "none";
}

const char* hc_backend_reason() { return g_reason; }

int hc_install(uintptr_t rva, int stolen, void* fn, void** out_orig, int pri,
               const char* owner) {
    if (g_backend == 1) {
        return g_mj.InstallHook ? g_mj.InstallHook(rva, stolen, fn, out_orig, pri, owner) : 0;
    }
    if (g_backend == 2) {
        uintptr_t base = hc_game_base();
        if (!base) return 0;
        void* target = (void*)(base + rva);
        void* orig = nullptr;
        MH_STATUS s = MH_CreateHook(target, fn, &orig);
        if (s != MH_OK) return 0;
        s = MH_EnableHook(target);
        if (s != MH_OK) {
            MH_RemoveHook(target);
            return 0;
        }
        if (out_orig) *out_orig = orig;
        return 1;
    }
    return 0;
}
