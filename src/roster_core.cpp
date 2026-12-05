// roster_core.cpp -- 从 CombatRoster 源码移植（MIT，TotSamiyMorzh/mewgenics-combat-roster）
#include "roster_core.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace mc {

bool read_bytes(const void* src, void* dst, size_t n) {
    if (!src || (uintptr_t)src < 0x10000) return false;
    __try {
        memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_string(const void* str, char* out, size_t out_size) {
    if (!out || out_size == 0) return false;
    out[0] = 0;
    uint64_t size = 0, cap = 0;
    if (!rd(str, 0x10, size) || !rd(str, 0x18, cap)) return false;
    if (size > 4096 || cap < size) return false;
    const void* data = cap > 15 ? rdp(str, 0) : str;
    size_t n = (size_t)size < out_size - 1 ? (size_t)size : out_size - 1;
    if (!read_bytes(data, out, n)) return false;
    out[n] = 0;
    return true;
}

bool read_wstring(const void* str, char* out_utf8, size_t out_size) {
    if (!out_utf8 || out_size == 0) return false;
    out_utf8[0] = 0;
    uint64_t size = 0, cap = 0;
    if (!rd(str, 0x10, size) || !rd(str, 0x18, cap)) return false;
    if (size > 1024 || cap < size) return false;
    const void* data = cap > 7 ? rdp(str, 0) : str;
    wchar_t tmp[1025];
    if (!read_bytes(data, tmp, (size_t)size * sizeof(wchar_t))) return false;
    tmp[size] = 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, tmp, (int)size, out_utf8, (int)out_size - 1, nullptr, nullptr);
    out_utf8[n > 0 ? n : 0] = 0;
    return n > 0;
}

// MSVC x64 RTTI: vptr[-1] -> CompleteObjectLocator {sig=1, off, cdOff, rvaTD,
// rvaCHD, rvaSelf}; TypeDescriptor+0x10 is the decorated name ".?AVPoison@glaiel@@".
const char* rtti_name(const void* obj, char* buf, size_t buf_size) {
    if (!buf || buf_size < 2) return "?";
    strcpy_s(buf, buf_size, "?");
    const uint8_t* vptr = (const uint8_t*)rdp(obj, 0);
    const uint8_t* col  = (const uint8_t*)rdp(vptr, (uintptr_t)-8);
    uint32_t sig = 0, rva_td = 0, rva_self = 0;
    if (!rd(col, 0, sig) || sig != 1) return buf;
    if (!rd(col, 0x0C, rva_td) || !rd(col, 0x14, rva_self)) return buf;
    const uint8_t* image = col - rva_self;
    char raw[256] = {};
    if (!read_bytes(image + rva_td + 0x10, raw, sizeof(raw) - 1)) return buf;
    if (strncmp(raw, ".?A", 3) != 0) return buf;
    const char* p = raw + 4;
    const char* parts[8];
    size_t lens[8];
    int np = 0;
    while (*p && *p != '@' && np < 8) {
        const char* q = strchr(p, '@');
        if (!q) break;
        parts[np] = p;
        lens[np] = (size_t)(q - p);
        ++np;
        p = q + 1;
    }
    size_t at = 0;
    buf[0] = 0;
    for (int i = np - 1; i >= 0; --i) {
        if (at + lens[i] + 3 >= buf_size) break;
        memcpy(buf + at, parts[i], lens[i]);
        at += lens[i];
        if (i > 0) { buf[at++] = ':'; buf[at++] = ':'; }
    }
    buf[at] = 0;
    if (at == 0) strcpy_s(buf, buf_size, "?");
    return buf;
}

}  // namespace mc
