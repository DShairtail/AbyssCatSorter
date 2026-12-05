// mewobs — Mewgenics 观测探针（帧驱动快照 + diff）
// 读取层移植自 CombatRoster（MIT, TotSamiyMorzh/mewgenics-combat-roster）。
// 设计：FrameBegin 每帧计数，每 sample_every 帧遍历一次战场，与上一份快照 diff，
// 只有变化才写 dump。中毒掉血、状态叠层这种瞬变因此不会被漏掉。

#include <windows.h>
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>

#include "roster_core.h"
#include "catdata.h"
#include "mewjector.h"
#include "house_overlay.h"
#include "house_view.h"
#include "house_filter.h"
#include "ability_catalog.h"
#include "house_sets.h"

using namespace mc;

// --- config --------------------------------------------------------------------
const char*    OWNER          = "mewobs";
const UINT_PTR RVA_FRAME_BEGIN = 0x9D6590; // buildid 27136843（-0x10；旧 0x9D65A0）：FrameBegin（AOB 唯一命中）；命令泵挂这里
const UINT_PTR RVA_NEXT_TURN   = 0x8FE450; // buildid 27136843（-0x10；旧 0x8FE460）：TurnControl::NextTurn
const UINT_PTR RVA_APPLY        = 0x8FF5D0; // buildid 27136843（-0x10；旧 0x8FF5E0）：ApplyTurnAction
const UINT_PTR RVA_RECEIVE_DMG  = 0x115480; // buildid 27136843：未变（AOB 命中 0x1154FE，函数入口 0x115480）
const UINT_PTR RVA_CONSOLE      = 0xA0F780; // 1.2（旧 0xA14AA0）：ExecuteCommand（"Executed: " 唯一引用）；签名待真机核
const UINT_PTR RVA_EQUIP_ENTRY  = 0xCDB20;  // 1.2（旧 0xC8C20）：写槽入口（kind 分派 + 空槽判断）；27109250 未变
const UINT_PTR RVA_EQUIP2       = 0xCEDD0;  // 1.2（旧 0xCA2E0）：UI 装备路径包装 (cat, item, container, a4)
const UINT_PTR RVA_EQUIPWRAP    = 0xCF2C0;  // 1.2（旧 0xCA3B0）：手动装/卸包装（+0x9C 写槽、+0xC8 insert_item）；27109250 未变
const UINT_PTR RVA_INSERT_ITEM  = 0x2EEA50; // 1.2.21655 → buildid 27109250（+0x120）：insert_item(inv, item, container, key)
const UINT_PTR RVA_UI_EVENT     = 0x6366D0; // 1.2：点击/拖拽事件入口（调 0x317A50 卸下 handler）——只观测，收集 UI 对象参数
const UINT_PTR RVA_EQUIP_SLOT   = 0xC8900;  // 1.2：装备槽处理（EquipWrap 的另一个调用者）——观测调用者 RVA，找点击卸下的 UI handler
const UINT_PTR RVA_IBOX_CLICK   = 0x35CE80; // 1.2：InventoryItemBox::click 的 lambda 体（rcx=闭包，[rcx]=screen）；hook 取 screen
const UINT_PTR RVA_INV_UPDATE   = 0x35AF10; // 1.2：InventoryScreen2 slot10 每帧 update（rcx=Inv）；hook 自动缓存 Inv/当前猫
const UINT_PTR RVA_PANEL_SYNC   = 0x31AE20; // 1.2：面板同步（hunt-d：1.1 0x30A050 的对应；4 参，第 2 参=panel）——缓存 panel
const UINT_PTR RVA_PANEL_REFRESH = 0x104D50; // 1.2：刷新面板候选（hunt-d；单参 panel，防重入）

// --- 2026-12-03：Mewgenics 1.2（1.2.21655，buildid 27102238）重定位后的 RVA -------------
// 旧 1.1 值在注释里；RTTI 定位脚本 tmp/20261203-update/locate_rtti.py，验证顺序见
// notes/mewgenics/1.2-db-update.md。1.2 下旧战斗/装备/console hook 全部失效，暂不安装。
const UINT_PTR RVA_DRAWER_UPDATE  = 0xF0640;  // 旧 0xE9AC0：CatStatsDrawer update（每帧，兼命令泵）
const UINT_PTR RVA_CATINFO        = 0xE68F0;  // 旧 0xE1A00：CatInfo 填充（候选，待真机核）
const UINT_PTR RVA_SELECTCAT      = 0xF1070;  // 旧 0xEBBA0：SelectCat(this, HouseCat*, bool)
const UINT_PTR RVA_SELECTCAT_OPEN = 0xF1C80;  // 旧 0xEC7B0：选中+打开抽屉（真入口；0xF1C92 只是 try 块中点）
const UINT_PTR RVA_GETCATDATA     = 0xDC110;  // 旧 0xD7220：GetCatDataByKey
const UINT_PTR RVA_VT_DRAWER      = 0xF13E60; // 旧 0xEE6770：CatStatsDrawer vtable
const UINT_PTR RVA_VT_HOUSECAT    = 0xF2ADC8; // 旧 0xEFD038：HouseCat vtable

// --- 场景检测静态槽（2026-11-29，mod-state-survey 调研）--------------------------
const UINT_PTR SLOT_INV_SCREEN = 0x13F9450;  // InventoryScreen2@glaiel（两级：P+0x40）
const UINT_PTR SLOT_MAP_SCREEN = 0x13E2F70;  // MapScreen@glaiel（两级：P+0x40）
const UINT_PTR SLOT_HOUSE_INV  = 0x13DA9A0;  // HouseInventory@glaiel
const char* SCENE_STATE_FILE = nullptr;   // DllMain 里赋 mp("run\\scene_state.json")

// --- RogueMode 的 45 个游戏 hook RVA（2026-11-25 17:2x 提取）---------------------
// 来源：Mewtator\mods\RogueMode V1.1.1\RogueMode.dll 文件偏移 0x50200 起的静态表
// （每项 32 字节，第一字段即游戏 RVA，45 项；顺序与 mod_logs\chainloader.log 的安装顺序一致）。
// **名字未验证**：RogueMode 无源码，hook 函数是短桩、桩里不引用名字串。
// 用途：候选池。只 hook 行为验证过的点；不要按顺序猜名字直接上。
static const UINT_PTR RVA_ROGUE[45] = {
    0x9616D0, 0x8EE760, 0x8EEA60, 0x8A2E0, 0xA139A0, 0xA14AA0, 0x23C700, 0x234F10,
    0x23CE00, 0xA0D3C0, 0x229CD0, 0x1BE1A0, 0x3C3EE0, 0x1BA060, 0x1BB780, 0x1BE610,
    0x22CB70, 0x3B4750, 0x3B5430, 0x13D650, 0x3CBFB0, 0x38D150, 0x38F3A0, 0x21D550,
    0x392FC0, 0x395930, 0x391C20, 0x228700, 0x8E1610, 0x1E02F0, 0x8DEFC0, 0x1E3900,
    0x2033A0, 0x204320, 0x203C80, 0x2322B0, 0x28C2D0, 0x28AAA0, 0x28B620, 0x289D90,
    0x758650, 0x827ED0, 0x3AF490, 0x1B8A90, 0x1C0830,
};

// --- boundary_event trace 骨架（2026-11-25 第 5 步；默认关闭、不安装）--------------
// 45 个 RVA 的名字未定（见 runtime-map「RogueMode 映射」：字符串无静态引用、install 消息 35≠45）。
// 方案：真机时用 trace 模式全部安装、只记录调用顺序，再按流程定名（runStart/runEnd/saveLoaded）。
// **不启用**：45 个函数的签名未知，thunk 必须原样转发；先验证一个点的签名再逐批开，
// 不能直接全开（参数/调用约定错会让游戏崩）。
// 启用后：console 命令 `__trace__ 1` 打开 g_traceRogue；每次命中 dump `rogue_trace` 事件（rva + 参数摘要）。
static bool g_traceRogue = false;          // 默认关；trace 开关（命令未实现，先留位）
static void* g_rogueOrig[45] = {nullptr};  // 各 RVA 的原函数指针
// boundary_event：定名后把 runStart/runEnd/saveLoaded 升级为正式事件。

// --- RogueMode 全局读取（2026-11-25 20:1x）----------------------------------------
// RogueMode.dll 是带符号 debug 构建，下面是它的全局 RVA（已核验段基址 .bss=0x64000/.data=0x2B000）。
// mewjector 的 InstallHook rva 相对游戏 exe（GetGameBase），**不能 hook dll 内部函数**，
// 所以走「读全局」：GetModuleHandleA("RogueMode.dll") + RVA，纯读、不 hook。
const UINT_PTR RM_GROGUE_ROUTE    = 0x64480;  // g_rogue_route：route 结构指针（collar offer 源数据）
const UINT_PTR RM_GROGUE_ACTIVE   = 0x64870;  // g_rogue_active
const UINT_PTR RM_GROGUE_STARTING = 0x64860;  // g_rogue_starting
const UINT_PTR RM_GROGUE_RUNSTATE = 0x502A0;  // g_rogue_run_state（.data 段）
const int RM_ROUTE_OFF_COUNT = 0xA3;          // route + 0xA3 = 1 字节项圈数量（反汇编推，待真机核）
const int RM_ROUTE_OFF_IDS   = 0xA4;          // route + 0xA4 = N 字节职业 id（0~12）
const int RM_CLASS_MAX = 15;
// 职业 id → 名字（13 职业 = overview 去 Colorless；已 dump RogueMode.dll @0x59BC0 逐一验证）
static const char* const RM_CLASS_NAMES[13] = {
    "Fighter", "Hunter", "Mage", "Medic", "Tank", "Thief", "Monk",
    "Butcher", "Druid", "Tinkerer", "Necromancer", "Psychic", "Jester",
};
static void read_collar_offer();   // 定义在后面（poll_console_cmd 前）；snap_thread 会先用到
static void read_rogue_state();
static void poll_rogue_state();    // 定义在 read_rogue_state 后；hook_frame/init_thread 调用

static int g_sampleEvery = 15;   // frames; ~4 samples/sec at 60fps

// --- mod 目录（2026-12-04 mod 化：数据/日志/预设全部相对 dll 所在目录）----------
static char    g_modDir[MAX_PATH] = {0};
static HMODULE g_hModule = nullptr;
static char    g_modPathPool[32][MAX_PATH];
static int     g_modPathNext = 0;

void mod_dir_init(void* hm) {
    g_hModule = (HMODULE)hm;
    if (!g_hModule) g_hModule = GetModuleHandleA(nullptr);
    if (g_modDir[0]) return;
    GetModuleFileNameA(g_hModule, g_modDir, MAX_PATH);
    char* p = strrchr(g_modDir, '\\');
    if (p) *p = 0;
}

const char* mod_dir() {
    if (!g_modDir[0]) mod_dir_init(nullptr);
    return g_modDir;
}

const char* mp(const char* rel) {
    if (!g_modDir[0]) mod_dir_init(nullptr);
    char* b = g_modPathPool[g_modPathNext++ % 32];
    _snprintf_s(b, MAX_PATH, _TRUNCATE, "%s\\%s", g_modDir, rel);
    return b;
}

// 2026-12-04：长期持有的路径必须用独立缓冲——mp() 是轮转池，第 33 次调用会覆盖旧指针
// （曾导致 CONSOLE_CMD_FILE 被后续 logf 的 mp("run\\mewobs.log") 覆盖，把日志当命令注入键盘）。
char* mp_dup(const char* rel) {
    if (!g_modDir[0]) mod_dir_init(nullptr);
    char buf[MAX_PATH];
    _snprintf_s(buf, MAX_PATH, _TRUNCATE, "%s\\%s", g_modDir, rel);
    size_t n = strlen(buf) + 1;
    char* p = (char*)malloc(n);
    if (p) memcpy(p, buf, n);
    return p;
}

// --- logging -----------------------------------------------------------------
void logf(const char* fmt, ...) {
    const char* path = mp("run\\mewobs.log");
    FILE* f = fopen(path, "a");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fclose(f);
}

static void dump_json(const char* ev, const char* extra) {
    const char* path = mp("run\\dump.jsonl");
    FILE* f = fopen(path, "a");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "{\"t\":\"%04d-%02d-%02dT%02d:%02d:%02d.%03d\",\"ev\":\"%s\"%s%s}\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            ev, (extra && extra[0]) ? "," : "", (extra && extra[0]) ? extra : "");
    fclose(f);
}

// --- state ---------------------------------------------------------------------
static MewjectorAPI g_mj;
static bool  g_frameOn = true, g_turnOn = true;
static void* g_tc = nullptr;              // TurnControl*
static volatile LONG g_frameCount = 0;
static volatile LONG g_unitSeq = 0;       // short ids for units

struct UnitSnap {
    const void* ch = nullptr;
    int hp = 0, sh = 0, mhp = 0, mana = 0, mm = 0;
    int team = 0, kind = 0, x = 0, y = 0, dead = 0;
    char name[64] = {0};
    int nst = 0;
    char st[8][48] = {{0}};
    int stk[8] = {0};
};

static bool g_battleActive = false;
static UnitSnap g_prev[256];
static int g_prevN = 0;

typedef void (__fastcall *fn_void1)(void*);
static fn_void1 g_frameOrig = nullptr;
static fn_void1 g_nextTurnOrig = nullptr;
typedef void (__fastcall *fn_apply)(void*, const void*);
static fn_apply g_applyOrig = nullptr;
typedef void (__fastcall *fn_dmg)(void*, const void*);
static fn_dmg g_dmgOrig = nullptr;
typedef void (__fastcall *fn_console)(void*, const void*, char);
static fn_console g_consoleOrig = nullptr;
static void* g_consoleObj = nullptr;
typedef void (__fastcall *fn_cc_init)(void*, void*, void*);  // ClassChooser 初始化 (this, vec<string>*, r8)
static fn_cc_init g_ccInitOrig = nullptr;
static void* g_ccThis = nullptr;  // 缓存的 ClassChooser this（进项圈界面时更新）
static bool g_objDumped = false;
static FILETIME g_cmdMtime = {0, 0};
const char* CONSOLE_CMD_FILE = nullptr;  // DllMain 里赋 mp(...)
const char* CATS_JSON = nullptr;
const char* INV_JSON  = nullptr;
const char* STATE_JSON = nullptr;

// 快照内容缓存（给 state.json 拼装用）+ 变更检测
// 2026-12-01：去掉 cats 扫描 128 上限——普通模式存活猫可到 235+（steamcampaign01 实测 235，camp03 副本 230）。
constexpr int MAX_CATS = 512;              // 覆盖已知最大存活猫（235）+ 富余
constexpr size_t CATS_JSON_CAP = 1 << 20;  // cats JSON 缓冲 1MB（512 只 × ~700B ≈ 358KB）
static char g_invJson[16384];
static char g_catsJson[CATS_JSON_CAP];
static volatile LONG g_stateEtag = 0;
static volatile LONG g_stateDirty = 0;
static uint64_t g_fpLast = 0;

// 结果单独落一个文件：分析侧只读小文件，不用再扫 400KB+ 的 dump。
static void write_text_file(const char* path, const char* text) {    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") == 0 && f) {
        fwrite(text, 1, strlen(text), f);
        fclose(f);
    }
}

// 场景状态：hook/命令写入 run/scene_state.json，外部只读文件（2026-11-29）
static void write_scene_state(const char* scene) {
    SYSTEMTIME st; GetLocalTime(&st);
    char buf[256];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "{\"scene\":\"%s\",\"t\":\"%04d-%02d-%02d %02d:%02d:%02d\"}\n",
        scene, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    write_text_file(SCENE_STATE_FILE, buf);
}

// --- snapshot ------------------------------------------------------------------
static void read_unit(const void* ch, UnitSnap& u) {
    u.ch = ch;
    u.hp   = rdv<int>(ch, off::Ch_HP, -1);
    u.sh   = rdv<int>(ch, off::Ch_Shield, -1);
    u.mhp  = rdv<int>(ch, off::Ch_MaxHP, -1);
    u.mana = rdv<int>(ch, off::Ch_Mana, -1);
    u.mm   = rdv<int>(ch, off::Ch_MaxMana, -1);
    u.team = rdv<short>(ch, off::Ch_Team, -1);
    u.kind = rdv<int>(ch, off::Ch_Kind, -1);
    u.dead = rdv<unsigned char>(ch, off::Ch_Dead, 0);
    u.name[0] = 0;
    read_wstring((const char*)ch + off::Ch_DisplayName, u.name, sizeof(u.name));
    if (!u.name[0]) read_string((const char*)ch + off::Ch_NameKey, u.name, sizeof(u.name));
    const void* tobj = rdp(ch, off::Ch_TObj);
    int tile[2] = {off::OffBoard, off::OffBoard};
    rd(tobj, off::TO_Tile, tile);
    u.x = tile[0]; u.y = tile[1];

    u.nst = 0;
    uint32_t n = rdv<uint32_t>(ch, off::Ch_PassCount, 0);
    const void* data = rdp(ch, off::Ch_PassData);
    if (data && n <= 128) {
        for (uint32_t i = 0; i < n && u.nst < 8; ++i) {
            const void* p = rdp(data, i * sizeof(void*));
            if (!p) continue;
            char cls[96];
            if (rtti_name(p, cls, sizeof(cls))[0] == '?') continue;
            const char* c = strrchr(cls, ':');
            c = c ? c + 1 : cls;
            strncpy_s(u.st[u.nst], c, sizeof(u.st[0]) - 1);
            u.stk[u.nst] = rdv<int>(p, off::Pass_Stacks, 0);
            ++u.nst;
        }
    }
}

static const UnitSnap* find_prev(const void* ch) {
    for (int i = 0; i < g_prevN; ++i)
        if (g_prev[i].ch == ch) return &g_prev[i];
    return nullptr;
}

static void emit_unit_full(const UnitSnap& u, const char* ev) {
    char extra[900];
    int at = 0;
    at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE,
        "\"who\":\"%p\",\"name\":\"%s\",\"hp\":%d,\"mhp\":%d,\"sh\":%d,\"mana\":%d,\"mm\":%d,\"team\":%d,\"kind\":%d,\"x\":%d,\"y\":%d,\"dead\":%d,\"st\":[",
        u.ch, u.name, u.hp, u.mhp, u.sh, u.mana, u.mm, u.team, u.kind, u.x, u.y, u.dead);
    for (int i = 0; i < u.nst && at < (int)sizeof(extra) - 80; ++i)
        at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE,
            "%s{\"id\":\"%s\",\"stk\":%d}", i ? "," : "", u.st[i], u.stk[i]);
    _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE, "]");
    dump_json(ev, extra);
}

static void emit_change(const UnitSnap& a, const UnitSnap& b) {
    char extra[640];
    int at = 0;
    at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE,
        "\"who\":\"%p\",\"name\":\"%s\",\"chg\":[", b.ch, b.name);
    bool first = true;
    auto add = [&](const char* field, int from, int to) {
        if (from == to) return;
        at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE,
            "%s[\"%s\",%d,%d]", first ? "" : ",", field, from, to);
        first = false;
    };
    add("hp", a.hp, b.hp);
    add("sh", a.sh, b.sh);
    add("mhp", a.mhp, b.mhp);
    add("mana", a.mana, b.mana);
    add("mm", a.mm, b.mm);
    add("team", a.team, b.team);
    add("kind", a.kind, b.kind);
    add("x", a.x, b.x);
    add("y", a.y, b.y);
    add("dead", a.dead, b.dead);
    // statuses: compare as "id:stacks" strings
    char sa[8][64] = {{0}}, sb[8][64] = {{0}};
    for (int i = 0; i < a.nst; ++i) _snprintf_s(sa[i], sizeof(sa[0]), _TRUNCATE, "%s:%d", a.st[i], a.stk[i]);
    for (int i = 0; i < b.nst; ++i) _snprintf_s(sb[i], sizeof(sb[0]), _TRUNCATE, "%s:%d", b.st[i], b.stk[i]);
    for (int i = 0; i < b.nst; ++i) {
        bool found = false;
        for (int j = 0; j < a.nst; ++j) if (!strcmp(sa[j], sb[i])) { found = true; break; }
        if (!found) { at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE, "%s[\"st\",%s,\"%s\"]", first ? "" : ",", "\"\"", sb[i]); first = false; }
    }
    for (int i = 0; i < a.nst; ++i) {
        bool found = false;
        for (int j = 0; j < b.nst; ++j) if (!strcmp(sa[i], sb[j])) { found = true; break; }
        if (!found) { at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE, "%s[\"st\",\"%s\",\"\"]", first ? "" : ",", sa[i]); first = false; }
    }
    if (first) return;   // nothing changed
    _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE, "]");
    dump_json("chg", extra);
}

// 诊断：热浪不在 PassData 里，扫 Character 的指针字段找 RTTI 名（一次，最多 8 个单位）
// CatData（装备/变异/被动/属性），每个单位只输出一次
static const void* g_catSeen[256];
static int g_catSeenN = 0;
static void emit_cat(const void* ch) {
    for (int i = 0; i < g_catSeenN; ++i) if (g_catSeen[i] == ch) return;
    if (g_catSeenN >= 256) return;
    const void* cat = cat_of(ch);
    if (!cat) { g_catSeen[g_catSeenN++] = ch; return; }
    CatInfo ci;
    read_cat(cat, ci);
    char extra[900];
    int at = 0;
    at += _snprintf_s(extra + at, sizeof(extra) - at, _TRUNCATE,
        "\"who\":\"%p\",\"name\":\"%s\",\"lv\":%d,\"stats\":[%d,%d,%d,%d,%d,%d,%d],\"equip\":[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"],\"mut\":[\"%s\",\"%s\"],\"pas\":[\"%s\",\"%s\"]",
        ch, ci.name, ci.level,
        ci.stats[0], ci.stats[1], ci.stats[2], ci.stats[3], ci.stats[4], ci.stats[5], ci.stats[6],
        ci.equip[0], ci.equip[1], ci.equip[2], ci.equip[3], ci.equip[4],
        ci.mut[0], ci.mut[1], ci.pas[0], ci.pas[1]);
    dump_json("cat", extra);
    g_catSeen[g_catSeenN++] = ch;
}

static int g_scanCount = 0;
static void scan_char(const void* ch) {
    if (g_scanCount >= 8) return;
    int k = rdv<int>(ch, off::Ch_Kind, -1);
    if (k == 4) return;   // 跳过静态物件/掉落物
    g_scanCount++;
    char nm[64] = {0};
    read_wstring((const char*)ch + off::Ch_DisplayName, nm, sizeof(nm));
    logf("SCAN unit %s:", nm);
    for (uintptr_t o = 0; o < 0x1400; o += 8) {
        const void* p = rdp(ch, o);
        if (!p || (uintptr_t)p < 0x10000) continue;
        char cls[96];
        rtti_name(p, cls, sizeof(cls));
        if (cls[0] == '?') continue;
        logf("  +0x%X -> %s", (unsigned)o, cls);
    }
}

static void snapshot() {
    if (!g_tc) return;
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    const void* list   = rdp(holder, off::Holder_List);
    if (!list) return;
    uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
    const void* data = rdp(list, off::List_Data);
    if (!data || count == 0 || count > 254) {
        if (g_battleActive) {
            dump_json("battleEnd", "");
            logf("battle end detected");
            g_battleActive = false;
            g_prevN = 0;
        }
        return;
    }
    if (!g_battleActive) {
        g_battleActive = true;
        dump_json("battleStart", "");
        logf("battle start detected");
    }

    UnitSnap cur[256];
    int n = 0;
    for (uint32_t i = 0; i < count && n < 256; ++i) {
        const void* ch = rdp(data, i * sizeof(void*));
        if (!ch) continue;
        const void* tobj = rdp(ch, off::Ch_TObj);
        if (!tobj || rdp(tobj, off::TO_Char) != ch) continue;   // linked check
        read_unit(ch, cur[n]);
        emit_cat(ch);
        scan_char(ch);
        ++n;
    }

    static bool first = true;
    for (int i = 0; i < n; ++i) {
        const UnitSnap* p = find_prev(cur[i].ch);
        if (!p) {
            emit_unit_full(cur[i], first ? "unitInit" : "unitNew");
            continue;
        }
        if (!first) emit_change(*p, cur[i]);
    }
    for (int i = 0; i < g_prevN; ++i) {
        bool still = false;
        for (int j = 0; j < n; ++j) if (cur[j].ch == g_prev[i].ch) { still = true; break; }
        if (!still) {
            char extra[160];
            _snprintf_s(extra, sizeof(extra), _TRUNCATE, "\"who\":\"%p\",\"name\":\"%s\"", g_prev[i].ch, g_prev[i].name);
            dump_json("unitGone", extra);
        }
    }
    memcpy(g_prev, cur, sizeof(cur));
    g_prevN = n;
    first = false;
}

// --- hooks ---------------------------------------------------------------------
static void poll_console_cmd();
static void watch_state();
static void inject_step();
static volatile int g_injPhase = 0;

// 项圈后台扫描标志（定义放这里，frame hook 在下面会引用）
static volatile LONG g_collarWant = 0;
static volatile LONG g_collarStop = 0;

// --- 项圈内存扫描（2026-11-25 18:4x，第 2 步）----------------------------------
// 项圈选择界面的数据源在内存里（静态寻址链断，见 runtime-map「collar」）。
// 这里从**自己的进程**扫可读私有堆，找 41 个项圈 ID 的字符串出现，输出 collar_scan 事件。
// 触发：每 6000 帧（约 100 秒）一次，或 console 命令 `__collar__` 立即扫。
// 注意：扫描在 frame 线程里跑，扫 2GB 约 1-2 秒会卡一帧——先这样，后续可挪到线程。
static const char* g_collarIds[] = {
    "BigRockNecklace", "BoxingCharm", "BrickNecklace", "CactusNecklace", "CatCollar", "CharmingBaby",
    "ChubsCollar", "DemonicNecklace", "DinoNecklace", "DryBoneNecklace", "FattyNecklace", "FecalNecklace",
    "FecalNecklace_Cursed", "FeatheredNecklace", "FishNecklace", "FlowerNecklace", "FortuneNecklace",
    "FriendshipBracelet", "FrozenNecklace", "HookedNecklace", "HybridNecklace", "IrradiatedObject_Charmed",
    "LeafyNecklace", "LeechNecklace", "MedicalNecklace", "MoltenNecklace", "MothersNecklace", "NubsCollar",
    "NurseNecklace", "PhoenixNecklace", "PyrophinasCollar", "QuartzNecklace", "RadioactiveNecklace",
    "RatNecklace", "RockyNecklace", "SlimyNecklace", "SpikedCollar", "ThrummingCharm", "ZaratanasCollar",
};

static const void* memfind(const void* hay, size_t n, const void* needle, size_t m) {
    if (m == 0 || n < m) return nullptr;
    const unsigned char* h = (const unsigned char*)hay;
    for (size_t i = 0; i + m <= n; i++) {
        if (h[i] == ((const unsigned char*)needle)[0] && memcmp(h + i, needle, m) == 0) return h + i;
    }
    return nullptr;
}

// 项圈对象分组（scan_collars 后建）：同一组 = 地址相距 < 0x2000。
// 之后只监控每组首个对象的前 240 字节（0x78×2）——界面变化时组内容变，才全扫。
static void scan_collars(bool fromConsole);  // 前向声明（check_collar_groups 要用）
static UINT_PTR g_collarHitAddrs[64];
static int g_collarHitN = 0;
static UINT_PTR g_collarGroupBase[8];
static unsigned long long g_collarGroupSig[8];
static int g_collarGroupN = 0;

static unsigned long long fnv1a(const void* p, size_t n) {
    const unsigned char* b = (const unsigned char*)p;
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}

static void build_collar_groups() {
    // 按地址排序
    for (int i = 0; i < g_collarHitN; i++)
        for (int j = i + 1; j < g_collarHitN; j++)
            if (g_collarHitAddrs[j] < g_collarHitAddrs[i]) {
                UINT_PTR t = g_collarHitAddrs[i]; g_collarHitAddrs[i] = g_collarHitAddrs[j]; g_collarHitAddrs[j] = t;
            }
    g_collarGroupN = 0;
    for (int i = 0; i < g_collarHitN && g_collarGroupN < 8; i++) {
        if (g_collarGroupN == 0 || g_collarHitAddrs[i] - g_collarGroupBase[g_collarGroupN - 1] > 0x2000) {
            g_collarGroupBase[g_collarGroupN] = g_collarHitAddrs[i];
            g_collarGroupN++;
        }
    }
    for (int i = 0; i < g_collarGroupN; i++) {
        __try { g_collarGroupSig[i] = fnv1a((const void*)g_collarGroupBase[i], 240); }
        __except (EXCEPTION_EXECUTE_HANDLER) { g_collarGroupSig[i] = 0; }
    }
}

static bool collar_groups_changed() {
    if (g_collarGroupN == 0) return false;
    for (int i = 0; i < g_collarGroupN; i++) {
        unsigned long long sig = 0;
        __try { sig = fnv1a((const void*)g_collarGroupBase[i], 240); }
        __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        if (sig != g_collarGroupSig[i]) return true;
    }
    return false;
}

// 后台扫描线程（2026-11-25 18:4x）：全内存扫 2GB 约 1-2 秒，不能放在 frame 线程里——
// 进存档/删存档时内存变动会触发重扫，帧就被卡住（用户实测卡顿）。现在 frame 只置标志，
// 扫描在独立线程做，帧不受影响。
static DWORD WINAPI collar_worker(LPVOID) {
    while (!g_collarStop) {
        if (InterlockedExchange(&g_collarWant, 0)) {
            __try { scan_collars(false); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        Sleep(250);
    }
    return 0;
}

static void scan_collars(bool fromConsole) {
    g_collarHitN = 0;
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    char idsBuf[1600] = {0};
    int hitCount = 0;
    size_t scanned = 0;
    const int idCount = (int)(sizeof(g_collarIds) / sizeof(g_collarIds[0]));
    while (p < endp && VirtualQueryEx(h, p, &mbi, sizeof(mbi))) {
        SIZE_T size = mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && size > 0 && size < (64u << 20) &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
            mbi.Type == MEM_PRIVATE) {
            unsigned char* buf = (unsigned char*)malloc(size);
            if (buf) {
                SIZE_T got = 0;
                if (ReadProcessMemory(h, p, buf, size, &got) && got > 0) {
                    for (int i = 0; i < idCount; i++) {
                        const char* id = g_collarIds[i];
                        size_t l = strlen(id);
                        if (l == 0 || l > got) continue;
                        if (memfind(buf, got, id, l)) {
                            hitCount++;
                            // 记录命中地址（首个）
                            const unsigned char* hit = (const unsigned char*)memfind(buf, got, id, l);
                            if (g_collarHitN < 64) g_collarHitAddrs[g_collarHitN++] = (UINT_PTR)(p + (hit - buf));
                            char one[128];
                            _snprintf_s(one, sizeof(one), _TRUNCATE, "%s@0x%llX;", id,
                                        (unsigned long long)(p + (hit - buf)));
                            if (strlen(idsBuf) + strlen(one) < sizeof(idsBuf) - 1) {
                                strcat_s(idsBuf, sizeof(idsBuf), one);
                            }
                        }
                    }
                    scanned += got;
                }
                free(buf);
            }
        }
        p += size;
        if (scanned > (size_t)2 * 1024 * 1024 * 1024) break;
    }
    char ex[1800];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE, "\"trigger\":\"%s\",\"scanned_mb\":%zu,\"hits\":%d,\"items\":\"%s\"",
                fromConsole ? "console" : "timer", scanned >> 20, hitCount, idsBuf);
    dump_json("collar_scan", ex);
    logf("collar_scan trigger=%s hits=%d scanned=%zuMB", fromConsole ? "console" : "timer", hitCount, scanned >> 20);
    build_collar_groups();
}

static void __fastcall hook_frame(void* self) {
    LONG f = InterlockedIncrement(&g_frameCount);
    if (g_injPhase != 0) {
        __try { inject_step(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (f % g_sampleEvery == 0) {
        // 2026-12-03：1.2 下 snapshot/watch_state 依赖的战斗单位列表偏移未验，先不跑；只留命令泵。
        __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_frameOrig) g_frameOrig(self);
    // 项圈：frame 只置标志，全扫在后台线程（见 collar_worker）；签名变化不再直接扫。
    if (f == 300) InterlockedExchange(&g_collarWant, 1);
    if (f % 15 == 0) {
        __try { if (collar_groups_changed()) InterlockedExchange(&g_collarWant, 1); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { poll_rogue_state(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

static void __fastcall hook_nextturn(void* self) {
    g_tc = self;
    const void* actor = rdp(self, off::TC_CurActor);
    char extra[320];
    if (actor) {
        char name[64] = {0};
        read_wstring((const char*)actor + off::Ch_DisplayName, name, sizeof(name));
        if (!name[0]) read_string((const char*)actor + off::Ch_NameKey, name, sizeof(name));
        _snprintf_s(extra, sizeof(extra), _TRUNCATE,
            "\"actor\":\"%p\",\"name\":\"%s\",\"hp\":%d,\"mhp\":%d,\"mana\":%d,\"mm\":%d,\"team\":%d,\"kind\":%d",
            actor, name,
            rdv<int>(actor, off::Ch_HP, -1), rdv<int>(actor, off::Ch_MaxHP, -1),
            rdv<int>(actor, off::Ch_Mana, -1), rdv<int>(actor, off::Ch_MaxMana, -1),
            (int)rdv<short>(actor, off::Ch_Team, -1), rdv<int>(actor, off::Ch_Kind, -1));
    } else {
        _snprintf_s(extra, sizeof(extra), _TRUNCATE, "\"tc\":\"%p\"", self);
    }
    dump_json("NextTurn", extra);
    logf("NextTurn tc=%p actor=%p", self, actor);
    if (g_nextTurnOrig) g_nextTurnOrig(self);
}

// TurnAction (mgmp_turnaction.h): +0x00 type, +0x08 ability*, +0x10 target, +0x18 dir, +0x20 actor*
static void __fastcall hook_apply(void* self, const void* ta) {
    if (ta) {
        __try {
            uint32_t type = *(const uint32_t*)ta;
            const void* ability = *(const void* const*)((const char*)ta + 0x08);
            const void* actor   = *(const void* const*)((const char*)ta + 0x20);
            int tx = *(const int*)((const char*)ta + 0x10);
            int ty = *(const int*)((const char*)ta + 0x14);
            int dx = *(const int*)((const char*)ta + 0x18);
            int dy = *(const int*)((const char*)ta + 0x1C);
            char aname[64] = {0};
            if (ability) {
                const void* def = rdp(ability, 0x28);   // Ability -> definition
                if (def) read_string((const char*)def + 0x88, aname, sizeof(aname));
            }
            char oname[64] = {0};
            int ohp = -1, omana = -1;
            if (actor) {
                read_wstring((const char*)actor + off::Ch_DisplayName, oname, sizeof(oname));
                ohp = rdv<int>(actor, off::Ch_HP, -1);
                omana = rdv<int>(actor, off::Ch_Mana, -1);
            }
            char extra[640];
            _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "\"type\":%u,\"actor\":\"%p\",\"name\":\"%s\",\"ability\":\"%s\",\"tx\":%d,\"ty\":%d,\"dx\":%d,\"dy\":%d,\"hp\":%d,\"mana\":%d",
                type, actor, oname, aname, tx, ty, dx, dy, ohp, omana);
            dump_json(type == 3 ? "endTurn" : "action", extra);
            logf("action type=%u actor=%p %s ability=%s target=%d,%d", type, actor, oname, aname, tx, ty);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_applyOrig) g_applyOrig(self, ta);
}

// Character::ReceiveDamage(const DamageInstance&) -- rcx=target, rdx=&DamageInstance
// v0.7：抓 0x120 字节（原来 64 字节里只有堆指针和 0，看不到数值），并解出 target 的身份，
// 用来验证 rcx 到底是不是“被打的那个”（历史样本里 who 在同一段时间内完全相同，可疑）。
static void __fastcall hook_damage(void* self, const void* di) {
    if (di) {
        static char hex[1200] = {0};
        const int N = 0x120;
        __try {
            const unsigned char* p = (const unsigned char*)di;
            for (int i = 0; i < N; i++) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", p[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(hex, "READ_FAULT"); }
        char nm[96] = {0};
        int team = -1, kind = -1, hp = -1, sh = -1, mhp = -1;
        __try {
            if (self) {
                read_string((const char*)self + mc::off::Ch_NameKey, nm, sizeof(nm));
                team = mc::rdv<int16_t>(self, mc::off::Ch_Team, -1);
                kind = mc::rdv<int>(self, mc::off::Ch_Kind, -1);
                hp   = mc::rdv<int>(self, mc::off::Ch_HP, -1);
                sh   = mc::rdv<int>(self, mc::off::Ch_Shield, -1);
                mhp  = mc::rdv<int>(self, mc::off::Ch_MaxHP, -1);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        static char extra[1600];
        _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                    "\"who\":\"%p\",\"tname\":\"%s\",\"team\":%d,\"kind\":%d,\"hp\":%d,\"sh\":%d,\"mhp\":%d,\"di\":\"%s\"",
                    self, nm, team, kind, hp, sh, mhp, hex);
        dump_json("damage", extra);
    }
    if (g_dmgOrig) g_dmgOrig(self, di);
}

// 控制台命令执行函数（打印 "Executed: " 的那个）-- 先只观察
static void __fastcall hook_console(void* self, const void* cmd, char flag) {
    char s[256] = {0};
    if (cmd) read_string(cmd, s, sizeof(s));
    if (self) g_consoleObj = self;
    if (s[0] && self && !g_objDumped) {
        g_objDumped = true;
        unsigned char* q = (unsigned char*)self;
        for (int off = 0; off < 0x100; off += 32) {
            char hex[200]; int at = 0;
            for (int i = 0; i < 32 && at < 190; ++i)
                at += _snprintf_s(hex + at, sizeof(hex) - at, _TRUNCATE, "%02X ", q[off + i]);
            logf("obj %03X: %s", off, hex);
        }
    }
    if (s[0] && !strncmp(s, "__collar__", 10)) {
        InterlockedExchange(&g_collarWant, 1);  // 后台线程扫，不阻塞游戏
    }
    if (s[0]) {
        char extra[512];
        _snprintf_s(extra, sizeof(extra), _TRUNCATE,
            "\"self\":\"%p\",\"cmd\":\"%s\",\"flag\":%d", self, s, (int)flag);
        dump_json("console", extra);
        logf("console self=%p cmd=%s flag=%d", self, s, (int)flag);
    }
    if (g_consoleOrig) g_consoleOrig(self, cmd, flag);
}

static bool g_inject = true;
// --- 键盘注入：让游戏自己构造命令字符串（绕开 std::string 按值传递的堆坑） ---
static HWND find_game_hwnd() {
    struct Ctx { DWORD pid; HWND hwnd; };
    Ctx ctx{ GetCurrentProcessId(), nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        Ctx* c = (Ctx*)lp;
        if (pid == c->pid) {
            char cls[64] = {0};
            GetClassNameA(h, cls, 64);
            if (!strcmp(cls, "SDL_app")) { c->hwnd = h; return FALSE; }
        }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.hwnd;
}

static void send_key_vk(WORD vk) {
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[0].ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static void send_char_unicode(wchar_t c) {
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wScan = (WORD)c;
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static bool inject_command(const char* text) {
    HWND h = find_game_hwnd();
    if (!h) { logf("inject: no game window"); return false; }
    HWND prev = GetForegroundWindow();
    logf("inject: hwnd=%p prev_fg=%p", h, prev);
    // 后台进程难以直接 SetForegroundWindow；接上当前前台线程的输入队列再抢
    {
        DWORD fgPid = 0;
        HWND fg = GetForegroundWindow();
        DWORD fgTid = fg ? GetWindowThreadProcessId(fg, &fgPid) : 0;
        DWORD myTid = GetCurrentThreadId();
        bool attached = (fgTid && fgTid != myTid && AttachThreadInput(myTid, fgTid, TRUE));
        BOOL ok = SetForegroundWindow(h);
        Sleep(80);
        if (attached) AttachThreadInput(myTid, fgTid, FALSE);
        logf("inject: attach=%d setfg=%d now_fg=%p", (int)attached, (int)ok, GetForegroundWindow());
    }
    Sleep(120);
    send_key_vk(VK_OEM_3);   // 打开控制台
    Sleep(150);
    for (const char* p = text; *p; ++p) {
        if (*p == '\n' || *p == '\r') continue;
        send_char_unicode((wchar_t)(unsigned char)*p);
        Sleep(15);
    }
    Sleep(120);
    send_key_vk(VK_RETURN);
    Sleep(200);
    // 不关控制台，便于外部验证（测试期）
    if (prev && prev != h) SetForegroundWindow(prev);
    logf("injected(sendinput): %s", text);
    return true;
}

// MSVC std::string SSO 布局（<=15 字符不需堆）
struct GameStr16 { char buf[16]; uint64_t size; uint64_t cap; };

static bool g_cmdInFlight = false;

// 直接调 ExecuteCommand（不按键、不抢前台）：命令行以 '!' 开头走这里。
// 需要自己构造合法的 std::string：<=15 字节用 SSO，更长就挂堆缓冲（缓冲故意不释放，
// 避免游戏内部还持有引用时被 free）。
static bool exec_direct(const char* s) {
    if (!s || !*s) return false;
    if (!g_consoleObj || !g_consoleOrig) {
        logf("direct: console object not captured yet (open console once)");
        return false;
    }
    size_t n = strlen(s);
    GameStr16 st;
    ZeroMemory(&st, sizeof(st));
    if (n < 16) {
        memcpy(st.buf, s, n);
        st.size = n;
        st.cap = 15;
    } else {
        char* buf = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n + 1);
        if (!buf) return false;
        memcpy(buf, s, n);
        *(char**)st.buf = buf;
        st.size = n;
        st.cap = n;
    }
    __try {
        g_consoleOrig(g_consoleObj, &st, (char)-8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("direct: call fault");
        return false;
    }
    logf("direct exec: %s", s);
    return true;
}

// 从文件读一条命令并执行（dll 自己调游戏函数，非键盘）
// 批量注入：一次开控制台，逐行输入（每行回车），最后统一关闭。
// 关闭由 dll 保证（找到控制台对象的开关字段后写掉）；在那之前先用 Esc 兜底。
static char g_lines[16][512];
static int g_lineN = 0, g_lineI = 0, g_charI = 0;
static int g_injWait = 0;
static HWND g_injPrevFg = nullptr;

static void start_batch(char lines[][2048], int n) {
    if (g_injPhase != 0) return;
    if (n > 16) n = 16;
    for (int i = 0; i < n; ++i) strcpy_s(g_lines[i], lines[i]);
    g_lineN = n; g_lineI = 0; g_charI = 0;
    g_injPrevFg = GetForegroundWindow();
    g_injWait = 0;
    g_injPhase = 1;
    logf("batch start: %d lines", n);
}

static void inject_step() {
    if (g_injPhase == 0) return;
    HWND h = find_game_hwnd();
    if (!h) { logf("inject: no hwnd"); g_injPhase = 0; g_cmdInFlight = false; return; }
    if (g_injWait > 0) { --g_injWait; return; }
    switch (g_injPhase) {
    case 1: {
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        DWORD fgTid = fg ? GetWindowThreadProcessId(fg, &fgPid) : 0;
        DWORD myTid = GetCurrentThreadId();
        bool attached = (fgTid && fgTid != myTid && AttachThreadInput(myTid, fgTid, TRUE));
        SetForegroundWindow(h);
        if (attached) AttachThreadInput(myTid, fgTid, FALSE);
        logf("inject: setfg now=%p hwnd=%p", GetForegroundWindow(), h);
        send_key_vk(VK_OEM_3);   // 打开控制台
        g_injWait = 10;
        g_injPhase = 2;
        break;
    }
    case 2: {  // 当前行逐字符
        const char* line = g_lines[g_lineI];
        int len = (int)strlen(line);
        for (int k = 0; k < 3 && g_charI < len; ++k)
            send_char_unicode((wchar_t)(unsigned char)line[g_charI++]);
        if (g_charI >= len) { g_injWait = 3; g_injPhase = 3; }
        else g_injWait = 1;
        break;
    }
    case 3:  // 回车执行当前行
        send_key_vk(VK_RETURN);
        logf("inject line %d/%d: %s", g_lineI + 1, g_lineN, g_lines[g_lineI]);
        ++g_lineI;
        g_charI = 0;
        if (g_lineI >= g_lineN) { g_injWait = 20; g_injPhase = 5; }
        else { g_injWait = 5; g_injPhase = 2; }
        break;
    case 5:  // 关闭控制台
        {
            send_key_vk(VK_RETURN);   // 空回车关闭（批量结束后只关一次）
            logf("batch close (enter)");
            g_injWait = 10;
            g_injPhase = 6;
        }
        break;
    case 6:  // 恢复前台
        if (g_injPrevFg && g_injPrevFg != h) SetForegroundWindow(g_injPrevFg);
        dump_json("batchDone", "");
        g_injPhase = 0;
        g_cmdInFlight = false;
        break;
    }
}

// 内存扫描：找背包/物品 ID 字符串（验证实时数据在内存里）
static void scan_mem_ids() {
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* a = nullptr;
    int n = 0;
    while (VirtualQuery(a, &mbi, sizeof(mbi)) && n < 24) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_READONLY)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            for (size_t i = 0; i + 9 < sz && n < 24; ++i) {
                if (memcmp(p + i, "Vibrating", 9) == 0 || memcmp(p + i, "Sniper", 6) == 0 ||
                    memcmp(p + i, "LeatherMask", 11) == 0) {
                    char buf[64] = {0};
                    int k = 0;
                    for (; k < 40 && i + k < sz && isprint(p[i + k]) && k < 63; ++k) buf[k] = (char)p[i + k];
                    logf("memstr %p: %s", (void*)(p + i), buf);
                    n++;
                    i += 4;
                }
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
    }
    logf("memstr scan done, hits=%d", n);
}

static void dump_mem_hex(uint64_t addr, size_t len) {
    __try {
        unsigned char* q = (unsigned char*)addr;
        for (size_t off = 0; off + 16 <= len; off += 16) {
            char line[200]; int at = 0;
            at += _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, "%llX: ", (unsigned long long)(addr + off));
            for (int i = 0; i < 16; ++i)
                at += _snprintf_s(line + at, sizeof(line) - at, _TRUNCATE, "%02X ", q[off + i]);
            logf("%s", line);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("dump fault"); }
}

// 扫描指针链：物品 ID 字符串 <- 指针 <- 指针（背包数组）
static void scan_chain() {
    // pass 1: find VibratingSkull string
    uint64_t strAddr = 0;
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* a = nullptr;
    while (VirtualQuery(a, &mbi, sizeof(mbi))) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_READONLY)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            for (size_t i = 0; i + 14 < sz; ++i) {
                if (memcmp(p + i, "VibratingSkull", 14) == 0) { strAddr = (uint64_t)(p + i); break; }
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
        if (strAddr) break;
    }
    if (!strAddr) { logf("chain: string not found"); return; }
    logf("chain: str=%llX", (unsigned long long)strAddr);

    // pass 2: pointers to string
    int n2 = 0;
    a = nullptr;
    while (VirtualQuery(a, &mbi, sizeof(mbi)) && n2 < 8) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            for (size_t i = 0; i + 8 <= sz && n2 < 8; i += 8) {
                if (*(uint64_t*)(p + i) == strAddr) {
                    logf("chain: ptr@%p = str", (void*)(p + i));
                    n2++;
                    // pass 3: pointers to this pointer address
                    uint64_t target = (uint64_t)(p + i);
                    MEMORY_BASIC_INFORMATION m3;
                    unsigned char* b = nullptr;
                    int n3 = 0;
                    while (VirtualQuery(b, &m3, sizeof(m3)) && n3 < 6) {
                        if (m3.State == MEM_COMMIT && m3.Type == MEM_PRIVATE && m3.Protect == PAGE_READWRITE) {
                            unsigned char* q = (unsigned char*)m3.BaseAddress;
                            size_t s3 = m3.RegionSize;
                            for (size_t j = 0; j + 8 <= s3 && n3 < 6; j += 8) {
                                if (*(uint64_t*)(q + j) == target) {
                                    logf("chain:   ptr2@%p", (void*)(q + j));
                                    dump_mem_hex((uint64_t)(q + j) - 0x40, 0x220);
                                    // 额外：dump ptr2 + 0x50 处的指针目标（疑似物品数组）
                                    {
                                        uint64_t arr = 0;
                                        __try { arr = *(uint64_t*)(q + j + 0x50); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                                        if (arr) { logf("array@%llX", (unsigned long long)arr); dump_mem_hex(arr, 0x200); }
                                    }
                                    n3++;
                                }
                            }
                        }
                        b = (unsigned char*)m3.BaseAddress + m3.RegionSize;
                    }
                }
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
    }
    logf("chain done");
}

// 背包的「序列化块」——内存里带 inventory_backpack key 的那段（外部工具已验证与界面一致）。
// dll 只负责把原块 dump 出来，解析交给分析侧（那边有 item id 字典），避免在这里猜记录边界。
static void scan_inv_blob() {
    const char* needle = "inventory_backpack";
    const size_t nl = 18;
    static char out[16384];
    int olen = _snprintf_s(out, sizeof(out), _TRUNCATE, "{\"blobs\":[");
    if (olen < 0) olen = 0;
    ULONGLONG t0 = GetTickCount64();
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* a = nullptr;
    int n = 0;
    while (VirtualQuery(a, &mbi, sizeof(mbi)) && n < 4) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_READONLY)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            // 用 memchr 先找 'i'，再 memcmp —— 逐字节 memcmp 在 5GB 上要 3 秒
            size_t pos = 0;
            while (pos + nl < sz && n < 4) {
                const unsigned char* hit = (const unsigned char*)memchr(p + pos, 'i', sz - pos - nl + 1);
                if (!hit) break;
                size_t i = (size_t)(hit - p);
                if (memcmp(p + i, needle, nl) != 0) { pos = i + 1; continue; }
                static char hex[1100] = {0};
                __try {
                    const unsigned char* q = p + i;
                    for (int k = 0; k < 0x200; k++)
                        _snprintf_s(hex + k * 2, 3, _TRUNCATE, "%02x", q[k]);
                } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(hex, "READ_FAULT"); }
                static char extra[1300];
                _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                            "\"base\":\"%p\",\"blob\":\"%s\"", (void*)(p + i), hex);
                dump_json("invBlob", extra);
                if (olen >= 0 && olen < (int)sizeof(out) - 1600) {
                    int m = _snprintf_s(out + olen, sizeof(out) - olen, _TRUNCATE,
                                        "%s{%s}", n ? "," : "", extra);
                    if (m > 0) olen += m;
                }
                n++;
                pos = i + nl;
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
    }
    if (olen >= 0 && olen < (int)sizeof(out) - 200) {
        int m = _snprintf_s(out + olen, sizeof(out) - olen, _TRUNCATE,
                            "],\"elapsed_ms\":%llu}\n",
                            (unsigned long long)(GetTickCount64() - t0));
        if (m > 0) {
            olen += m;
            write_text_file(INV_JSON, out);
            strncpy_s(g_invJson, out, _TRUNCATE);
        }
    }
    logf("inv scan done, blobs=%d", n);
}

// 一个字段必须是「自洽的 std::string」：size/cap 合理、长度和内容一致、内容是 ID 形状。
// 这是结构不变量，不是数值范围——随机数据和本地化文案都过不了这里。
static bool sane_string(const void* base, uintptr_t off, char* out, size_t out_size) {
    uint64_t size = 0, cap = 0;
    if (!mc::rd(base, off + 0x10, size) || !mc::rd(base, off + 0x18, cap)) return false;
    if (size > 63 || cap < size || cap > 4096) return false;
    // 关键：默认构造的 std::string 即使为空，cap 也是 15（SSO）。
    // 全零块里 cap=0 —— 用这条把「空槽也合法」的漏洞堵掉。
    if (cap < 7) return false;
    if (!size) return true;  // 空槽合法
    static char buf[96];
    ZeroMemory(buf, sizeof(buf));
    mc::read_string((const char*)base + off, buf, sizeof(buf));
    if (!buf[0]) return false;
    if (strlen(buf) != size) return false;  // 长度与内容必须自洽
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)buf[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '+' || c == '-';
        if (!ok) return false;
    }
    if (out && out_size) strncpy_s(out, out_size, buf, _TRUNCATE);
    return true;
}

// is_catdata 对随机内存太宽松（全零块也能通过）——再加一层「结构不变量」判据。
// 2026-11-22 带鱼修正：等级可以是 0；属性可以是负数，所以数值只做「是数字」的自洽检查，
// 不设窄范围；靠 name(wstring) + 5 个装备槽/2 被动/2 变异（std::string）能否同时自洽来认。
static bool valid_cat(const void* q, const mc::CatInfo& ci) {
    int64_t key = mc::rdv<int64_t>(q, 0xC48, -1);
    if (key < 0 || key > (1ll << 40)) return false;
    if (ci.level < 0 || ci.level > 999) return false;
    if (!ci.name[0]) return false;
    for (const char* p = ci.name; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0xFF) return false;
    }
    bool any_stat = false;
    for (int i = 0; i < 7; ++i)
        if (ci.stats[i]) any_stat = true;

    char tmp[48];
    bool any_slot = false;
    for (int i = 0; i < 5; ++i) {
        if (!sane_string(q, 0x9B0 + (uintptr_t)i * 0x60 + 0x08, tmp, sizeof(tmp))) return false;
        if (tmp[0]) any_slot = true;
    }
    for (int i = 0; i < 2; ++i) {
        if (!sane_string(q, 0x910 + (uintptr_t)i * 0x28, tmp, sizeof(tmp))) return false;
        if (tmp[0]) any_slot = true;
        if (!sane_string(q, 0x960 + (uintptr_t)i * 0x28, tmp, sizeof(tmp))) return false;
        if (tmp[0]) any_slot = true;
    }
    // 全空壳（0 级、属性全 0、没装备没被动没变异）不可能是真猫
    return any_stat || any_slot || ci.level > 0;
}

// 全内存找 CatData（不依赖 Character、也不依赖名字）：
// 先用 std::wstring 的 size/cap（+0x28/+0x30）做廉价过滤，再用 catdata 的结构判据验证。
// pass 2 再用这些对象地址反查“连续引用它们的数组”——那就是队伍/猫列表，比按名字找可靠。
// 缓存：命中就只读这几个地址，失败才全扫。
static uint64_t g_invBase = 0;
static uint64_t g_catCache[MAX_CATS];
static int g_catCacheN = 0;
// 2026-12-03：程序化装备用——最近一次打开抽屉的 CatData（hook_cat_info 缓存）。
// 卸下路径已验证：EquipWrap(cat,kind,0,NULL) + insert_item(g_invPtr, 备份item, 0, cat_sqlkey)。
static void* g_lastCat = nullptr;
static long long g_lastCatKey = 0;

// 2026-12-04：抽屉快照——打开抽屉时游戏刚填充过的 CatData 完整快照。
// house_view 重建时 30 秒内的快照优先（代替从 CatMap 读的旧副本）；同时供面板把「当前抽屉猫」高亮。
struct DrawerSnap {
    int key = 0;
    DWORD t = 0;
    bool valid = false;
    mc::CatInfo ci;
};
static DrawerSnap g_drawerSnaps[32];
static int g_drawerSnapNext = 0;

static void drawer_snap_put(int key, const mc::CatInfo& ci) {
    if (key <= 0) return;
    for (int i = 0; i < 32; i++)
        if (g_drawerSnaps[i].valid && g_drawerSnaps[i].key == key) {
            g_drawerSnaps[i].ci = ci;
            g_drawerSnaps[i].t = GetTickCount();
            return;
        }
    DrawerSnap& s = g_drawerSnaps[g_drawerSnapNext++ % 32];
    s.key = key;
    s.ci = ci;
    s.t = GetTickCount();
    s.valid = true;
}

static const DrawerSnap* drawer_snap_get(int key) {
    for (int i = 0; i < 32; i++)
        if (g_drawerSnaps[i].valid && g_drawerSnaps[i].key == key &&
            GetTickCount() - g_drawerSnaps[i].t <= 30000)
            return &g_drawerSnaps[i];
    return nullptr;
}

// 面板用：当前抽屉打开的猫（没有则 0）。
int current_drawer_key() { return (int)g_lastCatKey; }
static void (__fastcall *g_infoOrig)(void*, void*, void*, void*) = nullptr;  // 定义前移（unequip_current 要用）
static void* g_infoA2 = nullptr, *g_infoA3 = nullptr, *g_infoA4 = nullptr;
static void* g_invPtr = nullptr;   // 真实背包对象（hook_ins1 观测到后缓存，见下方 ins1 节）
static void* g_lastInvItem = nullptr;  // 最近放进背包的物品实例（hook_ins1 缓存）——穿装备的 defObj
static unsigned char g_catBuf[0xD10];

// 校验并格式化一只猫（读它自己的 0xD10 字节，不依赖全扫描）
static bool cat_check(uint64_t q, char* extra, size_t cap) {
    if (!mc::read_bytes((const void*)q, g_catBuf, sizeof(g_catBuf))) return false;
    if (!mc::is_catdata(g_catBuf)) return false;
    mc::CatInfo ci;
    mc::read_cat(g_catBuf, ci);
    if (!valid_cat(g_catBuf, ci)) return false;
    int n = _snprintf_s(extra, cap, _TRUNCATE,
                        "\"obj\":\"%p\",\"name\":\"%s\",\"lv\":%d,"
                        "\"stats\":[%d,%d,%d,%d,%d,%d,%d],"
                        "\"equip\":[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"],"
                        "\"pas\":[\"%s\",\"%s\"],\"mut\":[\"%s\",\"%s\"],"
                        "\"libido\":%.3f,\"sexuality\":%.3f,\"aggression\":%.3f,\"coi\":%.3f,\"age_stage\":%d",
                        (void*)q, ci.name, ci.level,
                        ci.stats[0], ci.stats[1], ci.stats[2], ci.stats[3],
                        ci.stats[4], ci.stats[5], ci.stats[6],
                        ci.equip[0], ci.equip[1], ci.equip[2], ci.equip[3], ci.equip[4],
                        ci.pas[0], ci.pas[1], ci.mut[0], ci.mut[1],
                        ci.libido, ci.sexuality, ci.aggression, ci.coi, ci.age_stage);
    return n > 0;
}

// 把一只猫追加到 out
static void emit_cat(uint64_t q, const char* extra, char* out, int cap, int& olen, int& n) {
    dump_json("catInfo", extra);
    if (olen >= 0 && olen < cap - 800) {
        int m = _snprintf_s(out + olen, cap - olen, _TRUNCATE, "%s{%s}", n ? "," : "", extra);
        if (m > 0) olen += m;
    }
    ++n;
}

static void scan_cats() {
    ULONGLONG t0 = GetTickCount64();
    static char out[CATS_JSON_CAP];
    static char extra[700];
    int olen = _snprintf_s(out, sizeof(out), _TRUNCATE, "{\"cats\":[");
    if (olen < 0) olen = 0;
    int n = 0;

    // 1) 缓存命中：逐个校验 5 个地址，全过就完事
    if (g_catCacheN > 0) {
        bool ok = true;
        for (int i = 0; i < g_catCacheN; ++i) {
            if (!cat_check(g_catCache[i], extra, sizeof(extra))) { ok = false; break; }
            emit_cat(g_catCache[i], extra, out, sizeof(out), olen, n);
        }
        if (ok) {
            if (olen < (int)sizeof(out) - 200) {
                int m = _snprintf_s(out + olen, sizeof(out) - olen, _TRUNCATE,
                                    "],\"elapsed_ms\":%llu,\"cache\":true}\n",
                                    (unsigned long long)(GetTickCount64() - t0));
                if (m > 0) { olen += m; write_text_file(CATS_JSON, out); strncpy_s(g_catsJson, out, _TRUNCATE); }
            }
            logf("cat cache hit, cats=%d, elapsed=%llums", n,
                 (unsigned long long)(GetTickCount64() - t0));
            return;
        }
        logf("cat cache stale, falling back to full scan");
        g_catCacheN = 0;
        n = 0;
        olen = _snprintf_s(out, sizeof(out), _TRUNCATE, "{\"cats\":[");
        if (olen < 0) olen = 0;
    }

    // 2) 全扫
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* a = nullptr;
    while (VirtualQuery(a, &mbi, sizeof(mbi)) && n < MAX_CATS) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_EXECUTE_READWRITE)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            for (size_t o = 0; o + 0xD10 <= sz; o += 8) {
                uint64_t size = 0, cap = 0;
                __try {
                    size = *(uint64_t*)(p + o + 0x28);
                    cap = *(uint64_t*)(p + o + 0x30);
                } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
                if (size == 0 || size > 63 || cap < 7 || cap < size) continue;
                if (cap > 7 && cap > 128) continue;
                uint64_t q = (uint64_t)(p + o);
                if (!cat_check(q, extra, sizeof(extra))) continue;
                emit_cat(q, extra, out, sizeof(out), olen, n);
                if (n <= MAX_CATS) g_catCache[n - 1] = q;
                o += 0x400;
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
    }
    g_catCacheN = n <= MAX_CATS ? n : MAX_CATS;
    if (olen >= 0 && olen < (int)sizeof(out) - 200) {
        int m = _snprintf_s(out + olen, sizeof(out) - olen, _TRUNCATE,
                            "],\"elapsed_ms\":%llu,\"cache\":false}\n",
                            (unsigned long long)(GetTickCount64() - t0));
        if (m > 0) { olen += m; write_text_file(CATS_JSON, out); strncpy_s(g_catsJson, out, _TRUNCATE); }
    }
    if (n >= MAX_CATS)
        logf("WARN: cat scan hit MAX_CATS=%d, later cats truncated", MAX_CATS);
    logf("cat scan done, cats=%d, elapsed=%llums", n, (unsigned long long)(GetTickCount64() - t0));
}

// 扫描放到工作线程：全内存扫要 1-2 秒，跑在狗帧回调里会冻住游戏。
// 注意 dump_json 仍由这个线程写文件——并发写概率很低，先接受（后续改成回传缓冲区）。
static volatile LONG g_catBusy = 0;
static DWORD WINAPI cat_thread(LPVOID) {
    ULONGLONG t0 = GetTickCount64();
    __try { scan_cats(); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("cat thread fault"); }
    logf("cat worker done, total=%llums", (unsigned long long)(GetTickCount64() - t0));
    InterlockedExchange(&g_catBusy, 0);
    return 0;
}

// 一次同时出背包和猫（两个文件），省一次往返；并拼一份 state.json（带 etag）
static DWORD WINAPI snap_thread(LPVOID) {
    ULONGLONG t0 = GetTickCount64();
    __try {
        scan_inv_blob();
        scan_cats();
        read_collar_offer();   // 读 RogueMode 的 collar offer（不 hook，读全局；非 Rogue 时自动跳过）
        read_rogue_state();    // 读 RogueMode 全局状态（为 V1 边界事件铺路）
        static char st[CATS_JSON_CAP + 65536];
        int n = _snprintf_s(st, sizeof(st), _TRUNCATE,
                            "{\"etag\":%ld,\"t_ms\":%llu,\"inv\":%s,\"cats\":%s}",
                            (long)InterlockedIncrement(&g_stateEtag),
                            (unsigned long long)GetTickCount64(),
                            g_invJson, g_catsJson);
        if (n > 0) {
            // 原子替换：分析侧不会读到写了一半的 state.json
            const char* tmp = mp("run\\state.json.tmp");
            write_text_file(tmp, st);
            MoveFileExA(tmp, STATE_JSON, MOVEFILE_REPLACE_EXISTING);
        }
        logf("state.json written, etag=%ld", (long)g_stateEtag);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("snap thread fault"); }
    logf("snap worker done, total=%llums", (unsigned long long)(GetTickCount64() - t0));
    InterlockedExchange(&g_catBusy, 0);
    return 0;
}

static uint64_t fnv1a(const void* p, size_t n, uint64_t h) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

// 每 15 帧（sample_every）跑一次：只读「背包块头 + 每只猫的装备槽头」算 fingerprint，
// 变了才在后台重建 state.json——这样连续操作时不用轮询全内存。
static void watch_state() {
    if (g_catBusy) return;
    // 非 rogue 局（主存档普通模式，家园 200+ 猫）不自动全扫：
    // 全内存扫描对普通模式找到 0 只猫，却因 fingerprint 抖动反复触发（每次 ~1.5s），CPU 过载卡退。
    // 2026-11-30 实测主存档卡退。只保留 rogue 局（runstate==1，猫少）的自动扫描。
    {
        HMODULE hRm = GetModuleHandleA("RogueMode.dll");
        if (!hRm) return;
        unsigned long long _rs = 0;
        if (!mc::read_bytes((const void*)((uintptr_t)hRm + RM_GROGUE_RUNSTATE), &_rs, 8) || _rs != 1)
            return;
    }
    uint64_t fp = 1469598103934665603ull;
    unsigned char buf[0x80];
    if (g_invBase && mc::read_bytes((const void*)g_invBase, buf, 0x40))
        fp = fnv1a(buf, 0x40, fp);
    for (int i = 0; i < g_catCacheN; ++i) {
        if (mc::read_bytes((const void*)(g_catCache[i] + 0x9B0), buf, 0x60))
            fp = fnv1a(buf, 0x60, fp + (uint64_t)i * 131);
    }
    if (g_fpLast == 0) { g_fpLast = fp; return; }
    if (fp == g_fpLast) return;
    g_fpLast = fp;
    // 冷却：距上次 snap < 3 秒则跳过，防 fingerprint 抖动导致密集全扫（配合上面的 rogue 判断）。
    {
        static ULONGLONG g_lastSnap = 0;
        ULONGLONG _now = GetTickCount64();
        if (_now - g_lastSnap < 3000) return;
        g_lastSnap = _now;
    }
    if (InterlockedCompareExchange(&g_catBusy, 1, 0) == 0) {
        HANDLE th = CreateThread(nullptr, 0, snap_thread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
        else InterlockedExchange(&g_catBusy, 0);
        logf("state changed -> background refresh");
    }
}

// 把控制台对象里的可见字符串捞出来（listcmds 的输出如果留在对象里，就能读到）。
// 这是「找游戏已有的 API」最便宜的一条路：先看游戏自己暴露了哪些命令。
static void dump_console_strings() {
    if (!g_consoleObj) { logf("console object not captured yet"); return; }
    const char* path = mp("run\\console_strings.txt");
    FILE* f = nullptr;
    int n = 0;
    __try {
        if (fopen_s(&f, path, "wb") == 0 && f) {
            const unsigned char* p = (const unsigned char*)g_consoleObj;
            for (int off = 0; off < 0x8000; ++off) {
                unsigned char c = p[off];
                if (c < 0x20 || c > 0x7e) continue;
                int len = 0;
                while (off + len < 0x8000 && len < 96) {
                    unsigned char d = p[off + len];
                    if (d < 0x20 || d > 0x7e) break;
                    ++len;
                }
                if (len >= 4 && memchr(p + off, '"', len) == nullptr && memchr(p + off, '\\', len) == nullptr) {
                    fwrite(p + off, 1, len, f);
                    fwrite("\n", 1, 1, f);
                    ++n;
                }
                off += len;
            }
            fclose(f);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("console dump fault"); if (f) fclose(f); }
    logf("console strings=%d", n);
}

// 硬件写断点：监视某只猫的武器槽（equip[3]）被谁写。
// DR0 = 槽地址，DR7 设 write/4 字节；命中在 VEH 里抓 RIP → 换算成模块 RVA。
// 注意：这是「试出来就用」的调试通道，命中 30 次自动解除，避免拖慢游戏。
static LONG g_watchHits = 0;
static uintptr_t g_watchAddr = 0;

static LONG CALLBACK equip_veh(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
        return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    if (!(c->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t rip = (uintptr_t)c->Rip;
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    // 命中点只是「结构拷贝」，真正做装备的是调用它的函数——把模块范围内的栈帧都记下来
    static char stk[400];
    int sl = 0;
    stk[0] = 0;
    uint64_t* sp = (uint64_t*)c->Rsp;
    for (int i = 0; i < 24 && sl < (int)sizeof(stk) - 24; ++i) {
        uint64_t v = 0;
        __try { v = sp[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (v > base && v < base + 0x2000000ull) {
            sl += _snprintf_s(stk + sl, sizeof(stk) - sl, _TRUNCATE, "0x%llX ",
                              (unsigned long long)(v - base));
        }
    }
    logf("equipWatch hit addr=%p rip=%p rva=0x%llX",
         (void*)g_watchAddr, (void*)rip, (unsigned long long)(rip - base));
    logf("equipWatch stack: %s", stk);
    c->Dr6 = 0;
    if (InterlockedIncrement(&g_watchHits) > 30) { c->Dr0 = 0; c->Dr7 = 0; }
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void watch_equip_slot() {
    static bool inst = false;
    if (g_catCacheN <= 0) { logf("watch: no cat cache, run __snap__ first"); return; }
    if (!inst) {
        AddVectoredExceptionHandler(1, equip_veh);
        inst = true;
    }
    const char* target = "鸣人";
    uintptr_t addr = 0;
    static unsigned char buf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], buf, sizeof(buf))) continue;
        mc::CatInfo ci;
        mc::read_cat(buf, ci);
        if (strcmp(ci.name, target) == 0) {
            addr = g_catCache[i] + 0x9B0 + 3 * 0x60;
            break;
        }
    }
    if (!addr) { logf("watch: cat %s not found", target); return; }
    g_watchAddr = addr;
    InterlockedExchange(&g_watchHits, 0);
    CONTEXT c;
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(GetCurrentThread(), &c)) {
        c.Dr0 = addr;
        c.Dr7 = 0x1 | (1 << 16) | (3 << 18);  // L0=1, RW0=write, LEN0=4
        SetThreadContext(GetCurrentThread(), &c);
        logf("watch armed on %p (weapon slot of %s)", (void*)addr, target);
    } else {
        logf("watch: GetThreadContext failed %lu", GetLastError());
    }
}

static void watch_stop() {
    CONTEXT c;
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(GetCurrentThread(), &c)) {
        c.Dr0 = 0; c.Dr1 = 0; c.Dr2 = 0; c.Dr3 = 0; c.Dr7 = 0;
        SetThreadContext(GetCurrentThread(), &c);
        logf("watch cleared (hits=%ld)", (long)g_watchHits);
    }
}

// 装备入口（2026-11-22 写断点抓到）：
//   rva 0xC8C20(slots=cat+0x9B0, item_struct*, kind 0..4, flag)
//   kind 与偏移：0->+0x00, 1->+0x60, 2->+0xC0, 3->+0x120, 4->+0x180（每槽 0x60 字节）
// item_struct 布局（0x60）：+0 u64 id（空槽 = -1）、+8 std::string 名字、
//   +0x28 第二个 string、+0x48 int(-1)、+0x4C int(0)、+0x50 int(6)、+0x54 int(0x98967F)、
//   +0x58 byte(0xFF)、+0x5C int(0)
typedef void(__fastcall* equip_fn_t)(void* slots, void* item, int kind, unsigned char flag);

static void build_item_struct(unsigned char* it, const char* name) {
    memset(it, 0, 0x60);
    *(uint64_t*)it = 0xFFFFFFFFFFFFFFFFull;
    // std::string at +0x08（SSO）
    char* s = (char*)it + 0x08;
    size_t n = strlen(name);
    if (n > 15) n = 15;
    memcpy(s, name, n);
    *(uint64_t*)(s + 0x10) = n;
    *(uint64_t*)(s + 0x18) = 15;
    // 第二个 string 留空（cap=15）
    *(uint64_t*)((char*)it + 0x28 + 0x18) = 15;
    *(int*)(it + 0x48) = -1;
    *(int*)(it + 0x4C) = 0;
    *(int*)(it + 0x50) = 6;
    *(int*)(it + 0x54) = 0x98967F;
    *(unsigned char*)(it + 0x58) = 0xFF;
    *(int*)(it + 0x5C) = 0;
}

static void equip_test(const char* itemName, int kind) {
    if (g_catCacheN <= 0) { logf("equip: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char buf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], buf, sizeof(buf))) continue;
        mc::CatInfo ci;
        mc::read_cat(buf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("equip: cat not found"); return; }
    unsigned char item[0x60];
    build_item_struct(item, itemName);
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    equip_fn_t fn = (equip_fn_t)(base + 0xC8C20);
    logf("equip: calling fn=%p cat=%p kind=%d item=%s", (void*)fn, (void*)cat, kind, itemName);
    fn((void*)(cat + 0x9B0), item, kind, 1);
    logf("equip: call returned");
    // 读回验证
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("equip: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 装备包装层 0xCA3B0(cat, kind, a3, item*, flag...)：手动装备/卸下都会经过它。
// hook 住它，把**真实参数**记下来——比猜参数可靠（直接调 set_equip 会丢物品）。
static void* g_equipWrapOrig = nullptr;
static void __fastcall hook_equip_wrap(void* cat, int kind, int a3, void* item) {
    static char hex[200];
    hex[0] = 0;
    if (item) {
        const unsigned char* p = (const unsigned char*)item;
        int n = 0;
        __try {
            for (int i = 0; i < 0x60 && n < (int)sizeof(hex) - 3; ++i)
                n += _snprintf_s(hex + n, sizeof(hex) - n, _TRUNCATE, "%02x", p[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(hex, "FAULT"); }
    }
    int64_t key = -1;
    if (cat) mc::rd(cat, 0xC48, key);
    uintptr_t ret = (uintptr_t)_ReturnAddress();
    uintptr_t gbase = (uintptr_t)GetModuleHandleA(nullptr);
    logf("equipCall cat=%p sqlkey=%lld kind=%d a3=%d item=%p caller_rva=0x%llX data=%s",
         cat, (long long)key, kind, a3, item, gbase ? (unsigned long long)(ret - gbase) : 0ULL, hex);
    ((void(__fastcall*)(void*, int, int, void*))g_equipWrapOrig)(cat, kind, a3, item);
}

// 装备路径包装 0xCA2E0(inv, item*, container, a4)：UI 上「把物品装上去」会经过它，
// 内部再调 0xC9EE0 → 0xC8C20 写槽。hook 它拿真实参数与 item 结构。
static void* g_equip2Orig = nullptr;
static void __fastcall hook_equip2(void* inv, void* item, int container, int a4) {
    static char hex[220];
    hex[0] = 0;
    if (item) {
        const unsigned char* p = (const unsigned char*)item;
        int n = 0;
        __try {
            for (int i = 0; i < 0x60 && n < (int)sizeof(hex) - 3; ++i)
                n += _snprintf_s(hex + n, sizeof(hex) - n, _TRUNCATE, "%02x", p[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(hex, "FAULT"); }
    }
    logf("equip2 inv=%p item=%p container=%d a4=%d data=%s", inv, item, container, a4, hex);
    ((void(__fastcall*)(void*, void*, int, int))g_equip2Orig)(inv, item, container, a4);
}

// 用「物品实例结构体」直接装备：结构 0x60 字节
//   +0x00 u64（数量/类型，HappyHelmet 实测 15）
//   +0x08 std::string 名字（SSO：数据 16B、size@+0x18、cap@+0x20）
//   +0x28 第二个 std::string（空，cap@+0x40=15）
//   +0x48 u32(-1)、+0x4C u32(0)、+0x50 u32(0x3F7=物品类型 id)、+0x54 u32(0)、+0x58 u8(0xFF)
// 0xCA2E0(cat, item*, container=0, a4=0) 是 UI 装备走的包装层（内部会处理背包归属）。
typedef void(__fastcall* equip2_fn_t)(void* cat, void* item, int container, int a4);

static void equip_item_by_id(const char* itemId, int kind) {
    if (g_catCacheN <= 0) { logf("equip_item: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("equip_item: cat not found"); return; }
    size_t len = strlen(itemId);
    if (!len || len > 15) { logf("equip_item: bad id len"); return; }

    // 找物品实例：+8 处是名字，+0x18=size，+0x20=cap
    uintptr_t found = 0;
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* a = nullptr;
    while (!found && VirtualQuery(a, &mbi, sizeof(mbi))) {
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_EXECUTE_READWRITE)) {
            unsigned char* p = (unsigned char*)mbi.BaseAddress;
            size_t sz = mbi.RegionSize;
            for (size_t o = 0; o + 0x60 <= sz; o += 8) {
                unsigned char* q = p + o;
                uint64_t n = 0, cap = 0, cap2 = 0;
                int f48 = 0;
                unsigned char f58 = 0;
                __try {
                    n = *(uint64_t*)(q + 0x18);
                    cap = *(uint64_t*)(q + 0x20);
                    cap2 = *(uint64_t*)(q + 0x40);
                    f48 = *(int*)(q + 0x48);
                    f58 = *(unsigned char*)(q + 0x58);
                } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
                if (n != len || cap != 15 || cap2 != 15 || f58 != 0xFF) continue;
                // +0x48 = 使用次数（消耗品 4 之类）或 -1（不消耗）
                if (f48 != -1 && (f48 < 0 || f48 > 99)) continue;
                if (memcmp(q + 0x08, itemId, len) != 0) continue;
                // 名字后面的填充必须为 0；第二个 string 区（+0x28..+0x3F）必须全 0
                bool padOk = true;
                for (size_t k = 0x08 + len; k < 0x18; ++k) if (q[k]) { padOk = false; break; }
                if (!padOk) continue;
                for (size_t k = 0x28; k < 0x40; ++k) if (q[k]) { padOk = false; break; }
                if (!padOk) continue;
                // 排除命中「猫自己身上的装备槽」——那是 CatData 内部的结构（cat+0x9B0 起 5×0x60），
                // 传给 0xCA2E0 会被当成「已经装着的物品」，结果就是物品凭空消失。
                bool insideCat = false;
                for (int k = 0; k < g_catCacheN; ++k) {
                    uintptr_t ca = g_catCache[k];
                    if ((uintptr_t)q >= ca && (uintptr_t)q < ca + 0xD00) { insideCat = true; break; }
                }
                if (insideCat) continue;
                found = (uintptr_t)q;
                break;
            }
        }
        a = (unsigned char*)mbi.BaseAddress + mbi.RegionSize;
    }
    if (!found) { logf("equip_item: instance for %s not found", itemId); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    equip2_fn_t fn = (equip2_fn_t)(base + RVA_EQUIP2);
    logf("equip_item: calling fn=%p cat=%p item=%p id=%s kind=%d", (void*)fn, (void*)cat,
         (void*)found, itemId, kind);
    fn((void*)cat, (void*)found, 0, 0);
    logf("equip_item: call returned");
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("equip_item: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 卸下：0xCA3B0(cat, kind, 0, NULL) 会清空槽位，但不会把物品放回背包。
// 折中方案：清空后直接用控制台 ObtainItem 重新生成一件放回背包（物品无逐件耐久，代价可接受）。
typedef void(__fastcall* unequip_fn_t)(void* cat, int kind, int a3, void* item);

static void unequip_item(int kind) {
    if (g_catCacheN <= 0) { logf("unequip: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("unequip: cat not found"); return; }
    if (kind < 0 || kind > 4) { logf("unequip: bad kind"); return; }
    unsigned char* slot = (unsigned char*)cat + 0x9B0 + (uintptr_t)kind * 0x60;
    char name[48] = {0};
    mc::read_string(slot + 0x08, name, sizeof(name));
    if (!name[0]) { logf("unequip: slot %d empty", kind); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    unequip_fn_t fn = (unequip_fn_t)(base + RVA_EQUIPWRAP);
    logf("unequip: %s slot=%d -> calling 0xCA3B0", name, kind);
    fn((void*)cat, kind, 0, nullptr);
    char cmd[96];
    _snprintf_s(cmd, sizeof(cmd), _TRUNCATE, "ObtainItem %s", name);
    bool ok = exec_direct(cmd);
    logf("unequip: returned, ObtainItem %s ok=%d", name, (int)ok);
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("unequip: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 正式卸下（不新建物品）：先备份槽位里的 item 结构 → 0xCA3B0 清槽 → 0xCA2E0(cat, 备份, 4, 0) 放回背包。
// container=4 来自 UI handler 的反汇编：它在清槽之后正是这样把物品塞回去的。
static void unequip_item2(int kind) {
    if (g_catCacheN <= 0) { logf("unequip2: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("unequip2: cat not found"); return; }
    if (kind < 0 || kind > 4) { logf("unequip2: bad kind"); return; }
    unsigned char* slot = (unsigned char*)cat + 0x9B0 + (uintptr_t)kind * 0x60;
    static unsigned char backup[0x60];
    if (!mc::read_bytes(slot, backup, sizeof(backup))) { logf("unequip2: read slot failed"); return; }
    char name[48] = {0};
    mc::read_string(backup + 0x08, name, sizeof(name));
    if (!name[0]) { logf("unequip2: slot %d empty", kind); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("unequip2: %s slot=%d backup ok, clearing", name, kind);
    ((void(__fastcall*)(void*, int, int, void*))(base + RVA_EQUIPWRAP))((void*)cat, kind, 0, nullptr);
    logf("unequip2: cleared, inserting back via 0xCA2E0 c=4");
    ((void(__fastcall*)(void*, void*, int, int))(base + RVA_EQUIP2))((void*)cat, backup, 4, 0);
    logf("unequip2: insert returned");
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("unequip2: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 2026-12-03 12:0x：程序化卸下——严格复刻 1.2 真机观测到的自然路径：
//   EquipWrap(cat, kind, 0, NULL) 清槽 → insert_item(g_invPtr, 旧item备份, 0, cat_sqlkey) 放回背包。
// 数据来源：cat = hook_cat_info 缓存的 CatData（打开该猫抽屉一次就有）；
//           g_invPtr = hook_ins1 缓存的真实背包对象（手动卸下一次就有）。
static void* g_screen = nullptr;   // 装备界面 screen（hook_ibox_click 从闭包 [rcx] 缓存）
static void* g_inv = nullptr;      // InventoryScreen2（hook_af 每帧从 rcx 缓存；不依赖点击）
static void* g_panel = nullptr;    // 面板对象（hook_panel_sync 第 2 参缓存）
static LONG g_psyncN = 0;
static void* g_psyncOrig = nullptr;
static void __fastcall hook_panel_sync(void* self, void* panel, void* a3, void* a4) {
    LONG n = InterlockedIncrement(&g_psyncN);
    if (panel) g_panel = panel;
    if ((n & 15) == 0) logf("psync n=%ld self=%p panel=%p a3=%p a4=%p", n, self, panel, a3, a4);
    ((void(__fastcall*)(void*, void*, void*, void*))g_psyncOrig)(self, panel, a3, a4);
}

// 2026-12-03 18:36：hook 0x104D50（刷新面板候选）本身——游戏自己调它时记录 panel（rcx）。
// 之后卸下后直接调 0x104D50(g_panel)。序言有栈写（mov [rsp+8],rcx），转发用 __try 包。
static LONG g_refreshN = 0;
static void* g_refreshOrig = nullptr;
static void __fastcall hook_refresh(void* panel) {
    LONG n = InterlockedIncrement(&g_refreshN);
    if (panel) g_panel = panel;
    if ((n & 31) == 0) logf("refresh n=%ld panel=%p", n, panel);
    __try { ((void(__fastcall*)(void*))g_refreshOrig)(panel); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("refresh: trampoline fault"); }
}

// 2026-12-03 18:44：0xCF1D0（Equip2 包装）——点击穿装备的中间层：0xCF1D0(cat, defObj, kind) → 0xCEDD0。
// hook 记录 rcx/rdx/r8d，拿「点击穿装备时真正的 defObj」。
const UINT_PTR RVA_EQUIP2_WRAP = 0xCF1D0;
static LONG g_ewN = 0;
static void* g_ewOrig = nullptr;
static void* g_lastDefObj = nullptr;   // 最近一次「点击穿装备」的 defObj（独立物品实例）
static void* g_lastDefObjCat = nullptr;
static void __fastcall hook_equip2_wrap(void* rcx, void* rdx, int r8d) {
    LONG n = InterlockedIncrement(&g_ewN);
    char nm[48] = {0};
    if (rdx) mc::read_string((char*)rdx + 0x08, nm, sizeof(nm));
    logf("eq2wrap n=%ld rcx=%p rdx=%p r8d=%d name=%s", n, rcx, rdx, r8d, nm);
    if (rdx) { g_lastDefObj = rdx; g_lastDefObjCat = rcx; }
    __try { ((void(__fastcall*)(void*, void*, int))g_ewOrig)(rcx, rdx, r8d); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("eq2wrap: fault"); }
}

// 2026-12-03 18:45：重放点击穿装备——0xCF1D0(缓存的 cat, 缓存的 defObj, 0)。
// 验证「程序化走 UI 中间层」是否可行（不崩、数据/UI 是否变）。
static void equip_replay(void) {
    if (!g_lastDefObjCat || !g_lastDefObj) { logf("equip_replay: no cached def/cat (click-equip once first)"); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    char nm[48] = {0};
    mc::read_string((char*)g_lastDefObj + 0x08, nm, sizeof(nm));
    logf("equip_replay: cat=%p def=%p name=%s", g_lastDefObjCat, g_lastDefObj, nm);
    __try { ((void(__fastcall*)(void*, void*, int))(base + RVA_EQUIP2_WRAP))(g_lastDefObjCat, g_lastDefObj, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("equip_replay: fault"); }
    logf("equip_replay: returned");
}

// 2026-12-03 18:41：hook 0x316350（拖拽/点击穿装备的 handler；内部构造 defObj 后调 0xCEDD0）。
// 目标：记录它的完整参数，之后重放整条链（自然路径，含 UI 刷新）。
const UINT_PTR RVA_EQUIP_DRAG = 0x316350;
static LONG g_dragN = 0;
static void* g_dragOrig = nullptr;
static void __fastcall hook_equip_drag(void* rcx, void* rdx, void* r8, void* r9) {
    LONG n = InterlockedIncrement(&g_dragN);
    logf("expdrag n=%ld rcx=%p rdx=%p r8=%p r9=%p", n, rcx, rdx, r8, r9);
    __try { ((void(__fastcall*)(void*, void*, void*, void*))g_dragOrig)(rcx, rdx, r8, r9); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("expdrag: trampoline fault"); }
}
static LONG g_ceddN = 0;
static void* g_ceddOrig = nullptr;
static void __fastcall hook_cedd(void* cat, void* outBuf, void* defObj, int flag) {
    LONG n = InterlockedIncrement(&g_ceddN);
    char nm[48] = {0};
    if (defObj) mc::read_string((char*)defObj + 0x08, nm, sizeof(nm));
    logf("cedd n=%ld cat=%p outBuf=%p defObj=%p flag=%d defname=%s", n, cat, outBuf, defObj, flag, nm);
    __try { ((void(__fastcall*)(void*, void*, void*, int))g_ceddOrig)(cat, outBuf, defObj, flag); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("cedd: trampoline fault"); }
}
typedef void* (*FnGetObj_t)(void*);
typedef void (*FnReset_t)(void*);
typedef void (*FnBind_t)(void*, void*);
static void dump_screen_boxes(const char* tag);   // 定义在 IBox click hook 后

// 2026-12-03 19:38：刷新 = 调 0x359C30(Inv) 重排所有 box。
// 依据（F-backpack-ui）：背包栏与装备栏是同一个 box 数组；0x357C90 建表时每件物品都有 box；
// 卸下后 0x359930 把 map 值改成 -1，0x359C30 按 map 给每个 box 写 +0xB8/+0xC0/+0xC8 目标位置。
// 不要清 box、不要移除 box、不要重绑——box 本身是对的，只是目标位置没更新。
static bool refresh_box_by_key(unsigned long long key) {
    (void)key;
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    void* inv1 = g_inv;
    if (!inv1 && g_screen) inv1 = *(void**)((char*)g_screen + 0x38);
    if (!inv1) { logf("refresh_box: no inv (open equip screen first)"); return false; }
    __try {
        ((void (*)(void*))(base + 0x359C30))(inv1);
        logf("refresh_box: 0x359C30 repack done inv=%p", inv1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("refresh_box: 0x359C30 fault"); }
    return false;
}

// 2026-12-03 19:1x：ItemStore 全局解析（defobj 路结论；0x359930 用 [0x1403E6C0]，
// defobj 报告写 *(0x13FE6C0)，两者都打印对比，先信 0x13FE6C0）。
static void* g_gamePtr = nullptr;
static void* g_storePtr = nullptr;
static void resolve_store() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    g_gamePtr = nullptr; g_storePtr = nullptr;
    __try { g_gamePtr = *(void**)(base + 0x1411D90); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { g_storePtr = *(void**)(base + 0x13FE6C0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    void* s2 = nullptr;
    if (g_gamePtr) { __try { s2 = *(void**)((char*)g_gamePtr + 0x588); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    void* s3 = nullptr;
    __try { s3 = *(void**)(base + 0x1403E6C0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("store: game=%p s1=0x13FE6C0=%p s2=game+0x588=%p s3=0x1403E6C0=%p", g_gamePtr, g_storePtr, s2, s3);
    if (!g_storePtr) g_storePtr = s2;
    if (!g_storePtr) g_storePtr = s3;
}

struct ScanVec { int cap; int size; void** data; };

// 2026-12-03 19:1x：枚举一个 ItemStore 分组（group 0/1/2），打印 key/name。
static void store_scan(int group) {
    resolve_store();
    if (!g_storePtr) { logf("store_scan: no store"); return; }
    unsigned char filter1[0x80];
    memset(filter1, 0, sizeof(filter1));
    ScanVec vec1 = {0, 0, nullptr};
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    __try {
        ((void (*)(void*, ScanVec*, int, void*))(base + 0x2EECF0))(g_storePtr, &vec1, group, filter1);
        logf("store_scan: group=%d size=%d cap=%d data=%p", group, vec1.size, vec1.cap, vec1.data);
        for (int i = 0; i < vec1.size && i < 40; i++) {
            void* item1 = vec1.data[i];
            if (!item1) continue;
            unsigned long long k1 = *(unsigned long long*)((char*)item1);
            char nm1[48] = {0};
            mc::read_string((char*)item1 + 8, nm1, sizeof(nm1));
            logf("store_scan: g%d[%d] item=%p key=%llu name=%s", group, i, item1, k1, nm1);
        }
        if (vec1.data) ((void (*)(void*))(base + 0xD75354))(vec1.data);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("store_scan: fault group=%d", group); }
}

// 2026-12-03 19:1x：按 item key 穿一件背包/仓库物品。
// 步骤（defobj 路最小序列）：枚举 store 分组 → 找 item+0==key → 0x5EC60 深拷贝到本地 0x60
// → 0xCF1D0(cat, &local, destKind=0, flag=0) → refresh_box_by_key(key)。
// 注意：0xCF1D0 会释放源 item（store 节点），所以必须先深拷贝；local 的 string 暂不释放（测试期泄漏可接受）。
static void equip_by_key(unsigned long long key, int group) {
    if (!g_lastCat) { logf("equip_key: no cat (open a cat drawer first)"); return; }
    resolve_store();
    if (!g_storePtr) { logf("equip_key: no store"); return; }
    unsigned char filter1[0x80];
    memset(filter1, 0, sizeof(filter1));
    ScanVec vec1 = {0, 0, nullptr};
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    void* item1 = nullptr;
    __try {
        ((void (*)(void*, ScanVec*, int, void*))(base + 0x2EECF0))(g_storePtr, &vec1, group, filter1);
        for (int i = 0; i < vec1.size && i < 4096; i++) {
            void* it1 = vec1.data[i];
            if (!it1) continue;
            if (*(unsigned long long*)((char*)it1) == key) { item1 = it1; break; }
        }
        logf("equip_key: group=%d size=%d found=%p", group, vec1.size, item1);
        if (vec1.data) ((void (*)(void*))(base + 0xD75354))(vec1.data);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("equip_key: enum fault"); return; }
    if (!item1) { logf("equip_key: key=%llu not found", key); return; }
    char nm1[48] = {0};
    mc::read_string((char*)item1 + 8, nm1, sizeof(nm1));
    // 2026-12-03 19:39 实测：memset(0)+0x5EC60(local,item) 后 local+8 名字乱码、0xCEDD0 fault。
    // 0x5EC60 的 dst 需要合法默认 item 结构（非全 0）。改为直接传 store item：
    // 0xCEDD0 内部自己 0x5EC60(slot,defObj) 深拷贝到合法槽，0xCF1D0 之后 0x2EFC30 删源（预期）。
    logf("equip_key: cat=%p item=%p key=%llu name=%s -> 0xCF1D0 (direct)", g_lastCat, item1, key, nm1);
    __try {
        ((void (*)(void*, void*, int, int))(base + 0xCF1D0))((void*)g_lastCat, item1, 0, 0);
        logf("equip_key: 0xCF1D0 returned");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("equip_key: 0xCF1D0 fault"); }
    refresh_box_by_key(key);
}

// 2026-12-03 19:3x：box 原始字段捕获/打印——diff「位置/归属」字段用。
// 用法：__box_capture__ <key> → __box_dump__；重进后重新 capture 同名 key 再 dump。
static void* g_capBox = nullptr;
static void box_capture(unsigned long long key) {
    g_capBox = nullptr;
    if (!g_screen) { logf("box_capture: no screen"); return; }
    __try {
        void* cont1 = *(void**)((char*)g_screen + 0x38);
        if (!cont1) { logf("box_capture: no container"); return; }
        int cnt1 = *(int*)((char*)cont1 + 0xAC);
        void** arr1 = *(void***)((char*)cont1 + 0xB0);
        for (int i = 0; i < cnt1 && i < 256; i++) {
            void* box1 = arr1[i];
            if (!box1) continue;
            if (*(unsigned long long*)((char*)box1 + 0x58) == key) { g_capBox = box1; break; }
        }
        logf("box_capture: key=%llu box=%p", key, g_capBox);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("box_capture: fault"); }
}
static void box_dump_cached() {
    if (!g_capBox) { logf("box_dump: nothing captured"); return; }
    __try {
        logf("box_dump: box=%p", g_capBox);
        for (int off = 0; off < 0x108; off += 8) {
            unsigned long long v = *(unsigned long long*)((char*)g_capBox + off);
            logf("box_dump: +%03x = %016llx", off, v);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("box_dump: fault"); }
}

// 2026-12-03 19:5x：切换装备界面当前猫（等价于点左/右箭头）。CatSelector=[Inv+0x50]；
// 0xE67A0(sel,key) 写 sel+0x88(当前key)/+0x78(下标)/+0x80(动画)；0x35AF10 每帧把 +0x88 缓存到 Inv+0x108。
static void switch_cat(int delta) {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    void* inv1 = g_inv;
    if (!inv1 && g_screen) inv1 = *(void**)((char*)g_screen + 0x38);
    if (!inv1) { logf("switch_cat: no inv (open equip screen first)"); return; }
    void* csel1 = *(void**)((char*)inv1 + 0x50);
    if (!csel1) { logf("switch_cat: no selector"); return; }
    __try {
        void* game1 = ((void* (*)(void*))(base + 0x95340))(csel1);
        if (!game1) { logf("switch_cat: no game"); return; }
        unsigned int n1 = *(unsigned int*)((char*)game1 + 0x5BC);
        unsigned long long* keys1 = *(unsigned long long**)((char*)game1 + 0x5C0);
        if (n1 == 0 || !keys1) { logf("switch_cat: empty cat list"); return; }
        int idx1 = *(int*)((char*)csel1 + 0x78);
        int k1 = ((idx1 + delta) % (int)n1 + (int)n1) % (int)n1;
        unsigned long long key1 = keys1[k1];
        logf("switch_cat: sel=%p n=%u idx=%d delta=%d -> k=%d key=%llu", csel1, n1, idx1, delta, k1, key1);
        ((void (*)(void*, unsigned long long))(base + 0xE67A0))(csel1, key1);
        logf("switch_cat: done [0x88]=%llu [0x78]=%d",
             *(unsigned long long*)((char*)csel1 + 0x88), *(int*)((char*)csel1 + 0x78));
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("switch_cat: fault"); }
}

static bool hc_valid(void* hc, int key);
static void* find_housecat(int key, bool rebuild);
// 2026-12-03 21:4x：P3 批量移动（写 HouseCat+0xE8）+ 撤销快照 + 批量标记（写 CatData+0x38）。
static struct { unsigned long long key; void* hc; void* oldRoom; } g_moveUndo[256];
static int g_moveUndoN = 0;
static void move_cats(const char* keysCsv, int refKey, void* roomOverride = nullptr) {
    void* refHc = nullptr;
    void* room = roomOverride;
    if (!room) {
        refHc = find_housecat(refKey, false);   // 先吃 keeper 预建的表；没有再全速重建
        if (!refHc) refHc = find_housecat(refKey, true);
        if (!refHc) { logf("move_cats: ref %d not found", refKey); return; }
        room = *(void**)((char*)refHc + 0xE8);
        if (!room) { logf("move_cats: ref room null"); return; }
    }
    g_moveUndoN = 0;
    char buf[4096]; strcpy_s(buf, keysCsv);
    char* ctx = nullptr; char* tok = strtok_s(buf, ",", &ctx);
    while (tok && g_moveUndoN < 256) {
        int k = atoi(tok);
        void* hc = find_housecat(k, false);
        if (hc && hc != refHc) {
            void* old = *(void**)((char*)hc + 0xE8);
            g_moveUndo[g_moveUndoN].key = (unsigned long long)k;
            g_moveUndo[g_moveUndoN].hc = hc;
            g_moveUndo[g_moveUndoN].oldRoom = old;
            g_moveUndoN++;
            *(void**)((char*)hc + 0xE8) = room;
            logf("move_cats: %d -> room %p (was %p)", k, room, old);
        } else {
            logf("move_cats: %d not found", k);
        }
        tok = strtok_s(nullptr, ",", &ctx);
    }
    logf("move_cats: done n=%d", g_moveUndoN);
}
static void undo_move() {
    int n = 0;
    for (int i = 0; i < g_moveUndoN; i++) {
        if (g_moveUndo[i].hc && hc_valid(g_moveUndo[i].hc, (int)g_moveUndo[i].key)) {
            *(void**)((char*)g_moveUndo[i].hc + 0xE8) = g_moveUndo[i].oldRoom;
            n++;
        }
    }
    logf("undo_move: restored n=%d", n);
    g_moveUndoN = 0;
}
static void mark_cats(const char* keysCsv, const char* mark) {
    unsigned long long base = (unsigned long long)g_mj.GetGameBase();
    void* game1 = *(void**)(base + 0x1411D90);
    if (!game1) { logf("mark_cats: no game"); return; }
    void* catMap = *(void**)((char*)game1 + 0x598);
    if (!catMap) { logf("mark_cats: no catmap"); return; }
    char buf[4096]; strcpy_s(buf, keysCsv);
    char* ctx = nullptr; char* tok = strtok_s(buf, ",", &ctx);
    int n = 0;
    while (tok) {
        int k = atoi(tok);
        void* cat = ((void* (*)(void*, unsigned long long))(base + 0xDC110))(catMap, (unsigned long long)k);
        if (cat) {
            size_t len = strlen(mark);
            if (len <= 0xF) {
                memcpy((char*)cat + 0x38, mark, len + 1);
                *(unsigned long long*)((char*)cat + 0x48) = len;
                *(unsigned long long*)((char*)cat + 0x50) = 0xF;
                n++;
            }
        }
        tok = strtok_s(nullptr, ",", &ctx);
    }
    logf("mark_cats: '%s' n=%d", mark, n);
}

static void unequip_current(int kind) {
    if (!g_lastCat) { logf("unequip_cur: no cat (open a cat drawer first)"); return; }
    if (kind < 0 || kind > 4) { logf("unequip_cur: bad kind %d", kind); return; }
    uintptr_t cat = (uintptr_t)g_lastCat;
    static unsigned char backup[0x60];
    unsigned char* slot = (unsigned char*)cat + 0x9B0 + (uintptr_t)kind * 0x60;
    if (!mc::read_bytes(slot, backup, sizeof(backup))) { logf("unequip_cur: read slot failed"); return; }
    char name[48] = {0};
    mc::read_string(backup + 0x08, name, sizeof(name));
    if (!name[0]) { logf("unequip_cur: slot %d empty", kind); return; }
    long long key = -1;
    mc::read_bytes((const void*)(cat + 0xC48), &key, 8);
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("unequip_cur: cat=%p key=%lld kind=%d item=%s", (void*)cat, key, kind, name);
    // 2026-12-03 17:37 实测：a3=5 会把物品塞进 container=5（不是背包）→ 物品消失；a3=0 才是点击卸下的正确值
    // （ins1 container=0，物品回背包）。UI 品质背景残留是「数据对了、UI 没刷新」的另一个问题，与 a3 无关。
    // 2026-12-03 19:3x：卸下前 capture 目标 box 并 dump，用于 diff「位置/归属」字段。
    unsigned long long itemKey0 = *(unsigned long long*)(backup + 0x00);
    box_capture(itemKey0);
    box_dump_cached();
    ((void(__fastcall*)(void*, int, int, void*))(base + RVA_EQUIPWRAP))((void*)cat, kind, 0, nullptr);
    logf("unequip_cur: cleared (EquipWrap handles item return)");
    dump_screen_boxes("unequip_cur");
    // 2026-12-03 19:1x：按 item key 刷新 box（照抄 0x35CE80 的 0x35D63B..0x35D667）。
    // 旧版按 owner==cat / kind 匹配已作废：Box+0x18 是 item 指针；Box+0x58 才是 item key。
    {
        unsigned long long itemKey1 = *(unsigned long long*)(backup + 0x00);
        logf("unequip_cur: refresh itemKey=%llu", itemKey1);
        refresh_box_by_key(itemKey1);
        box_dump_cached();   // 卸下+清空后的同一 box
    }
    // 0x104D50 是 Character 数值重算，不是面板刷新——撤回（handoff 0.9）。
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("unequip_cur: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 2026-12-03 18:38：穿装备路径测试——0xCEDD0(cat, &outBuf, &defObj, flag=1)。
// defObj = item 实例（+0x08 名字，0x2ED690 证实）；先用 cat 的 kind0 槽物品当 defObj（重穿同一件）。
static void equip_test_cedd(void) {
    if (!g_lastCat) { logf("equip_test: no cat"); return; }
    uintptr_t cat = (uintptr_t)g_lastCat;
    static unsigned char buf[0x200];
    memset(buf, 0, sizeof(buf));
    void* defObj = (void*)((char*)cat + 0x9B0);   // 槽 0 的 item 结构
    char nm[48] = {0};
    mc::read_string((char*)defObj + 0x08, nm, sizeof(nm));
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("equip_test: cat=%p def=%p name=%s", (void*)cat, defObj, nm);
    ((void(__fastcall*)(void*, void*, void*, int))(base + 0xCEDD0))((void*)cat, buf, defObj, 1);
    logf("equip_test: returned");
}

// 2026-12-03 18:40：穿装备——0xCEDD0(cat, &outBuf, defObj=背包物品实例, flag=0)。
// defObj 用 hook_ins1 缓存的「最近放进背包的物品」（真实例，不在槽上，清槽不会销毁它）。
static void equip_apply(void) {
    if (!g_lastCat) { logf("equip_apply: no cat"); return; }
    if (!g_lastInvItem) { logf("equip_apply: no item (put one into backpack first)"); return; }
    uintptr_t cat = (uintptr_t)g_lastCat;
    static unsigned char buf[0x200];
    memset(buf, 0, sizeof(buf));
    char nm[48] = {0};
    mc::read_string((char*)g_lastInvItem + 0x08, nm, sizeof(nm));
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("equip_apply: cat=%p item=%p name=%s", (void*)cat, g_lastInvItem, nm);
    ((void(__fastcall*)(void*, void*, void*, int))(base + 0xCEDD0))((void*)cat, buf, g_lastInvItem, 0);
    logf("equip_apply: returned");
}

// 观测：物品「归属/入包」候选函数，看手动卸下时到底谁被调用。
// 背包容器对象（inv）：手动卸下时由游戏传进 0x2E13F0。
// 一旦观测到就缓存——之后程序化卸下直接用它，不用再猜。

static void* g_ins1Orig = nullptr;
static void __fastcall hook_ins1(void* inv, void* item, int container, long long key) {
    char nm[48] = {0};
    if (item) mc::read_string((char*)item + 0x08, nm, sizeof(nm));
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    // 抓调用者的返回地址（模块范围内），用来往上找「背包对象从哪来」
    char stk[260] = {0};
    int sl = 0;
    uint64_t* sp = (uint64_t*)_AddressOfReturnAddress();
    for (int i = 1; i < 12 && sl < (int)sizeof(stk) - 20; ++i) {
        uint64_t v = 0;
        __try { v = sp[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (v > base && v < base + 0x2000000ull)
            sl += _snprintf_s(stk + sl, sizeof(stk) - sl, _TRUNCATE, "0x%llX ",
                              (unsigned long long)(v - base));
    }
    logf("ins1 inv=%p item=%p container=%d key=%lld name=%s stack=%s", inv, item, container, key, nm, stk);
    if (inv) g_invPtr = inv;
    if (item) g_lastInvItem = item;   // 2026-12-03：穿装备的 defObj（独立物品实例）
    ((void(__fastcall*)(void*, void*, int, long long))g_ins1Orig)(inv, item, container, key);
}

static void* g_ins2Orig = nullptr;
static void __fastcall hook_ins2(void* container, void* item) {    char nm[48] = {0};
    if (item) mc::read_string((char*)item + 0x08, nm, sizeof(nm));
    logf("ins2 container=%p item=%p name=%s", container, item, nm);
    if (container && !g_invPtr) g_invPtr = (void*)((char*)container - 0x38);  // 容器在 inv+0x38
    ((void(__fastcall*)(void*, void*))g_ins2Orig)(container, item);
}

// 2026-12-03 17:38：UI 点击/拖拽事件入口（0x6366D0，调 0x317A50 卸下 handler）。
// 目标：记录游戏真实点击时的 UI 对象参数，之后重放同一条链路让 UI 自己刷新（装备/卸下全走它）。
static LONG g_uiN = 0;
static void* g_uiOrig = nullptr;
static void __fastcall hook_ui_event(void* rcx, int edx, void* r8, void* r9) {
    LONG n = InterlockedIncrement(&g_uiN);
    if ((n & 31) == 0 || edx >= 3) {
        logf("uievent rcx=%p edx=%d r8=%p r9=%p", rcx, edx, r8, r9);
    }
    ((void(__fastcall*)(void*, int, void*, void*))g_uiOrig)(rcx, edx, r8, r9);
}

// 2026-12-03 17:55：InventoryItemBox::click 的 lambda 体（0x35CE80，rcx=闭包，[rcx]=screen）。
// 目标：缓存 screen，之后枚举 host=[screen+0x38] 的 box（+0x58 key / +0x60 kind / +0x68 名称），
// 卸下后对「key==旧物品」的 box 做游戏自己的清空三连（0x996AB0 → 0x9C4260 → box+0x58=-1）。
static LONG g_iboxN = 0;
static void* g_iboxOrig = nullptr;
static void __fastcall hook_ibox_click(void* closure) {
    LONG n = InterlockedIncrement(&g_iboxN);
    __try {
        void* scr = closure ? *(void**)closure : nullptr;
        if (scr) g_screen = scr;
        logf("iboxclick n=%ld closure=%p screen=%p", n, closure, scr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ((void(__fastcall*)(void*))g_iboxOrig)(closure);
}

// 2026-12-03 17:55：枚举装备界面的格子（host=[screen+0x38]，count=+0xAC，array=+0xB0）。
static void dump_screen_boxes(const char* tag) {
    if (!g_screen) { logf("%s: no screen (click a slot first)", tag); return; }
    // 2026-12-03 18:26：打印当前猫 5 个槽 item 的实例 key（item+0x54），用于和 box key 对比。
    if (g_lastCat) {
        for (int k = 0; k < 5; k++) {
            unsigned int ik = 0;
            mc::read_bytes((const void*)((uintptr_t)g_lastCat + 0x9B0 + (uintptr_t)k * 0x60 + 0x54), &ik, 4);
            logf("%s: cat_slot[%d] itemkey=%u", tag, k, ik);
        }
    }
    __try {
        void* host = *(void**)((char*)g_screen + 0x38);
        if (!host) { logf("%s: screen=%p host=null", tag, g_screen); return; }
        int cnt = *(int*)((char*)host + 0xAC);
        void** arr = *(void***)((char*)host + 0xB0);
        logf("%s: screen=%p host=%p boxes=%d", tag, g_screen, host, cnt);
        for (int i = 0; i < cnt && i < 80; ++i) {
            void* box = arr[i];
            if (!box) continue;
            long long k = *(long long*)((char*)box + 0x58);
            int kd = *(int*)((char*)box + 0x60);
            long long owner = 0, objptr = 0, p20 = 0, p30 = 0, p50 = 0;
            __try { owner = *(long long*)((char*)box + 0x18); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try { objptr = *(long long*)((char*)box + 0x28); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try { p20 = *(long long*)((char*)box + 0x20); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try { p30 = *(long long*)((char*)box + 0x30); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try { p50 = *(long long*)((char*)box + 0x50); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            char nm[64] = {0};
            mc::read_string((char*)box + 0x68, nm, sizeof(nm));
            char itemname[64] = {0};
            if (p30) { __try { mc::read_string((char*)p30 + 0x08, itemname, sizeof(itemname)); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
            logf("%s: box[%d]=%p key=%lld kind=%d owner=%lld obj=%lld p20=%lld p30=%lld p50=%lld name=%s item=%s",
                 tag, i, box, k, kd, owner, objptr, p20, p30, p50, nm, itemname);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("%s: box enum fault", tag); }
}

// 正式卸下：备份槽位 → 0xCA3B0 清槽 → 0x2E13F0(inv, 备份, 0, sqlkey) 放回背包。
// 需要先通过一次手动操作（或任何一次 ins1/ins2 调用）学到 g_invPtr。
static void unequip_item3(int kind) {
    if (g_catCacheN <= 0) { logf("unequip3: no cat cache"); return; }
    if (!g_invPtr) { logf("unequip3: inventory object unknown yet (manual unequip once)"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("unequip3: cat not found"); return; }
    if (kind < 0 || kind > 4) { logf("unequip3: bad kind"); return; }
    unsigned char* slot = (unsigned char*)cat + 0x9B0 + (uintptr_t)kind * 0x60;
    static unsigned char backup[0x60];
    if (!mc::read_bytes(slot, backup, sizeof(backup))) { logf("unequip3: read slot failed"); return; }
    char nm[48] = {0};
    mc::read_string(backup + 0x08, nm, sizeof(nm));
    if (!nm[0]) { logf("unequip3: slot %d empty", kind); return; }
    int64_t key = -1;
    mc::rd((const void*)cat, 0xC48, key);
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("unequip3: %s kind=%d inv=%p key=%lld -> clear+insert", nm, kind, g_invPtr, (long long)key);
    ((void(__fastcall*)(void*, int, int, void*))(base + RVA_EQUIPWRAP))((void*)cat, kind, 0, nullptr);
    ((void(__fastcall*)(void*, void*, int, long long))(base + RVA_INSERT_ITEM))(g_invPtr, backup, 0, key);
    logf("unequip3: done");
}

// 展开背包容器：inv+0x38 / inv+0x78 各是一个容器对象，里面才是真正的物品实例指针。
// 这是「别再全内存扫」的关键一步。
static void dump_inv_containers() {
    if (!g_invPtr) { logf("invscan: inv unknown (do one manual unequip first)"); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("invscan: inv=%p base=%p", g_invPtr, (void*)base);
    for (int ci = 0; ci < 2; ++ci) {
        uintptr_t coff = ci ? 0x78 : 0x38;
        uint64_t cptr = 0;
        if (!mc::rd(g_invPtr, coff, cptr) || !cptr) { logf("invscan: container %d at +0x%llX empty", ci, (unsigned long long)coff); continue; }
        // 容器头通常是 begin/end/cap 三个指针
        uint64_t b0 = 0, b1 = 0, b2 = 0;
        mc::rd((const void*)cptr, 0, b0);
        mc::rd((const void*)cptr, 8, b1);
        mc::rd((const void*)cptr, 0x10, b2);
        logf("invscan: container %d = %p  begin=%p end=%p cap=%p", ci, (void*)cptr, (void*)b0, (void*)b1, (void*)b2);
        int n = 0;
        if (b0 && b1 && b1 >= b0 && (b1 - b0) % 8 == 0 && (b1 - b0) / 8 < 200) {
            int cnt = (int)((b1 - b0) / 8);
            for (int k = 0; k < cnt && k < 24; ++k) {
                uint64_t it = 0;
                if (!mc::rd((const void*)b0, (uintptr_t)k * 8, it) || !it) continue;
                char nm[48] = {0};
                mc::read_string((const char*)it + 0x08, nm, sizeof(nm));
                if (nm[0]) { logf("invscan:   [%d] item=%p name=%s", k, (void*)it, nm); ++n; }
            }
        }
        logf("invscan: container %d items with names=%d", ci, n);
    }
}

// 真正的背包容器：0xCA2E0 里从全局 G（RVA 0x13C7560）取 G+0x38 / G+0x78 两个哈希表。
// 表布局（0x2E24D0 反汇编）：[+0x08]=空槽哨兵、[+0x18]=桶数组、[+0x30]=mask；桶 16 字节：key(u64)、value(u64)。
static void dump_inv_maps() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uint64_t G = 0;
    if (!mc::rd((const void*)base, 0x13C7560, G) || !G) { logf("invmap: global G null"); return; }
    logf("invmap: G=%p", (void*)G);
    for (int mi = 0; mi < 2; ++mi) {
        uintptr_t off = mi ? 0x78 : 0x38;
        uint64_t sentinel = 0, table = 0, size = 0, mask = 0;
        mc::rd((const void*)G, off + 0x08, sentinel);
        mc::rd((const void*)G, off + 0x10, size);
        mc::rd((const void*)G, off + 0x18, table);
        mc::rd((const void*)G, off + 0x30, mask);
        logf("invmap: map%d off=0x%llX sentinel=%llX size=%llu table=%p mask=%llu",
             mi, (unsigned long long)off, (unsigned long long)sentinel,
             (unsigned long long)size, (void*)table, (unsigned long long)mask);
        if (!table || mask > 0x10000) continue;
        int found = 0;
        for (uint64_t k = 0; k <= mask && found < 24; ++k) {
            uint64_t key = 0, val = 0;
            if (!mc::rd((const void*)table, (uintptr_t)k * 16, key)) break;
            if (!mc::rd((const void*)table, (uintptr_t)k * 16 + 8, val)) break;
            if (key == sentinel || !val) continue;
            char nm[48] = {0};
            mc::read_string((const char*)val + 0x20, nm, sizeof(nm));
            logf("invmap:   key=%llX item=%p name=%s", (unsigned long long)key, (void*)val, nm);
            ++found;
        }
        logf("invmap: map%d entries=%d", mi, found);
    }
}

// 背包哈希表（真正的物品来源）：G = *(base+0x13C7560)，表在 G+0x38。
// 物品对象布局（0x80）：
//   +0x10 u64 类型 id、+0x20 std::string 名字（size@+0x30, cap@+0x38）、
//   +0x40 第二个 string（空，cap@+0x58）、+0x60 u32 x2、+0x6C u32 实例序号、+0x70 0xFF
static uint64_t g_mapSentinel = 0, g_mapTable = 0, g_mapMask = 0;

static bool load_bag_map() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uint64_t G = 0;
    if (!mc::rd((const void*)base, 0x13C7560, G) || !G) return false;
    if (!mc::rd((const void*)G, 0x38 + 0x08, g_mapSentinel)) return false;
    if (!mc::rd((const void*)G, 0x38 + 0x18, g_mapTable)) return false;
    if (!mc::rd((const void*)G, 0x38 + 0x30, g_mapMask)) return false;
    return g_mapTable && g_mapMask < 0x10000;
}

static uint64_t find_bag_item(const char* id) {
    if (!load_bag_map()) return 0;
    for (uint64_t k = 0; k <= g_mapMask; ++k) {
        uint64_t key = 0, val = 0;
        if (!mc::rd((const void*)g_mapTable, (uintptr_t)k * 16, key)) break;
        if (!mc::rd((const void*)g_mapTable, (uintptr_t)k * 16 + 8, val)) break;
        if (key == g_mapSentinel || !val) continue;
        char nm[48] = {0};
        mc::read_string((const char*)val + 0x20, nm, sizeof(nm));
        if (nm[0] && strcmp(nm, id) == 0) return val;
    }
    return 0;
}

// 背包对象(0x80) → 扁平结构(0x60)：0xCA2E0 只吃扁平结构。
// 实测映射：类型 id ← +0x10；名字 ← +0x20；+0x48..+0x58 ← +0x60..+0x70。
static void bag_to_flat(const unsigned char* bag, unsigned char* flat) {
    memset(flat, 0, 0x60);
    uint64_t typeId = 0;
    memcpy(&typeId, bag + 0x10, 8);
    *(uint64_t*)flat = typeId;
    char nm[64] = {0};
    mc::read_string((const char*)bag + 0x20, nm, sizeof(nm));
    size_t n = strlen(nm);
    if (n <= 15) {
        memcpy(flat + 0x08, nm, n);
        *(uint64_t*)(flat + 0x08 + 0x10) = n;
        *(uint64_t*)(flat + 0x08 + 0x18) = 15;
    } else {
        // 超过 SSO(15)：堆分配，指针/长度/容量 三段
        char* p = (char*)HeapAlloc(GetProcessHeap(), 0, n + 1);
        if (p) {
            memcpy(p, nm, n + 1);
            *(char**)(flat + 0x08) = p;
            *(uint64_t*)(flat + 0x08 + 0x10) = n;
            *(uint64_t*)(flat + 0x08 + 0x18) = n;   // 容量 = 长度即合法
        }
    }
    // 第二个 string 空
    *(uint64_t*)(flat + 0x28 + 0x18) = 15;
    memcpy(flat + 0x48, bag + 0x60, 0x10);   // +0x48..+0x57 ← +0x60..+0x6F
    flat[0x58] = bag[0x70];
    *(int*)(flat + 0x5C) = 0;
}

// 从背包哈希表取物品 → 转成扁平结构 → 0xCA2E0(cat, &flat, 0, 0)
static void equip_from_map(const char* itemId) {
    if (g_catCacheN <= 0) { logf("equip_map: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("equip_map: cat not found"); return; }
    uint64_t item = find_bag_item(itemId);
    if (!item) { logf("equip_map: %s not in bag map", itemId); return; }
    static unsigned char bagObj[0x100];
    if (!mc::read_bytes((const void*)item, bagObj, sizeof(bagObj))) { logf("equip_map: read bag obj failed"); return; }
    static unsigned char flat[0x60];
    bag_to_flat(bagObj, flat);
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("equip_map: cat=%p bag=%p id=%s typeId=%llu -> 0xCA2E0(flat)", (void*)cat, (void*)item,
         itemId, (unsigned long long)*(uint64_t*)flat);
    ((void(__fastcall*)(void*, void*, int, int))(base + RVA_EQUIP2))((void*)cat, flat, 0, 0);
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("equip_map: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 找「猫表」：在 G 对象前 0x200 字节里按哈希表头试探（sentinel/table/mask），
// 用 is_catdata + valid_cat 验证 value 是不是 CatData。
static void dump_cats_map() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uint64_t G = 0;
    if (!mc::rd((const void*)base, 0x13C7560, G) || !G) { logf("catsmap: G null"); return; }
    for (uintptr_t off = 0; off < 0x200; off += 8) {
        uint64_t sentinel = 0, table = 0, mask = 0;
        if (!mc::rd((const void*)G, off + 0x08, sentinel)) continue;
        if (!mc::rd((const void*)G, off + 0x18, table)) continue;
        if (!mc::rd((const void*)G, off + 0x30, mask)) continue;
        if (!table || mask == 0 || mask > 0x4000) continue;
        int cats = 0, items = 0;
        char sample[64] = {0};
        for (uint64_t k = 0; k <= mask && k < 128; ++k) {
            uint64_t key = 0, val = 0;
            if (!mc::rd((const void*)table, (uintptr_t)k * 16, key)) break;
            if (!mc::rd((const void*)table, (uintptr_t)k * 16 + 8, val)) break;
            if (key == sentinel || !val) continue;
            static unsigned char cb[0xD10];
            if (mc::read_bytes((const void*)val, cb, sizeof(cb)) && mc::is_catdata(cb)) {
                mc::CatInfo ci;
                mc::read_cat(cb, ci);
                if (!sample[0]) strcpy_s(sample, ci.name);
                ++cats;
            } else {
                char nm[32] = {0};
                mc::read_string((const char*)val + 0x20, nm, sizeof(nm));
                if (nm[0]) ++items;
            }
        }
        if (cats || items)
            logf("catsmap: off=0x%llX mask=%llu cats=%d items=%d sample=%s",
                 (unsigned long long)off, (unsigned long long)mask, cats, items, sample);
    }
}

// 卸下（已禁用 2026-11-23 00:10）：手工构造的背包对象缺少 +0x00/+0x08 的定义引用，
// 游戏渲染成「不明物体」并崩溃。必须改用游戏自己的「按物品定义创建背包对象」路径。
static void unequip_map(int kind) {
    (void)kind;
    logf("unequip_map: DISABLED (synthetic bag object lacks +0/+8 refs -> unknown item -> crash)");
    return;
}
#if 0
    if (g_catCacheN <= 0) { logf("unequip_map: no cat cache"); return; }
    uintptr_t cat = 0;
    static unsigned char cbuf[0xD10];
    for (int i = 0; i < g_catCacheN; ++i) {
        if (!mc::read_bytes((const void*)g_catCache[i], cbuf, sizeof(cbuf))) continue;
        mc::CatInfo ci;
        mc::read_cat(cbuf, ci);
        if (strcmp(ci.name, "鸣人") == 0) { cat = g_catCache[i]; break; }
    }
    if (!cat) { logf("unequip_map: cat not found"); return; }
    if (kind < 0 || kind > 4) { logf("unequip_map: bad kind"); return; }
    unsigned char* slot = (unsigned char*)cat + 0x9B0 + (uintptr_t)kind * 0x60;
    static unsigned char flat[0x60];
    if (!mc::read_bytes(slot, flat, sizeof(flat))) { logf("unequip_map: read slot failed"); return; }
    char nm[48] = {0};
    mc::read_string(flat + 0x08, nm, sizeof(nm));
    if (!nm[0]) { logf("unequip_map: slot %d empty", kind); return; }
    int64_t key = -1;
    mc::rd((const void*)cat, 0xC48, key);
    // 扁平 → 背包对象（0x80）：+0x10/+0x18 类型 id；+0x20 名字；+0x60..+0x70 数值
    static unsigned char bagObj[0x80];
    memset(bagObj, 0, sizeof(bagObj));
    *(uint64_t*)(bagObj + 0x10) = *(uint64_t*)flat;
    *(uint64_t*)(bagObj + 0x18) = *(uint64_t*)flat;
    memcpy(bagObj + 0x20, flat + 0x08, 0x20);   // 名字 string 头 + 内容（SSO）
    *(uint64_t*)(bagObj + 0x40 + 0x18) = 15;     // 第二 string cap
    memcpy(bagObj + 0x60, flat + 0x48, 0x10);
    bagObj[0x70] = flat[0x58];
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uint64_t G = 0;
    mc::rd((const void*)base, 0x13C7560, G);
    logf("unequip_map: %s kind=%d G=%p key=%lld -> clear+insert", nm, kind, (void*)G, (long long)key);
    ((void(__fastcall*)(void*, int, int, void*))(base + RVA_EQUIPWRAP))((void*)cat, kind, 0, nullptr);
    ((void(__fastcall*)(void*, void*, int, long long))(base + RVA_INSERT_ITEM))((void*)G, bagObj, 0, key);
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("unequip_map: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}
#endif

// 清理背包表里「名字为空」的坏条目（我之前合成对象留下的）：key 置哨兵、size 减一。
static void purge_blank_items() {
    if (!load_bag_map()) { logf("purge: bag map not readable"); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uint64_t G = 0;
    mc::rd((const void*)base, 0x13C7560, G);
    uint64_t size = 0;
    mc::rd((const void*)G, 0x38 + 0x10, size);
    int removed = 0;
    for (uint64_t k = 0; k <= g_mapMask; ++k) {
        uint64_t key = 0, val = 0;
        if (!mc::rd((const void*)g_mapTable, (uintptr_t)k * 16, key)) break;
        if (!mc::rd((const void*)g_mapTable, (uintptr_t)k * 16 + 8, val)) break;
        if (key == g_mapSentinel || !val) continue;
        char nm[32] = {0};
        mc::read_string((const char*)val + 0x20, nm, sizeof(nm));
        if (nm[0]) continue;
        __try {
            *(uint64_t*)((char*)g_mapTable + k * 16) = g_mapSentinel;  // 标记为空槽
        } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        logf("purge: removed blank entry at bucket %llu (item=%p)", (unsigned long long)k, (void*)val);
        ++removed;
    }
    if (removed) {
        mc::rd((const void*)G, 0x38 + 0x10, size);
        if (size >= (uint64_t)removed) {
            __try { *(uint64_t*)((char*)G + 0x38 + 0x10) = size - removed; } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    logf("purge: done, removed=%d (size was %llu)", removed, (unsigned long long)size);
}

// ---- 面板刷新：抓装备点击处理函数的参数，拿到面板对象后直接调 0xFE980 ----
static void* g_panelObj = nullptr;
static void* g_equipHandlerOrig = nullptr;

static void __fastcall hook_equip_handler(void* self, void* panel, void* a3, int a4) {
    if (panel) g_panelObj = panel;
    logf("equipHandler self=%p panel=%p a3=%p a4=%d", self, panel, a3, a4);
    ((void(__fastcall*)(void*, void*, void*, int))g_equipHandlerOrig)(self, panel, a3, a4);
}

static void refresh_panel() {
    if (!g_panelObj) { logf("refresh: panel object unknown (click an equipment slot once)"); return; }
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    logf("refresh: calling 0xFE980(panel=%p)", g_panelObj);
    ((void(__fastcall*)(void*))(base + 0xFE980))(g_panelObj);
    logf("refresh: returned");
}

// --- RogueMode 全局读取 -----------------------------------------------------------

// 读 collar offer：g_rogue_route → route+0xA3(数量)+0xA4(职业 id 数组) → 职业名。
// 纯读、不 hook。职业名用硬编码表（静态、已核验），不读运行时重定位的表指针。
static void read_collar_offer() {
    HMODULE hRm = GetModuleHandleA("RogueMode.dll");
    if (!hRm) { logf("collar: RogueMode.dll not loaded"); return; }
    uintptr_t base = (uintptr_t)hRm;
    // g_rogue_route 是 route 结构**内联**在 .bss（不是指针）：21:01 真机 dump 前 8 字节是
    // "MEWROG10" + 章节名（lab.gon…dimensionx.gon），不是指针。直接读 base+0x64480+0xA3/+0xA4。
    uintptr_t rs = base + RM_GROGUE_ROUTE;
    unsigned char count = 0;
    if (!mc::read_bytes((const void*)(rs + RM_ROUTE_OFF_COUNT), &count, 1)) {
        logf("collar: route+0xA3 unreadable (struct=0x%llX)", (unsigned long long)rs);
        return;
    }
    if (count > RM_CLASS_MAX) {
        logf("collar: count=%u > %d (offset likely wrong)", count, RM_CLASS_MAX);
        return;
    }
    unsigned char ids[16] = {0};
    if (count > 0 && !mc::read_bytes((const void*)(rs + RM_ROUTE_OFF_IDS), ids, count)) {
        logf("collar: route+0xA4 unreadable");
        return;
    }
    char classes[256] = {0};
    char raw[64] = {0};
    int cl = 0, rl = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned id = ids[i];
        const char* nm = (id < 13) ? RM_CLASS_NAMES[id] : "?";
        int m = _snprintf_s(classes + cl, sizeof(classes) - cl, _TRUNCATE, "%s\"%s\"", i ? "," : "", nm);
        if (m > 0) cl += m;
        int r = _snprintf_s(raw + rl, sizeof(raw) - rl, _TRUNCATE, "%02x", ids[i]);
        if (r > 0) rl += r;
    }
    char extra[1024];
    _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "\"rmbase\":\"0x%llX\",\"route_struct\":\"0x%llX\",\"count\":%u,\"classes\":[%s],\"raw_ids\":\"%s\"",
                (unsigned long long)base, (unsigned long long)rs, count, classes, raw);
    dump_json("collar_offer", extra);
    logf("collar_offer count=%u classes=[%s]", count, classes);
}

// 读 RogueMode 全局状态 dump：为 V1 边界事件（runStart/runEnd/saveLoaded）铺路。
// 不预判事件，先 dump 值，真机观察这些全局怎么变再定边界。
static void read_rogue_state() {
    HMODULE hRm = GetModuleHandleA("RogueMode.dll");
    if (!hRm) { logf("rogue_state: RogueMode.dll not loaded"); return; }
    uintptr_t base = (uintptr_t)hRm;
    unsigned long long active = 0, starting = 0, runstate = 0, route = 0;
    bool a = mc::read_bytes((const void*)(base + RM_GROGUE_ACTIVE), &active, 8);
    bool s = mc::read_bytes((const void*)(base + RM_GROGUE_STARTING), &starting, 8);
    bool r = mc::read_bytes((const void*)(base + RM_GROGUE_RUNSTATE), &runstate, 8);
    bool rt = mc::read_bytes((const void*)(base + RM_GROGUE_ROUTE), &route, 8);
    char extra[256];
    _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "\"rmbase\":\"0x%llX\",\"active\":\"0x%llX\",\"starting\":\"0x%llX\",\"runstate\":\"0x%llX\",\"route\":\"0x%llX\"",
                (unsigned long long)base,
                a ? active : 0ULL, s ? starting : 0ULL, r ? runstate : 0ULL, rt ? route : 0ULL);
    dump_json("rogue_state", extra);
    logf("rogue_state active=%llX starting=%llX runstate=%llX route=%llX",
         a ? active : 0ULL, s ? starting : 0ULL, r ? runstate : 0ULL, rt ? route : 0ULL);
}

// --- V1 边界：RogueMode 全局状态轮询（2026-11-29）--------------------------------
// 不新增 hook（45 个 RVA 签名未验证），只轮询 RogueMode 已有的全局变量；值变化即写事件。
// 语义未定：active/starting/runstate/route 各自代表什么，先按「值变了」记录，
// 真机对照流程（开冲/进战斗/回 home/放弃）再给 runStart/runEnd/saveLoaded 定名。
static bool g_rsInit = false;
static unsigned long long g_rsPActive = 0, g_rsPStarting = 0, g_rsPRunstate = 0, g_rsPRoute = 0;
static unsigned g_rsTick = 0;

static void poll_rogue_state() {
    if ((++g_rsTick % 30) != 0) return;   // 每 30 帧，约 0.5s @60fps
    HMODULE hRm = GetModuleHandleA("RogueMode.dll");
    if (!hRm) return;
    uintptr_t base = (uintptr_t)hRm;
    unsigned long long active = 0, starting = 0, runstate = 0, route = 0;
    if (!mc::read_bytes((const void*)(base + RM_GROGUE_ACTIVE), &active, 8)) return;
    if (!mc::read_bytes((const void*)(base + RM_GROGUE_STARTING), &starting, 8)) return;
    if (!mc::read_bytes((const void*)(base + RM_GROGUE_RUNSTATE), &runstate, 8)) return;
    if (!mc::read_bytes((const void*)(base + RM_GROGUE_ROUTE), &route, 8)) return;
    if (!g_rsInit) {
        g_rsInit = true;
        g_rsPActive = active; g_rsPStarting = starting; g_rsPRunstate = runstate; g_rsPRoute = route;
        char ex[384];
        _snprintf_s(ex, sizeof(ex), _TRUNCATE,
            "\"phase\":\"init\",\"rmbase\":\"0x%llX\",\"active\":\"0x%llX\",\"starting\":\"0x%llX\",\"runstate\":\"0x%llX\",\"route\":\"0x%llX\"",
            (unsigned long long)base, active, starting, runstate, route);
        dump_json("rogue_state_change", ex);
        logf("rogue_state_change init active=%llX starting=%llX runstate=%llX route=%llX",
             active, starting, runstate, route);
        return;
    }
    if (active == g_rsPActive && starting == g_rsPStarting && runstate == g_rsPRunstate && route == g_rsPRoute)
        return;
    char ex[512];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
        "\"phase\":\"change\",\"rmbase\":\"0x%llX\","
        "\"prev\":{\"active\":\"0x%llX\",\"starting\":\"0x%llX\",\"runstate\":\"0x%llX\",\"route\":\"0x%llX\"},"
        "\"cur\":{\"active\":\"0x%llX\",\"starting\":\"0x%llX\",\"runstate\":\"0x%llX\",\"route\":\"0x%llX\"}",
        (unsigned long long)base,
        g_rsPActive, g_rsPStarting, g_rsPRunstate, g_rsPRoute,
        active, starting, runstate, route);
    dump_json("rogue_state_change", ex);
    logf("rogue_state_change active=%llX->%llX starting=%llX->%llX runstate=%llX->%llX route=%llX->%llX",
         g_rsPActive, active, g_rsPStarting, starting, g_rsPRunstate, runstate, g_rsPRoute, route);
    g_rsPActive = active; g_rsPStarting = starting; g_rsPRunstate = runstate; g_rsPRoute = route;
}

// --- ClassChooser 排布 hook（2026-11-25 21:3x）----------------------------------
// 排布存 ClassChooser 对象：cap@+0x98、size@+0x9C、data@+0xA0（8 字节职业对象指针数组）。
// 数组顺序 = 格子排布顺序（0x13E070 布局循环按下标写坐标）。拖动重排改数组顺序（待真机验）。
static void read_cc_names(void* vec, char* out, size_t outsz, int* pn) {
    // vec = vector<string>：begin@0、end@8、cap@0x10；元素 0x20，std::string（SSO 或堆指针）
    uintptr_t begin = 0, end = 0;
    mc::read_bytes(vec, &begin, 8);
    mc::read_bytes((char*)vec + 8, &end, 8);
    int n = 0;
    for (uintptr_t p = begin; p + 0x20 <= end && n < 16 && outsz > 4; p += 0x20, ++n) {
        char nm[64] = {0};
        uintptr_t cap = 0;
        mc::read_bytes((char*)p + 0x18, &cap, 8);
        if (cap < 16) { mc::read_bytes((void*)p, nm, sizeof(nm) - 1); }        // SSO：字符在 [p]
        else { uintptr_t ptr = 0; mc::read_bytes((void*)p, &ptr, 8); if (ptr) mc::read_bytes((void*)ptr, nm, sizeof(nm) - 1); }
        int m = _snprintf_s(out, outsz, _TRUNCATE, "%s\"%s\"", n ? "," : "", nm);
        if (m > 0) { out += m; outsz -= m; }
    }
    if (pn) *pn = n;
}

// 读当前排布：this+0x9C(size)+0xA0(data 指针数组)，输出 collar_layout（指针序列 = 排布顺序）。
static void read_collar_layout(void* self) {
    if (!self) { logf("collar_layout: no this (还没进界面)"); return; }
    int size = 0;
    void* data = nullptr;
    mc::read_bytes((char*)self + 0x9C, &size, 4);
    mc::read_bytes((char*)self + 0xA0, &data, 8);
    char ptrs[1024] = {0};
    char names[1024] = {0};
    int pl = 0, nl = 0;
    if (size > 0 && size <= 16 && data) {
        for (int i = 0; i < size; ++i) {
            void* obj = nullptr;
            mc::read_bytes((char*)data + (size_t)i * 8, &obj, 8);
            int m = _snprintf_s(ptrs + pl, sizeof(ptrs) - pl, _TRUNCATE, "%s0x%llX", i ? "," : "", (unsigned long long)obj);
            if (m > 0) pl += m;
            // 职业名 = obj+0x58 的 std::string（len@+0x68，cap@+0x70，SSO 阈值 0xF）
            char nm[64] = {0};
            if (obj) {
                unsigned long long len = 0;
                mc::read_bytes((char*)obj + 0x68, &len, 8);
                if (len <= 0xF) { mc::read_bytes((char*)obj + 0x58, nm, sizeof(nm) - 1); }
                else { void* sp = nullptr; mc::read_bytes((char*)obj + 0x58, &sp, 8); if (sp) mc::read_bytes(sp, nm, sizeof(nm) - 1); }
            }
            int n2 = _snprintf_s(names + nl, sizeof(names) - nl, _TRUNCATE, "%s\"%s\"", i ? "," : "", nm);
            if (n2 > 0) nl += n2;
        }
    }
    char extra[2048];
    _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "\"this\":\"0x%llX\",\"size\":%d,\"data\":[%s],\"names\":[%s]",
                (unsigned long long)self, size, ptrs, names);
    dump_json("collar_layout", extra);
    logf("collar_layout this=0x%llX size=%d names=[%s]", (unsigned long long)self, size, names);
}

static void __fastcall hook_classChooserInit(void* self, void* vec, void* r8) {
    g_ccThis = self;
    char names[512] = {0};
    int nameN = 0;
    if (vec) read_cc_names(vec, names, sizeof(names), &nameN);
    if (g_ccInitOrig) g_ccInitOrig(self, vec, r8);  // 原函数：把职业名 push_back 到 this+0xA0
    read_collar_layout(self);
    write_scene_state("CLASS_CHOOSER");
    logf("collar_names (init only): [%s]", names);
}

// 读指定地址的 8 位属性块（__attr__ <hex> 命令用；校验三条件后 dump item0/item1）
static void dump_attr_block(uintptr_t q) {
    unsigned long long self = 0;
    double one = 0.0;
    mc::read_bytes((const void*)(q + 8), &self, 8);
    mc::read_bytes((const void*)(q + 0x38), &one, 8);
    if (self != q + 0x1E0 || one != 1.0) {
        logf("attr_block 0x%llX: check fail self=0x%llX one=%f", (unsigned long long)q, self, one);
        return;
    }
    char items[1024] = {0};
    int o = 0;
    for (int i = 0; i < 2; ++i) {
        int a[8] = {0};
        mc::read_bytes((const void*)(q + i * 0xF0 + 0x40), a, 32);
        o += _snprintf_s(items + o, sizeof(items) - o, _TRUNCATE,
                         "%s[%d,%d,%d,%d,%d,%d,%d,%d]", i ? "," : "",
                         a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    }
    char ex[1280];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE, "\"block\":\"0x%llX\",\"items\":[%s]",
                (unsigned long long)q, items);
    dump_json("attr_block", ex);
    logf("attr_block 0x%llX items=[%s]", (unsigned long long)q, items);
}

// 场景探针：读屏幕对象槽 + tick + 家园对象，写 scene_state.json（__scene__ 命令用）
static void probe_scene() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    auto qw = [](uintptr_t a) -> unsigned long long {
        unsigned long long v = 0;
        mc::read_bytes((const void*)a, &v, 8);
        return v;
    };
    unsigned long long invp = qw(base + SLOT_INV_SCREEN);
    unsigned long long invo = invp ? qw(invp + 0x40) : 0;
    unsigned long long mapp = qw(base + SLOT_MAP_SCREEN);
    unsigned long long mapo = mapp ? qw(mapp + 0x40) : 0;
    unsigned long long house = qw(base + SLOT_HOUSE_INV);
    auto tick = [](unsigned long long obj) -> int {
        if (!obj) return 0;
        unsigned int a = 0, b = 0;
        mc::read_bytes((const void*)(obj + 0x130), &a, 4);
        Sleep(60);
        mc::read_bytes((const void*)(obj + 0x130), &b, 4);
        return a != b;
    };
    int ti = tick(invo), tm = tick(mapo);
    const char* scene = ti ? "LOADOUT" : (tm ? "MAP" : "OTHER");
    char ex[512];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                "\"scene\":\"%s\",\"inv\":\"0x%llX\",\"inv_tick\":%d,\"map\":\"0x%llX\",\"map_tick\":%d,\"house\":\"0x%llX\"",
                scene, invo, ti, mapo, tm, house);
    dump_json("scene_probe", ex);
    write_scene_state(scene);
    logf("scene_probe %s", ex);
}

// 2026-12-03: __select__ — 调 CatStatsDrawer::SelectCat 打开指定猫抽屉（游戏线程执行）
// drawer 优先用 0xE9AC0 hook 缓存（hook_cat_drawer 的 self 就是真实例，日志 cdraw self= 可核）；
// 缓存为空才扫内存，且只认 +0x38（HouseDrawerPanel）非零的候选，避免临时对象/假阳性。
static void* volatile g_lastDrawerThis = nullptr;   // hook_cat_drawer 缓存真实例；select_cat 优先用
static void* g_pendingHc = nullptr;                 // 2026-12-03：等游戏自己调 0xF1C80 的目标猫
static LONG g_openN = 0;
static void(__fastcall* g_openOrig)(void*, void*, char) = nullptr;
static volatile DWORD g_lastDrawerSeen = 0;        // 最近一次 cdraw（家园 UI 活跃信号）
static volatile LONG  g_forceRebuild = 0;          // __select_refresh__：让 keeper 强制重建
static void* scan_qword_instances(unsigned long long vt_rva, int key_filter) {
    unsigned long long base = (unsigned long long)g_mj.GetGameBase();
    unsigned long long vt = base + vt_rva;
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    unsigned long long scanned = 0;
    void* first = nullptr;
    while (p < endp) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        // 2026-12-03: 精确比低 8 位 + 显式排除 PAGE_GUARD；原写法把 0x104 当 RW 读，抛异常被吞。
        DWORD prot = mbi.Protect & 0xFF;
        if (mbi.State == MEM_COMMIT && size < (64u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                while (q + 8 <= qend) {
                    unsigned char* hitp = (unsigned char*)memchr(q, pat[0], (size_t)(qend - q));
                    if (!hitp) break;
                    if (hitp + 8 <= qend && memcmp(hitp, pat, 8) == 0) {
                        if (key_filter) {
                            if (hitp + 0x80 + 8 <= qend &&
                                (int)*(unsigned long long*)(hitp + 0x80) == key_filter) return hitp;
                        } else {
                            if (!first) first = hitp;
                            // 真 CatStatsDrawer 的 +0x38 是 HouseDrawerPanel，非零
                            if (hitp + 0x38 + 8 <= qend) {
                                unsigned long long s38 = *(unsigned long long*)(hitp + 0x38);
                                if (s38 && s38 < 0x7FFFFFFFFFFFULL) return hitp;
                            }
                        }
                    }
                    q = hitp + 1;
                }
                scanned += size;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                logf("select: scan fault p=%p size=%llu prot=0x%X", p,
                     (unsigned long long)size, (unsigned)mbi.Protect);
            }
        }
        p += size;
    }
    logf("select: scan done vt=0x%llX scanned=%lluMB first=%p", vt, scanned >> 20, first);
    return key_filter ? nullptr : first;
}

// 2026-12-03: HouseCat key→地址缓存。
// - keeper 线程在家园加载后预建（约 4.5s，不占游戏主线程），首次 __select__ 不再卡；
// - 命中先校验 [hc]==vt 且 +0x80==key，失效槽置空并按需重建（打完一局/换存档后旧地址会失效）；
// - 表读写用 g_hcBusy 互斥（keeper 与游戏线程可能并发）。
#define HC_MAX 8192
static int   g_hcKeys[HC_MAX];
static void* g_hcAddrs[HC_MAX];
static int   g_hcCount = -1;   // -1 = 未建表
static volatile LONG g_hcBusy = 0;

static bool hc_valid(void* hc, int key) {
    if (!hc) return false;
    __try {
        if (*(unsigned long long*)hc != (unsigned long long)g_mj.GetGameBase() + RVA_VT_HOUSECAT) return false;
        return (int)*(unsigned long long*)((char*)hc + 0x80) == key;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// 真 HouseCat 的 +0x18 Entity / +0x40 Transform 都是合法非零指针；
// 只碰巧首 qword 等于 vtable 的假阳性过不了这关（2026-12-03：旧版把假阳性收进表，guard 每 15s 判 stale）。
static bool hc_plausible(unsigned char* p) {
    unsigned long long e = *(unsigned long long*)(p + 0x18);
    unsigned long long t = *(unsigned long long*)(p + 0x40);
    return e > 0x10000 && e < 0x7FFFFFFFFFFFULL && t > 0x10000 && t < 0x7FFFFFFFFFFFULL;
}

// sliced=true：后台线程用——按 2ms 时间片扫、每片后 Sleep(5) 让出，不跟游戏抢 CPU/内存带宽；
// sliced=false：游戏线程按需重建用——全速，会卡一下（只在缓存真失效时发生）。
static void build_housecat_map(bool sliced) {
    if (InterlockedCompareExchange(&g_hcBusy, 1, 0) != 0) return;  // 别的线程正在建
    unsigned long long base = (unsigned long long)g_mj.GetGameBase();
    unsigned long long vt = base + RVA_VT_HOUSECAT;
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    int n = 0;
    while (p < endp) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        DWORD prot = mbi.Protect & 0xFF;
        if (mbi.State == MEM_COMMIT && size < (64u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            mbi.Type == MEM_PRIVATE &&   // HouseCat 在私有堆；跳过 mapped/image 可减扫描量
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                unsigned long long t0 = GetTickCount64();
                while (q + 8 <= qend) {
                    unsigned char* blockEnd = qend;
                    if (sliced && (qend - q) > (4u << 20)) blockEnd = q + (4u << 20);  // 4MB 一块
                    unsigned char* hq = q;
                    while (hq + 8 <= blockEnd) {
                        unsigned char* hitp = (unsigned char*)memchr(hq, pat[0], (size_t)(blockEnd - hq));
                        if (!hitp) break;
                        if (hitp + 0x88 <= qend && memcmp(hitp, pat, 8) == 0) {
                            int key = (int)*(unsigned long long*)(hitp + 0x80);
                            if (key > 0 && key < 100000000 && hc_plausible(hitp) && n < HC_MAX) {
                                g_hcKeys[n] = key; g_hcAddrs[n] = hitp; ++n;
                            }
                        }
                        hq = hitp + 1;
                    }
                    q = blockEnd;
                    if (sliced && GetTickCount64() - t0 > 3) { Sleep(2); t0 = GetTickCount64(); }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                logf("select: map fault p=%p size=%llu prot=0x%X", p,
                     (unsigned long long)size, (unsigned)mbi.Protect);
            }
        }
        p += size;
    }
    g_hcCount = (n > 0) ? n : -1;   // 没扫到 = 表不可用，下次再建
    InterlockedExchange(&g_hcBusy, 0);
    logf("select: housecat map built n=%d sliced=%d", n, (int)sliced);
}

// 2026-12-03 22:1x：ECS 枚举 HouseCat（G-ecs-housecat.md，微秒级，替代全内存扫描）。
// world = [[[base+0x13FCB50]+0x18]+8]；0x987030(world,0x44A) 刷新；
// store = *(world+0x20+0x44A*16)，Store{refcount@0,cap@8,count@0xC,data@0x10}。
static bool build_housecat_map_ecs() {
    unsigned long long base = (unsigned long long)g_mj.GetGameBase();
    __try {
        void* world = nullptr;
        if (g_lastDrawerThis) {   // 0xF0140 的路径：drawer+0x18 → Entity → +8 → world
            void* entD = *(void**)((char*)g_lastDrawerThis + 0x18);
            if (entD) world = *(void**)((char*)entD + 8);
        }
        if (!world) {
            void* ctx = *(void**)(base + 0x13FCB50);
            if (!ctx || *(unsigned char*)((char*)ctx + 0x38)) { logf("ecs: no ctx"); return false; }
            void* ent = *(void**)((char*)ctx + 0x18);
            if (!ent) { logf("ecs: ent null"); return false; }
            world = *(void**)((char*)ent + 8);
        }
        if (!world) { logf("ecs: world null"); return false; }
        if (*(unsigned char*)((char*)world + 0x4B0)) { logf("ecs: world busy 0x4B0=%d", (int)*(unsigned char*)((char*)world + 0x4B0)); return false; }
        ((void (*)(void*, int))(base + 0x987020))(world, 0x44A);
        void* table = *(void**)((char*)world + 0x20);   // world->[0x20] = 按类型 id 的槽表
        if (!table) { logf("ecs: table null world=%p", world); return false; }
        void* store = *(void**)((char*)table + 0x44A * 16);
        if (!store) { logf("ecs: store null table=%p", table); return false; }
        int cnt = *(int*)((char*)store + 0xC);
        void** data = *(void***)((char*)store + 0x10);
        if (!data || cnt <= 0) { logf("ecs: empty cnt=%d data=%p", cnt, data); return false; }
        int n = 0;
        for (int i = 0; i < cnt && n < HC_MAX; i++) {
            void* comp = data[i];
            if (!comp) continue;
            int key = (int)*(unsigned long long*)((char*)comp + 0x80);
            if (key > 0 && key < 100000000) { g_hcKeys[n] = key; g_hcAddrs[n] = comp; n++; }
        }
        g_hcCount = n;
        logf("select: ecs enum n=%d (cnt=%d)", n, cnt);
        return n > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("select: ecs enum fault"); }
    return false;
}

// ECS 枚举房间：type 0x1D2 = CatPlacementArea（含空房间）；+0x61 != 0 才是真房间。
static void* g_roomAddrs[32];
static int g_roomCount = 0;
static void* g_house = nullptr;
static void enum_rooms_ecs() {
    unsigned long long base = (unsigned long long)(g_mj.GetGameBase ? g_mj.GetGameBase() : 0);
    __try {
        void* world = nullptr;
        if (g_lastDrawerThis) {
            void* entD = *(void**)((char*)g_lastDrawerThis + 0x18);
            if (entD) world = *(void**)((char*)entD + 8);
        }
        if (!world) {
            void* ctx = *(void**)(base + 0x13FCB50);
            if (ctx) {
                void* ent = *(void**)((char*)ctx + 0x18);
                if (ent) world = *(void**)((char*)ent + 8);
            }
        }
        if (!world || *(unsigned char*)((char*)world + 0x4B0)) return;
        ((void (*)(void*, int))(base + 0x987020))(world, 0x1D2);
        void* table = *(void**)((char*)world + 0x20);
        if (!table) return;
        void* store = *(void**)((char*)table + 0x1D2 * 16);
        if (!store) return;
        int cnt = *(int*)((char*)store + 0xC);
        void** data = *(void***)((char*)store + 0x10);
        if (!data || cnt <= 0) return;
        int n = 0;
        for (int i = 0; i < cnt && n < 32; i++) {
            void* comp = data[i];
            if (!comp) continue;
            if (*(unsigned long long*)comp != base + 0xF2AB80) continue;   // FurnitureGrid
            if (*(unsigned char*)((char*)comp + 0x61) == 0) continue;      // 非真房间
            g_roomAddrs[n++] = comp;
        }
        g_roomCount = n;
        // 顺带取 House（0x448 桶 data[0]），给「手动算鼠标世界坐标」用。
        void* hs = *(void**)((char*)table + 0x448 * 16);
        void** hdata = hs ? *(void***)((char*)hs + 0x10) : nullptr;
        g_house = (hdata && hdata[0]) ? hdata[0] : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void* find_housecat(int key, bool rebuild) {
    if (g_hcCount < 0 || rebuild) {
        build_housecat_map(false);
        int spins = 0;
        while (g_hcBusy && spins++ < 400) Sleep(25);   // 别人在建就等（最多 10s）
    }
    int spins = 0;
    while (InterlockedCompareExchange(&g_hcBusy, 1, 0) != 0 && spins++ < 400) Sleep(25);
    void* found = nullptr;
    for (int i = 0; i < g_hcCount; i++) {
        if (g_hcKeys[i] == key) {
            if (hc_valid(g_hcAddrs[i], key)) { found = g_hcAddrs[i]; break; }
            g_hcAddrs[i] = nullptr;   // 失效槽（旧存档/旧场景的地址）
        }
    }
    InterlockedExchange(&g_hcBusy, 0);
    return found;
}

// --- 2026-12-03 P4b：家园猫视图（面板数据桥）----------------------------------
// 每猫一条运行时快照：key/name/level/7 属性/性向/近亲/年龄阶段/装备/被动/变异/房间。
// 双缓冲：rebuild 写「不是当前」的那块，完成后切指针；UI 线程只读当前块，不会撕裂。
static HouseViewRow g_hvBuf[2][HOUSE_VIEW_MAX];
static HouseViewRow* volatile g_hvCur = g_hvBuf[0];
static int   g_hvCount = 0;
static volatile LONG g_hvVersion = 0;
static volatile LONG g_hvDirty = 1;
static DWORD g_hvLastBuild = 0;

// 2026-12-03：死猫 key 列表（tools/house_dead.py 从存档 house_state ∩ flags.dead 生成；
// 存档更新后需重跑脚本）。dll 只读文件，按 mtime 缓存。
static int   g_deadKeys[256];
static int   g_deadCount = 0;
static DWORD g_deadFileStamp = 0;

static void load_dead_keys() {
    const char* path = mp("run\\house_dead_keys.txt");
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) { g_deadCount = 0; return; }
    DWORD stamp = fa.ftLastWriteTime.dwLowDateTime ^ (fa.ftLastWriteTime.dwHighDateTime << 16);
    if (stamp == g_deadFileStamp) return;
    g_deadFileStamp = stamp;
    g_deadCount = 0;
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f) && g_deadCount < 256) {
        int k = atoi(line);
        if (k > 0) g_deadKeys[g_deadCount++] = k;
    }
    fclose(f);
    logf("house_view: dead keys loaded n=%d", g_deadCount);
}

static bool is_dead_key(int key) {
    for (int i = 0; i < g_deadCount; i++) if (g_deadKeys[i] == key) return true;
    return false;
}

// 2026-12-03：天数（run/house_age_keys.txt，格式 "key days"，由 tools/ 下脚本从存档生成）。
static int   g_ageKeys[1024];
static int   g_ageVals[1024];
static int   g_ageCount = 0;
static DWORD g_ageFileStamp = 0;

static void load_age_keys() {
    const char* path = mp("run\\house_age_keys.txt");
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) { g_ageCount = 0; return; }
    DWORD stamp = fa.ftLastWriteTime.dwLowDateTime ^ (fa.ftLastWriteTime.dwHighDateTime << 16);
    if (stamp == g_ageFileStamp) return;
    g_ageFileStamp = stamp;
    g_ageCount = 0;
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f) && g_ageCount < 1024) {
        int k = 0, a = 0;
        if (sscanf_s(line, "%d %d", &k, &a) == 2 && k > 0) {
            g_ageKeys[g_ageCount] = k;
            g_ageVals[g_ageCount] = a;
            g_ageCount++;
        }
    }
    fclose(f);
    logf("house_view: age keys loaded n=%d", g_ageCount);
}

static int age_of_key(int key) {
    for (int i = 0; i < g_ageCount; i++) if (g_ageKeys[i] == key) return g_ageVals[i];
    return 0;
}

// 主动技能/疾病/被动档位：离线表 run/house_abilities.json（house_abilities.py 从存档生成），按 mtime 缓存。
struct AbilEntry { int key; char act[10][48]; char dis[2][48]; int p1t, p2t; };
static AbilEntry g_abil[HOUSE_VIEW_MAX];
static int g_abilCount = 0;
static DWORD g_abilStamp = 0;

static void load_abilities() {
    const char* path = mp("run\\house_abilities.json");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return;
    DWORD stamp = fad.ftLastWriteTime.dwLowDateTime ^ fad.ftLastWriteTime.dwHighDateTime;
    if (stamp == g_abilStamp && g_abilCount > 0) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    char* buf = (char*)malloc(1 << 20);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, (1 << 20) - 1, f);
    fclose(f);
    buf[n] = 0;
    JVal root;
    char err[128] = {0};
    if (!json_parse(buf, root, err, sizeof(err))) { free(buf); return; }
    g_abilCount = 0;
    if (root.t == JVal::OBJ) {
        for (auto& kv : root.o) {
            if (g_abilCount >= HOUSE_VIEW_MAX) break;
            if (kv.second.t != JVal::OBJ) continue;
            AbilEntry& e = g_abil[g_abilCount];
            e.key = atoi(kv.first.c_str());
            memset(e.act, 0, sizeof(e.act));
            memset(e.dis, 0, sizeof(e.dis));
            if (const JVal* a = kv.second.get("act"))
                for (int j = 0; j < a->count() && j < 10; j++) strncpy_s(e.act[j], a->at(j).s.c_str(), _TRUNCATE);
            if (const JVal* d = kv.second.get("dis"))
                for (int j = 0; j < d->count() && j < 2; j++) strncpy_s(e.dis[j], d->at(j).s.c_str(), _TRUNCATE);
            e.p1t = (int)kv.second.num("p1t", 0);
            e.p2t = (int)kv.second.num("p2t", 0);
            g_abilCount++;
        }
    }
    free(buf);
    g_abilStamp = stamp;
    logf("abilities: loaded n=%d", g_abilCount);
}

static AbilEntry* find_abil(int key) {
    for (int i = 0; i < g_abilCount; i++) if (g_abil[i].key == key) return &g_abil[i];
    return nullptr;
}

// 2026-12-04：变异 id → catalog id（"body:300"）。entry 顺序见 mewgenics-mutation.md。
static const char* kMutEntryPart[14] = {
    "body", "head", "tail",
    "leg_rear", "leg_rear", "leg_front", "leg_front",
    "eye", "eye", "eyebrow", "eyebrow", "ear", "ear", "mouth",
};

static const char* mut_catalog_part(const char* p) {
    if (!strcmp(p, "leg_rear") || !strcmp(p, "leg_front")) return "legs";
    if (!strcmp(p, "eye")) return "eyes";
    if (!strcmp(p, "eyebrow")) return "eyebrows";
    if (!strcmp(p, "ear")) return "ears";
    return p;
}

static void fill_mut_ids(const mc::CatInfo& ci, HouseViewRow& r) {
    for (int k = 0; k < 14; k++) {
        if (ci.mutp[k] <= 0) continue;
        const CatalogItem* it = catalog_find_mut(mut_catalog_part(kMutEntryPart[k]), ci.mutp[k]);
        if (it) strncpy_s(r.mut_id[k], it->id, _TRUNCATE);
    }
    if (ci.mut_tex > 0) {
        const CatalogItem* it = catalog_find_mut("texture", ci.mut_tex);
        if (it) strncpy_s(r.mut_tex_id, it->id, _TRUNCATE);
    }
}

// 2026-12-04：变异 stat 表（run/mutation_stats.json，tools/export_mutation_stats.py 生成）。
// live = base + growth + inj + 变异修正；装备/职业/疾病/被动暂未计。
struct MutStatEntry { char id[24]; int v[7]; };
static MutStatEntry* g_mutStats = nullptr;
static int g_mutStatsN = 0;
static DWORD g_mutStatsStamp = 0;

static void load_mut_stats() {
    const char* path = mp("run\\mutation_stats.json");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return;
    DWORD stamp = fad.ftLastWriteTime.dwLowDateTime ^ fad.ftLastWriteTime.dwHighDateTime;
    if (stamp == g_mutStatsStamp && g_mutStats) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (4 << 20)) { fclose(f); return; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = 0;
    JVal root;
    char err[128] = {0};
    if (json_parse(buf, root, err, sizeof(err))) {
        const JVal* st = root.get("stats");
        if (st && st->t == JVal::OBJ) {
            // 注意：JVal::count() 只对 ARRAY 有效，OBJ 用 o.size()（2026-12-04 踩过：count() 返回 0 → n=0）。
            size_t total = st->o.size();
            if (g_mutStats) { free(g_mutStats); g_mutStats = nullptr; g_mutStatsN = 0; }
            g_mutStats = (MutStatEntry*)calloc(total, sizeof(MutStatEntry));
            if (g_mutStats) {
                static const char* ksn[7] = {"str", "dex", "con", "int", "spd", "cha", "lck"};
                for (auto& kv : st->o) {
                    if (g_mutStatsN >= (int)total) break;
                    MutStatEntry& ms = g_mutStats[g_mutStatsN];
                    strncpy_s(ms.id, kv.first.c_str(), _TRUNCATE);
                    for (int k = 0; k < 7; k++) ms.v[k] = (int)kv.second.num(ksn[k], 0);
                    g_mutStatsN++;
                }
            }
        }
    }
    free(buf);
    g_mutStatsStamp = stamp;
    logf("mut_stats: loaded n=%d", g_mutStatsN);
}

static const int* mut_stat_of(const char* id) {
    if (!id || !id[0] || !g_mutStats) return nullptr;
    for (int i = 0; i < g_mutStatsN; i++) if (!strcmp(g_mutStats[i].id, id)) return g_mutStats[i].v;
    return nullptr;
}

// 把变异修正加到 live（stats）。按部位组内去重：同组两槽同 id 只算一次，不同 id 各算一次
// （对应 cat_mutation.py 的 (part,id) 去重口径）。
static void apply_mut_stats(const HouseViewRow& r, int live[7]) {
    static const int kSlots[9][2] = {{0, -1}, {1, -1}, {2, -1}, {3, 4}, {5, 6},
                                     {7, 8}, {9, 10}, {11, 12}, {13, -1}};
    for (int g = 0; g < 9; g++) {
        const char* a = r.mut_id[kSlots[g][0]];
        const char* b = (kSlots[g][1] >= 0) ? r.mut_id[kSlots[g][1]] : "";
        const int* va = mut_stat_of(a);
        if (va) for (int s = 0; s < 7; s++) live[s] += va[s];
        if (b[0] && strcmp(a, b)) {
            const int* vb = mut_stat_of(b);
            if (vb) for (int s = 0; s < 7; s++) live[s] += vb[s];
        }
    }
    const int* tv = mut_stat_of(r.mut_tex_id);
    if (tv) for (int s = 0; s < 7; s++) live[s] += tv[s];
}

// 2026-12-04：职业/疾病 stat 表（run/live_tables.json，tools/export_live_stats.py 生成）。
struct NamedStat { char id[32]; int v[7]; };
static NamedStat* g_classStats = nullptr;
static int g_classStatsN = 0;
static NamedStat* g_disStats = nullptr;
static int g_disStatsN = 0;
static DWORD g_liveStamp = 0;

static void load_named_stats(const JVal* obj, NamedStat** out, int* outn) {
    if (!obj || obj->t != JVal::OBJ) return;
    size_t total = obj->o.size();
    *out = (NamedStat*)calloc(total, sizeof(NamedStat));
    *outn = 0;
    if (!*out) return;
    static const char* ksn[7] = {"str", "dex", "con", "int", "spd", "cha", "lck"};
    for (auto& kv : obj->o) {
        if (*outn >= (int)total) break;
        NamedStat& ns = (*out)[*outn];
        strncpy_s(ns.id, kv.first.c_str(), _TRUNCATE);
        for (int k = 0; k < 7; k++) ns.v[k] = (int)kv.second.num(ksn[k], 0);
        (*outn)++;
    }
}

static const int* named_stat_of(NamedStat* arr, int n, const char* id) {
    if (!id || !id[0] || !arr) return nullptr;
    for (int i = 0; i < n; i++) if (!strcmp(arr[i].id, id)) return arr[i].v;
    return nullptr;
}

// 被动：按（名字, 档位）查 stats。tier 来自 house_abilities.json（存档导出），名字来自 CatData。
struct PassiveStat { char id[32]; int v1[7]; int v2[7]; bool h1, h2; };
static PassiveStat* g_pasStats = nullptr;
static int g_pasStatsN = 0;

static void load_passive_stats(const JVal* obj, PassiveStat** out, int* outn) {
    if (!obj || obj->t != JVal::OBJ) return;
    size_t total = obj->o.size();
    *out = (PassiveStat*)calloc(total, sizeof(PassiveStat));
    *outn = 0;
    if (!*out) return;
    static const char* ksn[7] = {"str", "dex", "con", "int", "spd", "cha", "lck"};
    for (auto& kv : obj->o) {
        if (*outn >= (int)total) break;
        PassiveStat& ps = (*out)[*outn];
        strncpy_s(ps.id, kv.first.c_str(), _TRUNCATE);
        for (int t = 1; t <= 2; t++) {
            const JVal* tier = kv.second.get(t == 1 ? "1" : "2");
            int* dst = (t == 1) ? ps.v1 : ps.v2;
            bool* has = (t == 1) ? &ps.h1 : &ps.h2;
            *has = false;
            if (tier && tier->t == JVal::OBJ) {
                *has = true;
                for (int k = 0; k < 7; k++) dst[k] = (int)tier->num(ksn[k], 0);
            }
        }
        (*outn)++;
    }
}

static const PassiveStat* passive_stat_of(const char* id) {
    if (!id || !id[0] || !g_pasStats) return nullptr;
    for (int i = 0; i < g_pasStatsN; i++) if (!strcmp(g_pasStats[i].id, id)) return &g_pasStats[i];
    return nullptr;
}

static void load_live_tables() {
    const char* path = mp("run\\live_tables.json");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return;
    DWORD stamp = fad.ftLastWriteTime.dwLowDateTime ^ fad.ftLastWriteTime.dwHighDateTime;
    if (stamp == g_liveStamp && g_classStats) return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (4 << 20)) { fclose(f); return; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = 0;
    JVal root;
    char err[128] = {0};
    if (json_parse(buf, root, err, sizeof(err))) {
        if (g_classStats) { free(g_classStats); g_classStats = nullptr; g_classStatsN = 0; }
        if (g_disStats) { free(g_disStats); g_disStats = nullptr; g_disStatsN = 0; }
        if (g_pasStats) { free(g_pasStats); g_pasStats = nullptr; g_pasStatsN = 0; }
        load_named_stats(root.get("class"), &g_classStats, &g_classStatsN);
        load_named_stats(root.get("disorder"), &g_disStats, &g_disStatsN);
        load_passive_stats(root.get("passive"), &g_pasStats, &g_pasStatsN);
    }
    free(buf);
    g_liveStamp = stamp;
    logf("live_tables: class=%d disorder=%d passive=%d", g_classStatsN, g_disStatsN, g_pasStatsN);
}

// 2026-12-04：act 槽按「技能栏」口径——sav_blob 只取 run[2..6]（5 个技能槽），
// run[7..9] 不是技能（1007 只非空但名字与技能栏不符，曾导致 WitchHunt 假阳性）。
static void rebuild_house_view() {
    if (InterlockedCompareExchange(&g_hcBusy, 1, 0) != 0) return;   // keeper 正在建表
    unsigned long long base = (unsigned long long)(g_mj.GetGameBase ? g_mj.GetGameBase() : 0);
    void* game1 = base ? *(void**)(base + 0x1411D90) : nullptr;
    void* catMap = game1 ? *(void**)((char*)game1 + 0x598) : nullptr;
    HouseViewRow* dst = (g_hvCur == g_hvBuf[0]) ? g_hvBuf[1] : g_hvBuf[0];
    int n = 0;
    load_dead_keys();
    load_age_keys();
    load_abilities();
    load_mut_stats();
    load_live_tables();
    {
        int cn = catalog_ensure_loaded();
        static int lastCn = -1;
        if (cn != lastCn) { logf("catalog: loaded n=%d", cn); lastCn = cn; }
        if (cn > 0) sets_init();
    }
    long long curDay = game1 ? *(long long*)((char*)game1 + 0x580) : -1;   // 当前游戏日（年龄 = day - birthday）
    __try {
        for (int i = 0; i < g_hcCount && n < HOUSE_VIEW_MAX; i++) {
            void* hc = g_hcAddrs[i];
            int key = g_hcKeys[i];
            if (!hc || key <= 0 || !hc_valid(hc, key)) continue;
            HouseViewRow& r = dst[n];
            memset(&r, 0, sizeof(r));
            r.key = key;
            r.alive = is_dead_key(key) ? 0 : 1;
            r.age_days = -1;   // -1 = 未知；有 CatData 生日时填（游戏抽屉显示 = day - birthday）
            r.age_stage = -1;  // -1 = 未知
            void* cat = nullptr;
            if (catMap) cat = ((void* (*)(void*, unsigned long long))(base + 0xDC110))(catMap, (unsigned long long)key);
            // 2026-12-04：抽屉快照优先（30 秒内）——游戏刚为抽屉填充过的 CatData 比 CatMap 里的副本新；
            // 检测到不同时用它覆盖计算源（live 修正仍照常叠加）。
            const DrawerSnap* ds = drawer_snap_get(key);
            if (cat || ds) {
                mc::CatInfo ci;
                if (ds) ci = ds->ci;
                else mc::read_cat(cat, ci);
                strncpy_s(r.name, ci.name, _TRUNCATE);
                r.level = ci.level;
                // 年龄 = 当前游戏日 - 生日（CatData+0xC38）；游戏抽屉直接显示这个值（Yennefer 149-147=2 显示 2 岁）
                if (curDay > 0 && ci.birthday_day > 0 && ci.birthday_day <= curDay) {
                    int raw_days = (int)(curDay - ci.birthday_day);
                    r.age_days = raw_days;
                    r.age_stage = (raw_days <= 1) ? 0 : (ci.age_stage == 2 ? 2 : 1);   // 1 岁=幼；老=游戏随机状态
                } else {
                    r.age_stage = ci.age_stage;   // 无生日数据：退回游戏状态字段
                }
                for (int k = 0; k < 7; k++) r.stats[k] = ci.stats[k];
                for (int k = 0; k < 7; k++) r.base[k] = ci.base[k];
                r.libido = ci.libido; r.sexuality = ci.sexuality;
                r.aggression = ci.aggression; r.coi = ci.coi;
                for (int k = 0; k < 5; k++) strncpy_s(r.equip[k], ci.equip[k], _TRUNCATE);
                for (int k = 0; k < 2; k++) strncpy_s(r.pas[k], ci.pas[k], _TRUNCATE);
                fill_mut_ids(ci, r);
                apply_mut_stats(r, r.stats);   // 2026-12-04：live 计入变异修正
                strncpy_s(r.class_id, ci.class_name, _TRUNCATE);
                const int* cv = named_stat_of(g_classStats, g_classStatsN, r.class_id);
                if (cv) for (int k = 0; k < 7; k++) r.stats[k] += cv[k];   // 职业
                const AbilEntry* ab = find_abil(key);
                if (ab) {
                    for (int k = 0; k < 10; k++) strncpy_s(r.act[k], ab->act[k], _TRUNCATE);
                    for (int k = 0; k < 2; k++) strncpy_s(r.dis[k], ab->dis[k], _TRUNCATE);
                    r.p1t = ab->p1t;
                    r.p2t = ab->p2t;
                }
                for (int k = 0; k < 2; k++) {   // 疾病（离线表 house_abilities.json 的 dis）
                    if (!r.dis[k][0]) continue;
                    const int* dv = named_stat_of(g_disStats, g_disStatsN, r.dis[k]);
                    if (dv) for (int s = 0; s < 7; s++) r.stats[s] += dv[s];
                }
                for (int k = 0; k < 2; k++) {   // 被动 1/2（按 tier 取 stats）
                    if (!r.pas[k][0]) continue;
                    const PassiveStat* ps = passive_stat_of(r.pas[k]);
                    if (!ps) continue;
                    int tier = (k == 0) ? r.p1t : r.p2t;
                    const int* v = (tier == 2 && ps->h2) ? ps->v2 : (ps->h1 ? ps->v1 : nullptr);
                    if (v) for (int s = 0; s < 7; s++) r.stats[s] += v[s];
                }
                r.has_data = 1;
            }
            void* room = *(void**)((char*)hc + 0xE8);
            if (room) {
                char rn[64] = {0};
                if (mc::read_string((const char*)((char*)room + 0x40), rn, sizeof(rn)))
                    strncpy_s(r.room, rn, _TRUNCATE);
            }
            n++;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("house_view: rebuild fault n=%d", n); }
    g_hvCount = n;
    g_hvCur = dst;                       // 切到新块（写完再切）
    InterlockedIncrement(&g_hvVersion);
    InterlockedExchange(&g_hvDirty, 0);
    g_hvLastBuild = GetTickCount();
    InterlockedExchange(&g_hcBusy, 0);
    logf("house_view: rebuilt n=%d v=%d", n, (int)g_hvVersion);
}

const HouseViewRow* house_view_data(int* count, int* version) {
    if (count) *count = g_hvCount;
    if (version) *version = (int)g_hvVersion;
    return g_hvCur;
}

void house_view_refresh() { InterlockedExchange(&g_hvDirty, 1); }

// 从 hook 顺手补表：0xEBBA0 的 a2 是本次选中的 HouseCat*（签名见 select-cat.md）。
// try-lock：keeper 正在建表时直接跳过，绝不阻塞游戏线程。
static void hc_add_to_map(int key, void* addr) {    if (key <= 0 || !addr) return;
    if (g_hcCount < 0) return;                                     // 表还没建，等预建
    if (InterlockedCompareExchange(&g_hcBusy, 1, 0) != 0) return;  // 忙就跳过
    for (int i = 0; i < g_hcCount; i++) {
        if (g_hcKeys[i] == key) { g_hcAddrs[i] = addr; InterlockedExchange(&g_hcBusy, 0); return; }
    }
    if (g_hcCount < HC_MAX) {
        g_hcKeys[g_hcCount] = key; g_hcAddrs[g_hcCount] = addr; g_hcCount++;
    }
    InterlockedExchange(&g_hcBusy, 0);
}

// 后台维护：等家园加载（cdraw 出现）→ 预建表；之后每 15s 校验一个样本，
// 地址失效（打完一局回来/换存档）就在后台重建，不占游戏主线程。
static DWORD WINAPI hc_keeper_thread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    // 1) 等家园 UI 活跃（cdraw 在 10 秒内触发过）才尝试建表；不设次数上限——
    //    冒险中可能长时间没有 cdraw，回家园时会重新触发。冒险中反复扫 n=0 是浪费。
    for (;;) {
        if (g_hcCount > 0) break;
        if (InterlockedExchange(&g_forceRebuild, 0)) {
            logf("select: refresh (build)");
            if (!build_housecat_map_ecs()) build_housecat_map(true);
            continue;
        }
        Sleep(2000);
        if (!g_lastDrawerSeen || GetTickCount() - g_lastDrawerSeen > 10000) continue;
        if (!g_lastDrawerThis) continue;   // 等 drawer 缓存：ECS 的 world 链走 drawer+0x18；没有就先不扫
        if (!build_housecat_map_ecs()) build_housecat_map(true);
    }
    logf("select: prewarm ready n=%d", g_hcCount);
    void* lastGame = nullptr;
    long long lastDay = -1;
    for (;;) {
        // 检查点驱动：每 500ms 读「天数」(game+0x580) 和 game 实例指针；
        // 过夜（day+1）、换档/读档（game 变或任意突变）都触发后台重建。
        // 另保留 120 秒兜底（防漏事件）。全量重建是 sliced，不卡游戏主线程。
        bool force = false;
        for (int i = 0; i < 240; i++) {
            Sleep(500);
            __try {
                unsigned long long base = (unsigned long long)g_mj.GetGameBase();
                void* game = *(void**)(base + 0x1411D90);
                long long day = game ? *(long long*)((char*)game + 0x580) : -1;
                if (game && (game != lastGame || (lastDay >= 0 && day != lastDay))) {
                    logf("select: checkpoint day=%lld (was %lld) game=%p", day, lastDay, game);
                    lastGame = game; lastDay = day;
                    force = true; break;
                }
                lastGame = game; lastDay = day;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (InterlockedExchange(&g_forceRebuild, 0)) { force = true; break; }
        }
        if (force) {
            if (g_lastDrawerSeen && GetTickCount() - g_lastDrawerSeen < 10000) {
                logf("select: rebuild (checkpoint)");
                if (!build_housecat_map_ecs()) build_housecat_map(true);
            }
            continue;
        }
        if (g_hcCount <= 0) {
            if (g_lastDrawerSeen && GetTickCount() - g_lastDrawerSeen < 10000) {
                logf("select: map empty, rebuild");
                build_housecat_map(true);
            }
            continue;
        }
        // 120 秒兜底
        if (g_lastDrawerSeen && GetTickCount() - g_lastDrawerSeen < 10000) {
            logf("select: periodic rebuild (120s)");
            if (!build_housecat_map_ecs()) build_housecat_map(true);
        }
    }
    return 0;
}

// 2026-12-03 20:0x：0x35AF10（InventoryScreen2 slot10）每帧 update，rcx=Inv。
// 自动缓存 Inv 和 [Inv+0x50]+0x88 的当前猫 key（再 0xDC110 取 CatData），不依赖点击。
static void* g_afOrig = nullptr;
static unsigned long long g_curCatKey = 0;
static LONG g_afN = 0;
static void __fastcall hook_af(void* inv) {
    LONG n = InterlockedIncrement(&g_afN);
    if (inv) {
        g_inv = inv;
        __try {
            void* sel1 = *(void**)((char*)inv + 0x50);
            if (sel1) {
                unsigned long long key1 = *(unsigned long long*)((char*)sel1 + 0x88);
                if (key1 && key1 != g_curCatKey) {
                    g_curCatKey = key1;
                    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
                    void* game1 = *(void**)(base + 0x1411D90);
                    void* cat1 = nullptr;
                    if (game1) {
                        __try {
                            cat1 = ((void* (*)(void*, unsigned long long))(base + 0xDC110))(
                                *(void**)((char*)game1 + 0x598), key1);
                        } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    }
                    if (cat1) g_lastCat = cat1;
                    logf("af: inv=%p key=%llu cat=%p", inv, key1, cat1);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if ((n & 0xFF) == 0) logf("af: n=%ld inv=%p key=%llu", n, g_inv, g_curCatKey);
    __try { if (g_afOrig) ((void (*)(void*))g_afOrig)(inv); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("af: trampoline fault"); }
}

static void select_cat(int key) {    logf("select: begin key=%d", key);
    void* drawer = g_lastDrawerThis;
    if (drawer) logf("select: drawer(cached)=%p", drawer);
    else { drawer = scan_qword_instances(RVA_VT_DRAWER, 0); logf("select: drawer(scan)=%p", drawer); }
    if (!drawer) { logf("select: drawer not found"); return; }
    void* hc = find_housecat(key, false);          // 命中缓存 = O(1)
    if (!hc) hc = find_housecat(key, true);        // 没命中才重建表
    logf("select: hc=%p", hc);
    if (!hc) { logf("select: housecat key=%d not found", key); return; }
    unsigned long long base = (unsigned long long)g_mj.GetGameBase();
    (void)base;
    // 2026-12-03：0xF1070（SelectCat）已验证安全；0xF1C80 崩在它写调用者栈（[rsp+0x50]/
    // [rsp+0x60]）。这里先调 SelectCat，再在本地大栈帧里调 0xF1C80（给它的写留空间）。
    typedef void (__fastcall* fn_t)(void*, void*, char);
    fn_t fsel = (fn_t)(base + RVA_SELECTCAT);
    fn_t fop  = (fn_t)(base + RVA_SELECTCAT_OPEN);
    __try {
        fsel(drawer, hc, 1);
        logf("select: selectcat ok key=%d hc=%p", key, hc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("select: selectcat fault key=%d", key);
    }
    volatile unsigned char pad[0x300];
    for (int i = 0; i < 0x300; i += 64) pad[i] = (unsigned char)i;
    __try {
        fop(drawer, hc, 1);
        logf("select: open ok key=%d", key);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("select: open fault key=%d", key);
    }
    __try {
        void* sel = *(void**)((char*)drawer + 0x78);
        logf("select: verify [0x78]=%p (want %p)", sel, hc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// UI 线程只记 key；游戏线程（cdraw hook）下一帧执行 select_cat。
static volatile int g_pendingSelect = 0;
void house_select_request(int key) { g_pendingSelect = key; }

// UI 线程记「批量移动」请求；游戏线程执行 move_cats（move_cats 定义在下方前置？——它在 cdraw hook 之前）。
static char g_pendingMoveCsv[2048];
static volatile int g_pendingMoveRef = 0;
static volatile unsigned long long g_pendingMoveRoom = 0;
void house_move_request(const char* keysCsv, int refKey, void* roomPtr) {
    strcpy_s(g_pendingMoveCsv, keysCsv);
    g_pendingMoveRef = refKey;
    g_pendingMoveRoom = (unsigned long long)roomPtr;
}

// House::update（0x1EE5A0）hook：读 this+0x88（游戏自己写的悬停房间）。
static void* g_hupOrig = nullptr;
static void* g_hoverRoom88 = nullptr;
static void __fastcall hook_house_update(void* self) {
    ((void(__fastcall*)(void*))g_hupOrig)(self);
    __try {
        void* room = *(void**)((char*)self + 0x88);
        if (room) g_hoverRoom88 = room;
        static DWORD lastLog = 0;
        if (GetTickCount() - lastLog > 2000) {   // 诊断节流
            lastLog = GetTickCount();
            char rn[64] = {0};
            if (room) read_string((const char*)room + 0x40, rn, sizeof(rn));
            logf("hv88: room=%p %s", room, rn);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 0x1ECBE0 入口：rcx=House, rdx = 本帧面板要显示的房间（House::update 尾部唯一调用）。
static void* g_panelOrig = nullptr;
static void* g_hoverRoomPanel = nullptr;
static void __fastcall hook_room_panel(void* house, void* room) {
    __try {
        unsigned long long base = (unsigned long long)(g_mj.GetGameBase ? g_mj.GetGameBase() : 0);
        if (room && base && *(unsigned long long*)room == base + 0xF2AB80 &&
            *(unsigned char*)((char*)room + 0x61) != 0) {
            g_hoverRoomPanel = room;
            static DWORD lastLog = 0;
            if (GetTickCount() - lastLog > 2000) {
                lastLog = GetTickCount();
                char rn[64] = {0};
                read_string((const char*)room + 0x40, rn, sizeof(rn));
                logf("panelroom: %s", rn);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ((void(__fastcall*)(void*, void*))g_panelOrig)(house, room);
}
static volatile double g_mouseWorldX = 0.0, g_mouseWorldY = 0.0;
static void* g_stwOrig = nullptr;
static void __fastcall hook_stw(void* self, void* out) {
    ((void(__fastcall*)(void*, void*))g_stwOrig)(self, out);
    __try {
        unsigned long long base = (unsigned long long)(g_mj.GetGameBase ? g_mj.GetGameBase() : 0);
        if ((uintptr_t)_ReturnAddress() == base + 0x1EE627) {   // 只认 House::update 里那次调用
            g_mouseWorldX = *(double*)out;
            g_mouseWorldY = *((double*)out + 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 鼠标悬停的房间：鼠标世界坐标 + 房间 AABB（Transform+0x80/+0x88, grid+0xF0/+0xF4）。
void* house_hover_room() {
    unsigned long long base = (unsigned long long)(g_mj.GetGameBase ? g_mj.GetGameBase() : 0);
    if (!base) return nullptr;
    // 优先用 0x1ECBE0 抓到的「面板显示的房间」（在所有门之后，最可靠）。
    if (g_hoverRoomPanel) {
        void* r = g_hoverRoomPanel;
        if (*(unsigned long long*)r == base + 0xF2AB80) return r;
        g_hoverRoomPanel = nullptr;
    }
    // 其次 House::update hook 抓到的 this+0x88。
    if (g_hoverRoom88) {
        void* r = g_hoverRoom88;
        if (*(unsigned long long*)r == base + 0xF2AB80) return r;
        g_hoverRoom88 = nullptr;
    }
    double mx = 0, my = 0;
    __try {
        static DWORD lastEnum = 0;
        if (g_roomCount == 0 || GetTickCount() - lastEnum > 2000) {   // 每 2 秒刷新房间表（空房间也在内）
            lastEnum = GetTickCount();
            enum_rooms_ecs();
        }
        // 不 hook，手动调一次屏幕→世界坐标（House::update 用的同一函数）；主菜单不受影响。
        if (g_house) {
            void* obj = *(void**)((char*)g_house + 0x20);
            if (obj) {
                double out[2] = {0, 0};
                ((void(*)(void*, void*))(base + 0x995290))(obj, out);
                mx = out[0]; my = out[1];
            }
        }
        for (int i = 0; i < g_roomCount; i++) {
            void* room = g_roomAddrs[i];
            if (!room) continue;
            if (*(unsigned long long*)room != base + 0xF2AB80) continue;
            void* tr = *(void**)((char*)room + 0x38);
            if (!tr) continue;
            double x0 = *(double*)((char*)tr + 0x80);
            double y0 = *(double*)((char*)tr + 0x88);
            int w = *(int*)((char*)room + 0xF0);
            int h = *(int*)((char*)room + 0xF4);
            if (mx >= x0 && mx <= (double)(x0 + w) && my >= y0 && my <= (double)(y0 + h)) {
                static DWORD hovLog = 0;
                if (GetTickCount() - hovLog > 2000) {   // 诊断节流：每 2 秒一条
                    hovLog = GetTickCount();
                    char rn[64] = {0};
                    read_string((const char*)room + 0x40, rn, sizeof(rn));
                    logf("hover: mx=%.2f my=%.2f room=%s", mx, my, rn);
                }
                return room;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

static void poll_console_cmd() {
    if (g_cmdInFlight) return;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(CONSOLE_CMD_FILE, GetFileExInfoStandard, &fad)) return;
    if (fad.ftLastWriteTime.dwLowDateTime == g_cmdMtime.dwLowDateTime &&
        fad.ftLastWriteTime.dwHighDateTime == g_cmdMtime.dwHighDateTime) return;
    g_cmdMtime = fad.ftLastWriteTime;
    char lines[16][2048];
    int ln = 0;
    FILE* f = nullptr;
    if (fopen_s(&f, CONSOLE_CMD_FILE, "r") == 0 && f) {
        char buf[2048];
        while (ln < 16 && fgets(buf, sizeof(buf), f)) {
            size_t n = strlen(buf);
            while (n && (buf[n-1] == '\n' || buf[n-1] == '\r' || buf[n-1] == ' ')) buf[--n] = 0;
            if (n && n < 2000) { strcpy_s(lines[ln], buf); ++ln; }
        }
        fclose(f);
    }
    if (!ln) return;
    if (!strcmp(lines[0], "__scanmem__")) {
        scan_mem_ids();
        return;
    }
    if (!strcmp(lines[0], "__chain__")) {
        scan_chain();
        return;
    }
    if (!strcmp(lines[0], "__inv__")) {
        scan_inv_blob();
        return;
    }
    if (!strcmp(lines[0], "__cats__")) {
        if (InterlockedCompareExchange(&g_catBusy, 1, 0) == 0) {
            HANDLE th = CreateThread(nullptr, 0, cat_thread, nullptr, 0, nullptr);
            if (th) CloseHandle(th);
            else InterlockedExchange(&g_catBusy, 0);
            logf("cat scan started (worker thread)");
        } else {
            logf("cat scan already running");
        }
        return;
    }
    if (!strcmp(lines[0], "__snap__")) {        if (InterlockedCompareExchange(&g_catBusy, 1, 0) == 0) {
            HANDLE th = CreateThread(nullptr, 0, snap_thread, nullptr, 0, nullptr);
            if (th) CloseHandle(th);
            else InterlockedExchange(&g_catBusy, 0);
            logf("snap started (worker thread)");
        } else {
            logf("snap already running");
        }
        return;
    }
    if (!strcmp(lines[0], "__rogue__")) {
        read_collar_offer();
        read_rogue_state();
        return;
    }
    if (!strcmp(lines[0], "__layout__")) {
        read_collar_layout(g_ccThis);
        return;
    }
    if (!strcmp(lines[0], "__attr__")) {
        unsigned long long addr = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llx", &addr);
        if (addr) dump_attr_block((uintptr_t)addr);
        else logf("__attr__ usage: line2 = '<hex addr>'");
        return;
    }
    if (!strcmp(lines[0], "__scene__")) {
        probe_scene();
        return;
    }
    if (!strcmp(lines[0], "__equip_map__")) {
        char itemId[64] = {0};
        if (lines[1][0]) sscanf_s(lines[1], "%63s", itemId, (unsigned)sizeof(itemId));
        if (itemId[0]) equip_from_map(itemId);
        else logf("equip_map: usage line2 = '<itemId>'");
        return;
    }
    if (!strcmp(lines[0], "__refresh__")) {
        refresh_panel();
        return;
    }
    if (!strcmp(lines[0], "__select_refresh__")) {
        InterlockedExchange(&g_forceRebuild, 1);
        logf("select: refresh requested");
        return;
    }
    if (!strcmp(lines[0], "__select__")) {
        int key = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &key);
        logf("select: cmd key=%d lines=%d", key, ln);
        if (key > 0) select_cat(key);
        else logf("select: usage line2 = '<sqlkey>'");
        return;
    }
    if (!strcmp(lines[0], "__purge_blank__")) {
        purge_blank_items();
        return;
    }
    if (!strcmp(lines[0], "__unequip_map__")) {
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &kind);
        unequip_map(kind);
        return;
    }
    if (!strcmp(lines[0], "__catsmap__")) {
        dump_cats_map();
        return;
    }
    if (!strcmp(lines[0], "__invmap__")) {
        dump_inv_maps();
        return;
    }
    if (!strcmp(lines[0], "__invscan__")) {
        dump_inv_containers();
        return;
    }
    if (!strcmp(lines[0], "__equip_item__")) {
        char itemId[64] = {0};
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%63s %d", itemId, (unsigned)sizeof(itemId), &kind);
        if (itemId[0]) equip_item_by_id(itemId, kind);
        else logf("equip_item: usage line2 = '<itemId> <kind>'");
        return;
    }
    if (!strcmp(lines[0], "__equip__")) {
        // 第二行：<itemId> <kind>
        char itemId[64] = {0};
        int kind = 3;
        if (lines[1][0]) sscanf_s(lines[1], "%63s %d", itemId, (unsigned)sizeof(itemId), &kind);
        if (itemId[0]) equip_test(itemId, kind);
        else logf("equip: usage __equip__ then line2 = '<itemId> <kind>'");
        return;
    }
    if (!strcmp(lines[0], "__equip_replay__")) {
        equip_replay();
        return;
    }
    if (!strcmp(lines[0], "__equip_apply__")) {
        equip_apply();
        return;
    }
    if (!strcmp(lines[0], "__equip_test__")) {
        equip_test_cedd();
        return;
    }
    if (!strcmp(lines[0], "__boxes__")) {
        dump_screen_boxes("boxes");
        return;
    }
    if (!strcmp(lines[0], "__store_scan__")) {
        int group = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &group);
        store_scan(group);
        return;
    }
    if (!strcmp(lines[0], "__refresh_box__")) {
        unsigned long long key = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu", &key);
        refresh_box_by_key(key);
        return;
    }
    if (!strcmp(lines[0], "__equip_key__")) {
        unsigned long long key = 0;
        int group = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu %d", &key, &group);
        equip_by_key(key, group);
        return;
    }
    if (!strcmp(lines[0], "__box_capture__")) {
        unsigned long long key = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu", &key);
        box_capture(key);
        return;
    }
    if (!strcmp(lines[0], "__box_dump__")) {
        box_dump_cached();
        return;
    }
    if (!strcmp(lines[0], "__move_cats__")) {
        int ref = lines[2][0] ? atoi(lines[2]) : 0;
        move_cats(lines[1], ref);
        return;
    }
    if (!strcmp(lines[0], "__undo_move__")) {
        undo_move();
        return;
    }
    if (!strcmp(lines[0], "__mark_cats__")) {
        mark_cats(lines[1], lines[2]);
        return;
    }
    if (!strcmp(lines[0], "__house_view__")) {
        rebuild_house_view();
        logf("house_view: cmd rebuild n=%d v=%d", g_hvCount, (int)g_hvVersion);
        return;
    }
    if (!strcmp(lines[0], "__house_filter__")) {
        int cnt = 0, ver = 0;
        const HouseViewRow* rows = house_view_data(&cnt, &ver);
        JVal root;
        char jerr[128] = {0};
        if (!json_parse(lines[1], root, jerr, sizeof(jerr))) {
            logf("house_filter: json error: %s", jerr);
            return;
        }
        static FilterCond conds[64];
        int nc = house_filter_parse(root, conds, 64);
        if (nc < 0) { logf("house_filter: bad conditions"); return; }
        static FilterResult res[HOUSE_VIEW_MAX];
        bool used = false;
        int rn = house_filter_compute(rows, cnt, conds, nc, res, HOUSE_VIEW_MAX, &used);
        logf("house_filter: rows=%d conds=%d out=%d used_score=%d", cnt, nc, rn, (int)used);
        for (int i = 0; i < rn && i < 15; i++)
            logf("house_filter: #%d %8.3f %s room=%s key=%d", i + 1, res[i].score,
                 res[i].name[0] ? res[i].name : "(no name)",
                 res[i].room[0] ? res[i].room : "-", res[i].key);
        return;
    }
    if (!strcmp(lines[0], "__switch_cat__")) {
        int delta = 1;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &delta);
        switch_cat(delta);
        return;
    }
    if (!strcmp(lines[0], "__unequip_cur__")) {
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &kind);
        unequip_current(kind);
        return;
    }
    if (!strcmp(lines[0], "__unequip3__")) {
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &kind);
        unequip_item3(kind);
        return;
    }
    if (!strcmp(lines[0], "__unequip2__")) {
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &kind);
        unequip_item2(kind);
        return;
    }
    if (!strcmp(lines[0], "__unequip_item__")) {
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &kind);
        unequip_item(kind);
        return;
    }
    if (!strcmp(lines[0], "__unequip__")) {
        equip_test("", 3);
        return;
    }
    if (!strcmp(lines[0], "__watch_equip__")) {
        watch_equip_slot();
        return;
    }
    if (!strcmp(lines[0], "__watch_stop__")) {
        watch_stop();
        return;
    }
    if (!strcmp(lines[0], "__console__")) {
        dump_console_strings();
        return;
    }
    if (lines[0][0] == '!') {        bool ok = exec_direct(lines[0] + 1);
        char ex[160];
        _snprintf_s(ex, sizeof(ex), _TRUNCATE, "\"cmd\":\"%s\",\"ok\":%d", lines[0] + 1, (int)ok);
        dump_json("directExec", ex);
        return;
    }
    if (!g_inject) { logf("console: keyboard inject disabled (mewobs.ini inject=0)"); return; }
    g_cmdInFlight = true;
    start_batch(lines, ln);
    char ex[128];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE, "\"lines\":%d", ln);
    dump_json("batchExec", ex);
    return;
}

static void read_ini() {
    char ini[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, ini, MAX_PATH);
    char* slash = strrchr(ini, '\\');
    if (!slash) return;
    *slash = 0;
    strcat_s(ini, "\\mewobs.ini");
    if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) return;
    g_frameOn    = GetPrivateProfileIntA("mewobs", "frames", 1, ini) != 0;
    g_turnOn     = GetPrivateProfileIntA("mewobs", "turn", 1, ini) != 0;
    g_sampleEvery = GetPrivateProfileIntA("mewobs", "sample_every", 15, ini);
    g_inject = GetPrivateProfileIntA("mewobs", "inject", 0, ini) != 0;   // 2026-12-04：键盘注入默认关（SendInput 会在失焦时漏到其它窗口）
    if (g_sampleEvery < 1) g_sampleEvery = 1;
    if (g_sampleEvery > 600) g_sampleEvery = 600;
}

// ── 2026-12-02 B3：当前猫探针（The Spreadsheet Edmund Hates 的两个挂点）────────
// 0xE9AC0 = 猫详情抽屉 update（引用 Stats/HouseCatStatus/topipe/tobox）
// 0xE1A00 = 猫信息面板填充（引用 catinfo_unlock_basestats/spell/attack/passive）
// 先只记参数 + 「对象里像 CatData 的指针」；拿稳签名后再写正式读取。
static void (__fastcall *g_drawerOrig)(void*, void*, void*, void*) = nullptr;
static void (__fastcall *g_listOrig)(void*, void*, void*, void*) = nullptr;
static volatile LONG g_cdrawN = 0;
static volatile LONG g_cinfoN = 0;
// g_lastDrawerThis 定义在 select_cat 上方（2026-12-03）
static void* g_lastInfoThis = nullptr;

static void log_cat_arg(const char* tag, int i, void* p) {
    if (!p || (uintptr_t)p < 0x10000) return;
    __try {
        long long key = -1;
        int st[7] = {0};
        bool k = mc::read_bytes((char*)p + 0xC48, &key, 8);
        bool s = mc::read_bytes((char*)p + 0x6F0, st, sizeof(st));
        if (k || s)
            logf("%s  arg%d=%p sqlkey=%lld stats=[%d,%d,%d,%d,%d,%d,%d]",
                 tag, i, p, k ? key : -1, st[0], st[1], st[2], st[3], st[4], st[5], st[6]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void log_cat_obj_ptr(const char* tag, void* self) {
    if (!self) return;
    __try {
        unsigned char buf[0x200];
        if (!mc::read_bytes(self, buf, sizeof(buf))) return;
        for (int off = 0; off + 8 <= (int)sizeof(buf); off += 8) {
            unsigned long long v = *(unsigned long long*)(buf + off);
            if (v < 0x10000 || v > 0x7FFFFFFFFFFFULL || (v & 7)) continue;
            long long key = -1;
            if (mc::read_bytes((char*)v + 0xC48, &key, 8) && key > 0 && key < 100000000)
                logf("%s  self+0x%X -> %p  sqlkey=%lld", tag, off, (void*)v, key);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void __fastcall hook_cat_drawer(void* self, void* a2, void* a3, void* a4) {
    long n = InterlockedIncrement((volatile LONG*)&g_cdrawN);
    g_lastDrawerSeen = GetTickCount();
    if (n == 1 || self != g_lastDrawerThis || (n & 0x7F) == 0) {
        bool fresh = self != g_lastDrawerThis;
        g_lastDrawerThis = self;
        logf("cdraw n=%ld self=%p a2=%p a3=%p a4=%p fresh=%d", n, self, a2, a3, a4, (int)fresh);
        log_cat_arg("cdraw", 0, self);
        log_cat_arg("cdraw", 1, a2);
        log_cat_arg("cdraw", 2, a3);
        log_cat_arg("cdraw", 3, a4);
        if (fresh) log_cat_obj_ptr("cdraw", self);
    }
    // 第一版探针：trampoline 用 SEH 包住——若原函数签名 >4 参数（栈错位），捕获后跳过，
    // 避免直接崩；日志里会记 "trampoline fault"，看到就说明要按真实签名改。
    __try { if (g_drawerOrig) g_drawerOrig(self, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("cdraw trampoline fault (signature mismatch?)"); }
    // 1.2：命令泵放在 update 执行完之后（旧 frame hook 已漂）。不能放在开头——
    // 0xF1C80 会重入 update 的栈（它自己内部也调 update/UI），实测在入口调会崩。
    if ((n & 3) == 0) {
        __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if ((n % 12) == 0) { __try { poll_rogue_state(); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        // P4b：UI 请求刷新（dirty）且冷却过 → 重建家园视图（游戏线程，毫秒级）
        if (InterlockedCompareExchange(&g_hvDirty, 0, 1) == 1 && GetTickCount() - g_hvLastBuild > 300) {
            __try { rebuild_house_view(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        // UI 点击表格行 → 打开该猫抽屉（游戏线程执行；UI 线程只设置 key）
        int pk = (int)g_pendingSelect;
        if (pk) {
            g_pendingSelect = 0;
            __try { select_cat(pk); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        // UI 移动模式点房间 → 批量移动（游戏线程执行）
        int mvRef = g_pendingMoveRef;
        void* mvRoom = (void*)g_pendingMoveRoom;
        g_pendingMoveRoom = 0;
        if (mvRef || mvRoom) {
            g_pendingMoveRef = 0;
            __try { move_cats(g_pendingMoveCsv, mvRef, mvRoom); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
}

static void __fastcall hook_cat_info(void* self, void* a2, void* a3, void* a4) {
    long n = InterlockedIncrement((volatile LONG*)&g_cinfoN);
    if (n == 1 || self != g_lastInfoThis || (n & 0x7F) == 0) {
        bool fresh = self != g_lastInfoThis;
        g_lastInfoThis = self;
        uintptr_t ret = (uintptr_t)_ReturnAddress();
        unsigned long long gbase = (unsigned long long)g_mj.GetGameBase();
        logf("cinfo n=%ld self=%p a2=%p a3=%p a4=%p fresh=%d ret=0x%llX rva=0x%llX",
             n, self, a2, a3, a4, (int)fresh,
             (unsigned long long)ret, gbase ? (unsigned long long)(ret - gbase) : 0ULL);
        log_cat_arg("cinfo", 0, self);
        log_cat_arg("cinfo", 1, a2);
        log_cat_arg("cinfo", 2, a3);
        log_cat_arg("cinfo", 3, a4);
        if (fresh) log_cat_obj_ptr("cinfo", self);
        // 2026-12-04：属性核对用——一次性打出 base/growth/inj/变异 id/pas（判断 live 是否含变异）.
        // 真实变异在 +0x78 条目组（2026-11-29 定位，2026-12-04 1.2 复验），见 mutp。
        if (fresh) {
            __try {
                mc::CatInfo ci2;
                mc::read_cat(self, ci2);
                logf("cinfo2 name=%s base=[%d,%d,%d,%d,%d,%d,%d] growth=[%d,%d,%d,%d,%d,%d,%d] inj=[%d,%d,%d,%d,%d,%d,%d] stats=[%d,%d,%d,%d,%d,%d,%d] mutp=[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d] tex=%d pas=%s,%s",
                     ci2.name,
                     ci2.base[0], ci2.base[1], ci2.base[2], ci2.base[3], ci2.base[4], ci2.base[5], ci2.base[6],
                     ci2.growth[0], ci2.growth[1], ci2.growth[2], ci2.growth[3], ci2.growth[4], ci2.growth[5], ci2.growth[6],
                     ci2.inj[0], ci2.inj[1], ci2.inj[2], ci2.inj[3], ci2.inj[4], ci2.inj[5], ci2.inj[6],
                     ci2.stats[0], ci2.stats[1], ci2.stats[2], ci2.stats[3], ci2.stats[4], ci2.stats[5], ci2.stats[6],
                     ci2.mutp[0], ci2.mutp[1], ci2.mutp[2], ci2.mutp[3], ci2.mutp[4], ci2.mutp[5], ci2.mutp[6],
                     ci2.mutp[7], ci2.mutp[8], ci2.mutp[9], ci2.mutp[10], ci2.mutp[11], ci2.mutp[12], ci2.mutp[13],
                     ci2.mut_tex, ci2.pas[0], ci2.pas[1]);
            } __except (EXCEPTION_EXECUTE_HANDLER) { logf("cinfo2 fault"); }
            // 2026-12-04：删掉 cinfo3 的 14 行 entry dump（日志噪音；mutp 已在 cinfo2 里）。
        }
        // 2026-12-03：面板数据优先级需求——抽屉数据（CatData 快照）写进 dump.jsonl，
        // house_panel 优先用它（比外部扫描新）。key 在 +0xC48，stats 在 +0x6F0。
        // 2026-12-03 12:0x：缓存最近打开抽屉的 CatData，供 __unequip_cur__ 使用。
        if (fresh) {
            g_lastCat = self;
            g_infoA2 = a2; g_infoA3 = a3; g_infoA4 = a4;   // 供卸下后重放 CatInfo 用
        }
        if (fresh) {
            __try {
                long long key = -1; int st[7] = {0};
                if (mc::read_bytes((char*)self + 0xC48, &key, 8) && key > 0 && key < 100000000) {
                    g_lastCatKey = key;
                    mc::read_bytes((char*)self + 0x6F0, st, sizeof(st));
                    // 2026-12-04：抽屉快照（house_view 30s 内优先用它；面板高亮当前抽屉猫）。
                    mc::CatInfo snap;
                    mc::read_cat(self, snap);
                    drawer_snap_put((int)key, snap);
                    char ex[240];
                    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                        "\"key\":%lld,\"stats\":[%d,%d,%d,%d,%d,%d,%d]",
                        key, st[0], st[1], st[2], st[3], st[4], st[5], st[6]);
                    dump_json("drawer", ex);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    __try { if (g_infoOrig) g_infoOrig(self, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("cinfo trampoline fault (signature mismatch?)"); }
    // 2026-12-03：冒险中 cdraw 不跑（命令泵原本只在 CatDrawer update），这里再挂一份——
    // 打开猫抽屉（冒险/家园都行）时就能执行 console_cmd.txt。cinfo 每次打开抽屉只调一次，
    // 所以这里不节流（poll 内部有 mtime 检查，重复调用很便宜）。
    __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 2026-12-03（1.2）：0xF1C80 是 SEH/inline 片段，外部直接调会写穿调用者栈（BEX64 实测）。
// 改为 hook 它：游戏自己调（update/点击）时在正确的 SEH 上下文里，有 pending 就替换目标猫。
static void __fastcall hook_open(void* self, void* cat, char force) {
    long n = InterlockedIncrement((volatile LONG*)&g_openN);
    void* pend = g_pendingHc;
    if (pend && self == g_lastDrawerThis) {
        InterlockedExchangePointer((void* volatile*)&g_pendingHc, nullptr);
        logf("open: pending taken cat %p -> %p (game context, n=%ld)", cat, pend, n);
        cat = pend;
        force = 1;
    } else if ((n & 255) == 0) {
        logf("open: n=%ld self=%p cat=%p force=%d", n, self, cat, (int)force);
    }
    __try { if (g_openOrig) g_openOrig(self, cat, force); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("open: trampoline fault"); }
}

// 2026-12-02：遍历列表探针（0xEBBA0）。this=rcx；列表 = [this+0x38] 内层对象的 +0xB8 vector<Entry 0x20>。
// entry：+0x0 std::string(SSO buf/长串指针)、+0x10 len、+0x18 cap。
static void __fastcall hook_cat_list(void* self, void* a2, void* a3, void* a4) {
    // 增量学习：0xEBBA0 的 a2 是 HouseCat*（SelectCat(this, cat, force)），
    // 用户每次在游戏里点猫/翻页，顺手把 key→地址补进表（2026-12-03）。
    if (a2) {
        __try {
            int k = (int)*(unsigned long long*)((char*)a2 + 0x80);
            hc_add_to_map(k, a2);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    static DWORD lastTick = 0;
    DWORD now = GetTickCount();
    if (now - lastTick > 800) {
        lastTick = now;
        __try {
            char* inner = *(char**)((char*)self + 0x38);
            char* beg = *(char**)((char*)self + 0xB8);
            char* end = *(char**)((char*)self + 0xC0);
            long long n = (beg && end && end > beg) ? (long long)((end - beg) / 0x20) : 0;
            logf("catlist hit self=%p inner=%p beg=%p end=%p n=%lld", self, inner, beg, end, n);
            if (n > 0 && n < 5000) {
                for (long long i = 0; i < n && i < 60; i++) {
                    char* e = beg + i * 0x20;
                    unsigned long long len = *(unsigned long long*)(e + 0x10);
                    unsigned long long cap = *(unsigned long long*)(e + 0x18);
                    const char* s = (cap > 15) ? *(const char**)e : e;
                    if (len > 0 && len < 200 && s) {
                        char tmp[201] = {0};
                        memcpy(tmp, s, (size_t)(len < 200 ? len : 200));
                        logf("  catlist[%lld] len=%llu cap=%llu s='%s'", i, len, cap, tmp);
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("catlist fault"); }
    }
    __try { if (g_listOrig) g_listOrig(self, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("catlist trampoline fault"); }
}

static DWORD WINAPI init_thread(LPVOID) {
    Sleep(1500);
    if (!MJ_Require(OWNER) || !MJ_Resolve(&g_mj)) { logf("Mewjector v3 missing"); return 0; }
    logf("init begin owner=%s base=0x%llX", OWNER, (unsigned long long)g_mj.GetGameBase());
    read_ini();
    {
        // 启动时把当前命令文件的时间戳记为已处理，避免重放上次遗留的命令
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExA(CONSOLE_CMD_FILE, GetFileExInfoStandard, &fad))
            g_cmdMtime = fad.ftLastWriteTime;
    }

    int hTurn = 0, hFrame = 0;
    // 2026-12-03（1.2）：RVA 已重定位（证据 notes/mewgenics/1.2-hooks.md），
    // 战斗三件套 + console 恢复安装；命令泵仍挂 CatDrawer update（见 hook_cat_drawer）。
    if (g_turnOn) {
        hTurn = g_mj.InstallHook(RVA_NEXT_TURN, 0, (void*)&hook_nextturn, (void**)&g_nextTurnOrig, 100, OWNER);
        logf("hook NextTurn rva=0x%llX ok=%d", (unsigned long long)RVA_NEXT_TURN, hTurn);
    }
    // FrameBegin 1.2 = 0x9D65A0：命令泵挂这里（每 15 帧 poll 一次），冒险中也能执行。
    hFrame = g_mj.InstallHook(RVA_FRAME_BEGIN, 0, (void*)&hook_frame, (void**)&g_frameOrig, 100, OWNER);
    logf("hook FrameBegin rva=0x%llX ok=%d", (unsigned long long)RVA_FRAME_BEGIN, hFrame);
    int hApply = 0;
    hApply = g_mj.InstallHook(RVA_APPLY, 0, (void*)&hook_apply, (void**)&g_applyOrig, 100, OWNER);
    logf("hook ApplyTurnAction rva=0x%llX ok=%d", (unsigned long long)RVA_APPLY, hApply);
    int hDmg = g_mj.InstallHook(RVA_RECEIVE_DMG, 0, (void*)&hook_damage, (void**)&g_dmgOrig, 100, OWNER);
    logf("hook ReceiveDamage rva=0x%llX ok=%d", (unsigned long long)RVA_RECEIVE_DMG, hDmg);
    int hCon = 0;
    // Console 1.2 候选 = 0xA0F780（"Executed: " 唯一引用），但它开头的参数是 rcx 字符串、rdx 未使用，
    // 与 hook_console 的 (self, std::string*, flag) 是否一致**未验**；读错指针会在游戏线程里崩。
    // 先不装，签名确认后再开（见 notes/mewgenics/1.2-hooks.md）。
    // hCon = g_mj.InstallHook(RVA_CONSOLE, 0, (void*)&hook_console, (void**)&g_consoleOrig, 100, OWNER);
    logf("hook Console rva=0x%llX skipped (signature unverified)", (unsigned long long)RVA_CONSOLE);
#if 0   // EquipHandler / ClassChooser：1.2 RVA 未定/未验（见 notes/mewgenics/1.2-hooks.md）
    int hEH = g_mj.InstallHook(0x30A050, 0, (void*)&hook_equip_handler, (void**)&g_equipHandlerOrig, 100, OWNER);
    logf("hook EquipHandler rva=0x30A050 ok=%d", hEH);
    int hCC = g_mj.InstallHook(0x13D650, 0, (void*)&hook_classChooserInit, (void**)&g_ccInitOrig, 10, OWNER);
    logf("hook ClassChooserInit rva=0x13D650 ok=%d", hCC);
#endif
    // 2026-12-03 12:0x：装备链已按 1.1 特征重定位（notes/mewgenics/1.2-hooks.md）。
    // 先装观测 hook（EquipWrap/Equip2/Ins1）拿真实参数；程序化装备的调用 RVA 已同步换成 1.2 值。
    int hEq = g_mj.InstallHook(RVA_EQUIPWRAP, 0, (void*)&hook_equip_wrap, (void**)&g_equipWrapOrig, 100, OWNER);
    logf("hook EquipWrap rva=0x%llX ok=%d", (unsigned long long)RVA_EQUIPWRAP, hEq);
    // 2026-12-03 12:03 实测：hook 0xCEDD0 后，点「穿」装备 → 游戏 0xc0000005 @0x95E661（0xCEDD0 内部调 0x95E640 处）崩溃。
    // 0xCEDD0 的签名/身份可疑（经它时 r8 是垃圾值、data 像 UI 文本缓冲），先撤掉；
    // 穿装备路径改由 EquipWrap(0xCF2C0) 观测（1.1 里手动装/卸都经过它）。见 notes/mewgenics/1.2-hooks.md。
    int hEq2 = 0;
    logf("hook Equip2 rva=0x%llX skipped (crashed 2026-12-03 12:03)", (unsigned long long)RVA_EQUIP2);
    int hIns1 = g_mj.InstallHook(RVA_INSERT_ITEM, 0, (void*)&hook_ins1, (void**)&g_ins1Orig, 100, OWNER);
    logf("hook Ins1 rva=0x%llX ok=%d", (unsigned long long)RVA_INSERT_ITEM, hIns1);
    int hUI = g_mj.InstallHook(RVA_UI_EVENT, 0, (void*)&hook_ui_event, (void**)&g_uiOrig, 100, OWNER);
    logf("hook UIEvent rva=0x%llX ok=%d", (unsigned long long)RVA_UI_EVENT, hUI);
    int hIBox = g_mj.InstallHook(RVA_IBOX_CLICK, 0, (void*)&hook_ibox_click, (void**)&g_iboxOrig, 100, OWNER);
    logf("hook IBoxClick rva=0x%llX ok=%d", (unsigned long long)RVA_IBOX_CLICK, hIBox);
    int hAf = g_mj.InstallHook(RVA_INV_UPDATE, 0, (void*)&hook_af, (void**)&g_afOrig, 100, OWNER);
    logf("hook InvUpdate rva=0x%llX ok=%d", (unsigned long long)RVA_INV_UPDATE, hAf);
    int hPSync = g_mj.InstallHook(RVA_PANEL_SYNC, 0, (void*)&hook_panel_sync, (void**)&g_psyncOrig, 100, OWNER);
    logf("hook PanelSync rva=0x%llX ok=%d", (unsigned long long)RVA_PANEL_SYNC, hPSync);
    int hEquip2 = g_mj.InstallHook(RVA_EQUIP2, 0, (void*)&hook_cedd, (void**)&g_ceddOrig, 100, OWNER);
    logf("hook Equip2(cedd) rva=0x%llX ok=%d", (unsigned long long)RVA_EQUIP2, hEquip2);
    int hDrag = g_mj.InstallHook(RVA_EQUIP_DRAG, 0, (void*)&hook_equip_drag, (void**)&g_dragOrig, 100, OWNER);
    logf("hook EquipDrag rva=0x%llX ok=%d", (unsigned long long)RVA_EQUIP_DRAG, hDrag);
    int hEW = g_mj.InstallHook(RVA_EQUIP2_WRAP, 0, (void*)&hook_equip2_wrap, (void**)&g_ewOrig, 100, OWNER);
    logf("hook Equip2Wrap rva=0x%llX ok=%d", (unsigned long long)RVA_EQUIP2_WRAP, hEW);
    // 2026-12-03 B3（1.2）：当前猫探针
    int hCD = g_mj.InstallHook(RVA_DRAWER_UPDATE, 0, (void*)&hook_cat_drawer, (void**)&g_drawerOrig, 100, OWNER);
    logf("hook CatDrawer(1.2) rva=0x%llX ok=%d", (unsigned long long)RVA_DRAWER_UPDATE, hCD);
    int hCI = g_mj.InstallHook(RVA_CATINFO, 0, (void*)&hook_cat_info, (void**)&g_infoOrig, 100, OWNER);
    logf("hook CatInfo(1.2) rva=0x%llX ok=%d", (unsigned long long)RVA_CATINFO, hCI);
    int hCL = g_mj.InstallHook(RVA_SELECTCAT, 0, (void*)&hook_cat_list, (void**)&g_listOrig, 100, OWNER);
    logf("hook CatList(1.2) rva=0x%llX ok=%d", (unsigned long long)RVA_SELECTCAT, hCL);
    // 屏幕→家园世界坐标 hook 撤掉（主菜单也走 0x995290，hook 破坏主菜单鼠标）。
    // int hSTW = g_mj.InstallHook(0x995290, 0, (void*)&hook_stw, (void**)&g_stwOrig, 10, OWNER);
    // logf("hook ScreenToWorld rva=0x995290 ok=%d", hSTW);
    // House::update（House 专用，主菜单不调）：hook 后读 this+0x88 = 悬停房间。
    // 2026-12-04：新版 buildid 27136843 进家园崩，二分用 run\no_househook.flag 跳过这两个 hook。
    WIN32_FILE_ATTRIBUTE_DATA hfad;
    bool noHouseHook = GetFileAttributesExA(
        mp("run\\no_househook.flag"),
        GetFileExInfoStandard, &hfad) != 0;
    if (noHouseHook) {
        logf("house hooks disabled by run\\no_househook.flag");
    } else {
        int hHU = g_mj.InstallHook(0x1EE5A0, 0, (void*)&hook_house_update, (void**)&g_hupOrig, 100, OWNER);
        logf("hook HouseUpdate rva=0x1EE5A0 ok=%d", hHU);
        int hRP = g_mj.InstallHook(0x1ECBE0, 0, (void*)&hook_room_panel, (void**)&g_panelOrig, 100, OWNER);
        logf("hook RoomPanel rva=0x1ECBE0 ok=%d", hRP);
    }
    // 2026-12-03：0xF1C80 不能 hook（SEH/inline 栈布局，实测崩溃）——暂时不装。
    // int hOP = g_mj.InstallHook(RVA_SELECTCAT_OPEN, 0, (void*)&hook_open, (void**)&g_openOrig, 100, OWNER);
    // logf("hook Open(1.2) rva=0x%llX ok=%d", (unsigned long long)RVA_SELECTCAT_OPEN, hOP);
    // 0x2E24D0 的签名没验证过（参数个数是猜的），hook 它可能破坏栈——先不装。
    // V1 边界：启动先记一次 rogue 全局状态基线（g_rsTick=29 让下一次轮询立即执行）
    g_rsTick = 29;
    __try { poll_rogue_state(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    CreateThread(nullptr, 0, collar_worker, nullptr, 0, nullptr);  // 项圈扫描放后台线程
    CreateThread(nullptr, 0, hc_keeper_thread, nullptr, 0, nullptr); // 家园加载后预建 HouseCat 表
    // P4a：ImGui overlay（Gdi32!SwapBuffers IAT hook）。钩子只是替换 IAT 条目；
    // ImGui 初始化推迟到第一次 SwapBuffers（GL context 当前时）。
    // 2026-12-04：MEWOBS_NO_OVERLAY=1 或 run\no_overlay.flag 存在时跳过 overlay（二分注入崩溃用）。
    char noOv[8] = {0};
    GetEnvironmentVariableA("MEWOBS_NO_OVERLAY", noOv, sizeof(noOv));
    bool noOverlay = !strcmp(noOv, "1");
    if (!noOverlay) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        noOverlay = GetFileAttributesExA(
            mp("run\\no_overlay.flag"),
            GetFileExInfoStandard, &fad) != 0;
    }
    if (noOverlay) {
        logf("overlay: disabled by NO_OVERLAY (env or run\\no_overlay.flag)");
    } else {
        overlay_init();
    }
    logf("ready turn=%d frame=%d sample_every=%d", hTurn, hFrame, g_sampleEvery);
    return 0;
}

extern void presets_init_paths();   // overlay_presets.cpp（mod 化：预设路径）

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        mod_dir_init(hModule);   // 2026-12-04 mod 化：数据/日志路径相对 dll 目录
        // 长期持有的路径用 mp_dup（mp 是轮转池，会被后续调用覆盖——曾导致日志被当命令注入）
        SCENE_STATE_FILE = mp_dup("run\\scene_state.json");
        CONSOLE_CMD_FILE = mp_dup("run\\console_cmd.txt");
        CATS_JSON        = mp_dup("run\\cats.json");
        INV_JSON         = mp_dup("run\\inv.json");
        STATE_JSON       = mp_dup("run\\state.json");
        presets_init_paths();    // overlay_presets.cpp：预设/自动存档路径
        DisableThreadLibraryCalls(hModule);
        HANDLE t = CreateThread(nullptr, 0, init_thread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
