// roster_core.h -- 从 CombatRoster 源码移植（MIT，TotSamiyMorzh/mewgenics-combat-roster）
// 只保留：故障安全的读取、std::string/wstring 读取、RTTI 类名、Character 偏移表。
#pragma once

#include <cstddef>
#include <cstdint>

namespace mc {

// --- fault-safe reads ----------------------------------------------------------

bool read_bytes(const void* src, void* dst, size_t n);

template <class T>
inline bool rd(const void* base, uintptr_t off, T& out) {
    if (!base) return false;
    return read_bytes((const uint8_t*)base + off, &out, sizeof(T));
}

template <class T>
inline T rdv(const void* base, uintptr_t off, T fallback = T{}) {
    T v{};
    return rd(base, off, v) ? v : fallback;
}

inline const void* rdp(const void* base, uintptr_t off) { return rdv<const void*>(base, off, nullptr); }

bool read_string(const void* str, char* out, size_t out_size);
bool read_wstring(const void* str, char* out_utf8, size_t out_size);
const char* rtti_name(const void* obj, char* buf, size_t buf_size);

// --- offsets (CombatRoster game.h, verified on build 25143593) -------------------

namespace off {
constexpr uintptr_t TC_Scene      = 0x18;
constexpr uintptr_t Scene_Sub     = 0x08;
constexpr uintptr_t Sub_Holder    = 0x20;
constexpr uintptr_t Holder_List   = 0x1F90;
constexpr uintptr_t List_Count    = 12;    // u32
constexpr uintptr_t List_Data     = 16;    // Character**
constexpr uintptr_t TC_CurActor   = 0x68;  // Character*

constexpr uintptr_t Ch_TObj       = 0x60;
constexpr uintptr_t Ch_Team       = 0x350; // i16
constexpr uintptr_t Ch_Kind       = 0xCF4; // i32: 2 boss, 3 cat, 4 object
constexpr uintptr_t Ch_NameKey    = 0x248;
constexpr uintptr_t Ch_DisplayName= 0x290; // std::wstring
constexpr uintptr_t Ch_Class      = 0x2B0;
constexpr uintptr_t Ch_Mana       = 0xD18; // i32
constexpr uintptr_t Ch_MaxMana    = 0xD1C; // i32
constexpr uintptr_t Ch_HP         = 0x4B0; // i32
constexpr uintptr_t Ch_Shield     = 0x4B4; // i32
constexpr uintptr_t Ch_MaxHP      = 0x4BC; // i32
constexpr uintptr_t Ch_Dead       = 0x4C2; // bool
constexpr uintptr_t Ch_PassCount  = 0xE74;
constexpr uintptr_t Ch_PassData   = 0xE78;
constexpr uintptr_t Pass_Stacks   = 0x5C;

constexpr uintptr_t TO_Tile       = 0x48;  // iVec2D
constexpr uintptr_t TO_Char       = 0x98;
constexpr int       OffBoard      = -5000;
}  // namespace off

}  // namespace mc
