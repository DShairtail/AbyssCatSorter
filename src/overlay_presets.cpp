// overlay_presets.cpp — 预设 / 自动存档的 JSON 读写（2026-12-04 包装化：从 house_overlay.cpp 拆出）。
//
// 文件格式：{ "conds":[...], "misc":[...], "sort":[...] }
//   house_presets.json —— 用户手动保存的预设
//   house_autosave.json —— 每 4 秒自动存档（崩溃/关游戏后恢复）

#include "overlay_state.h"
#include "json.h"
#include "mod_path.h"
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>

extern void logf(const char* fmt, ...);

// --- 路径（2026-12-04 mod 化：相对 dll 目录；DllMain 里 presets_init_paths() 赋值）---
const char* kPresetPath = nullptr;
const char* kAutoPath   = nullptr;

void presets_init_paths() {
    if (kPresetPath) return;
    kPresetPath = mp_dup("run\\house_presets.json");
    kAutoPath   = mp_dup("run\\house_autosave.json");
}

// --- JSON 文本拼接工具 ----------------------------------------------------
static void json_escape(const std::string& s, char* out, size_t cap) {
    size_t o = 0;
    for (char ch : s) {
        if (o + 2 >= cap) break;
        if (ch == '"' || ch == '\\') out[o++] = '\\';
        out[o++] = ch;
    }
    out[o] = 0;
}

static void appf(char* buf, size_t cap, size_t& off, const char* fmt, ...) {
    if (off >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(buf + off, cap - off, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) off = cap - 1; else off += (size_t)n;
}

// --- 保存 ----------------------------------------------------------------
void save_presets_to(const char* path) {
    static char buf[262144];
    size_t off = 0;
    char tmp[256];
    appf(buf, sizeof(buf), off, "{\"conds\":[");
    for (int i = 0; i < (int)g_uiConds.size() && off + 2048 < sizeof(buf); i++) {
        UiCond& u = g_uiConds[i];
        json_escape(u.roomValue, tmp, sizeof(tmp));
        appf(buf, sizeof(buf), off,
             "%s{\"f\":%d,\"lo\":%.2f,\"hi\":%.2f,\"wl\":%.2f,\"wh\":%.2f,\"st\":%d,\"ek\":%d,\"wmax\":%.1f,\"pw0\":%.2f,\"room\":\"%s\",\"picks\":[",
             i ? "," : "", u.field, u.lo, u.hi, u.w_lo, u.w_hi, u.state, u.enumKind, u.wmax, u.parent_w, tmp);
        for (int k = 0; k < (int)u.picks.size() && off + 512 < sizeof(buf); k++) {
            json_escape(u.picks[k], tmp, sizeof(tmp));
            appf(buf, sizeof(buf), off, "%s\"%s\"", k ? "," : "", tmp);
        }
        appf(buf, sizeof(buf), off, "],\"pw\":[");
        for (int k = 0; k < (int)u.picks_w.size() && off + 64 < sizeof(buf); k++)
            appf(buf, sizeof(buf), off, "%s%.2f", k ? "," : "", u.picks_w[k]);
        appf(buf, sizeof(buf), off, "]}");
    }
    appf(buf, sizeof(buf), off, "],\"misc\":[");
    for (int i = 0; i < 7; i++) {
        MiscEntry& m = g_misc[i];
        json_escape(m.roomValue, tmp, sizeof(tmp));
        appf(buf, sizeof(buf), off,
             "%s{\"st\":%d,\"lo\":%.2f,\"hi\":%.2f,\"wl\":%.2f,\"wh\":%.2f,\"am\":%d,\"wmax\":%.1f,"
             "\"sw\":[%.2f,%.2f,%.2f],\"sg\":[%d,%d,%d],\"room\":\"%s\"}",
             i ? "," : "", m.state, m.lo, m.hi, m.w_lo, m.w_hi, m.aliveMode, m.wmax,
             m.stage_w[0], m.stage_w[1], m.stage_w[2],
             (int)m.stage[0], (int)m.stage[1], (int)m.stage[2], tmp);
    }
    appf(buf, sizeof(buf), off, "],\"sort\":[");
    for (size_t i = 0; i < g_sortKeys.size() && off + 64 < sizeof(buf); i++)
        appf(buf, sizeof(buf), off, "%s{\"f\":%d,\"d\":%d}", i ? "," : "",
             g_sortKeys[i].field, g_sortKeys[i].desc ? 1 : 0);
    appf(buf, sizeof(buf), off, "]}");
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") == 0 && f) {
        fwrite(buf, 1, off, f);
        fclose(f);
    }
}

// --- 读取 ----------------------------------------------------------------
void load_presets_from(const char* path, bool append) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    static char buf[262144];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    JVal root;
    char err[128] = {0};
    if (!json_parse(buf, root, err, sizeof(err))) { logf("presets: json error %s", err); return; }
    if (!append) g_uiConds.clear();
    const JVal* conds = root.get("conds");
    if (conds && conds->t == JVal::ARR) {
        for (int i = 0; i < conds->count(); i++) {
            const JVal& c = conds->at(i);
            UiCond u;
            u.field = (int)c.num("f", 0);
            u.lo = (float)c.num("lo", 0); u.hi = (float)c.num("hi", 0);
            u.w_lo = (float)c.num("wl", 0); u.w_hi = (float)c.num("wh", 0);
            u.state = (int)c.num("st", 0);
            u.enumKind = (int)c.num("ek", c.boolean("disc", false) ? 1 : 0);
            u.wmax = (float)c.num("wmax", 80.0);
            u.parent_w = (float)c.num("pw0", 0.0);
            u.roomValue = c.str("room", "");
            if (const JVal* picks = c.get("picks"))
                for (int k = 0; k < picks->count(); k++) u.picks.emplace_back(picks->at(k).s);
            if (const JVal* pw = c.get("pw"))
                for (int k = 0; k < pw->count(); k++) u.picks_w.push_back((float)pw->at(k).n);
            g_uiConds.push_back(u);
        }
    }
    const JVal* misc = root.get("misc");
    if (misc && misc->t == JVal::ARR) {
        for (int i = 0; i < misc->count() && i < 7; i++) {
            const JVal& c = misc->at(i);
            MiscEntry& m = g_misc[i];
            m.state = (int)c.num("st", m.state);
            m.lo = (float)c.num("lo", m.lo); m.hi = (float)c.num("hi", m.hi);
            m.w_lo = (float)c.num("wl", m.w_lo); m.w_hi = (float)c.num("wh", m.w_hi);
            m.aliveMode = (int)c.num("am", m.aliveMode);
            m.wmax = (float)c.num("wmax", 80.0);
            if (const JVal* sw = c.get("sw"))
                for (int k = 0; k < 3 && k < sw->count(); k++) m.stage_w[k] = (float)sw->at(k).n;
            if (const JVal* sg = c.get("sg"))
                for (int k = 0; k < 3 && k < sg->count(); k++) m.stage[k] = (sg->at(k).n != 0);
            m.roomValue = c.str("room", "");
        }
    }
    // 2026-12-04：排序状态持久化（只在整档读取时覆盖，增量不受影响）
    if (!append) {
        const JVal* sort = root.get("sort");
        if (sort && sort->t == JVal::ARR && sort->count() > 0) {
            g_sortKeys.clear();
            for (int i = 0; i < sort->count() && i < 16; i++) {
                const JVal& s = sort->at(i);
                g_sortKeys.push_back(SortKey{(int)s.num("f", SF_SCORE), s.num("d", 0) != 0});
            }
        }
    }
    logf("presets: loaded conds=%d", (int)g_uiConds.size());
}

void save_presets() { save_presets_to(kPresetPath); }
void load_presets() { load_presets_from(kPresetPath); }
