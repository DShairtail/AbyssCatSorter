// mewobs — Mewgenics 观测探针（帧驱动快照 + diff）
// 读取层移植自 CombatRoster（MIT, TotSamiyMorzh/mewgenics-combat-roster）。
// 设计：FrameBegin 每帧计数，每 sample_every 帧遍历一次战场，与上一份快照 diff，
// 只有变化才写 dump。中毒掉血、状态叠层这种瞬变因此不会被漏掉。

#include <windows.h>
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <string>

#include "roster_core.h"
#include "catdata.h"
#include "mewjector.h"
#include "hook_compat.h"
#include "house_overlay.h"
#include "house_view.h"
#include "house_filter.h"
#include "ability_catalog.h"
#include "house_sets.h"

using namespace mc;

// --- config --------------------------------------------------------------------
const char*    OWNER          = "mewobs";
// 2026-12-15 更新适配（buildid 27215874 → 27388741）：以下带 buildid 27215874 注释的点已按 func_diff
// 切到 27388741（RVA_ 常量 / install_verified / 裸 base+0x 均已对齐；注释里的旧说明是历史）。
// changed（hAvm2 5 参、hLvlApply）+ static（vtable/全局槽）的证据见 mewgenics/notes/update-27388741.md。
const UINT_PTR RVA_FRAME_BEGIN = 0x9DA070; // buildid 27215874（+0x5B40；旧 0x9D6590）：FrameBegin（旧版签名唯一命中）；命令泵挂这里
const UINT_PTR RVA_NEXT_TURN   = 0x901BD0; // buildid 27215874（+0x5B40；旧 0x8FE450）：TurnControl::NextTurn（函数长度 0x117A 与旧一致）
const UINT_PTR RVA_APPLY        = 0x902D50; // buildid 27215874（+0x5B40；旧 0x8FF5D0）：ApplyTurnAction（签名唯一命中；序言 type 分派）
const UINT_PTR RVA_RECEIVE_DMG  = 0x115540; // buildid 27215874（+0xB0；旧 0x115480）：ReceiveDamage（签名唯一命中；函数内 +0x107E 有 mov esi,[rdx+0x90]）
const UINT_PTR RVA_CONSOLE      = 0xA0D760; // 1.2（旧 0xA14AA0）：ExecuteCommand（"Executed: " 唯一引用）；签名待真机核
const UINT_PTR RVA_EQUIP_ENTRY  = 0xCDAF0;  // 1.2（旧 0xC8C20）：写槽入口（kind 分派 + 空槽判断）；27109250 未变
const UINT_PTR RVA_EQUIP2       = 0xCEDA0;  // 1.2（旧 0xCA2E0）：UI 装备路径包装 (cat, item, container, a4)
const UINT_PTR RVA_EQUIPWRAP    = 0xCF290;  // 1.2（旧 0xCA3B0）：手动装/卸包装（+0x9C 写槽、+0xC8 insert_item）；27109250 未变
const UINT_PTR RVA_INSERT_ITEM  = 0x2EC150; // buildid 27215874：0x2F0E00 候选证据不足（疑非 insert_item），暂回退让 install_verified 跳过；定位后再开
const UINT_PTR RVA_UI_EVENT     = 0x633AD0; // 27136843：-0x10 修正（原 0x6366D0 在函数内 +0x10）
const UINT_PTR RVA_EQUIP_SLOT   = 0xC88D0;  // 1.2：装备槽处理（EquipWrap 的另一个调用者）——观测调用者 RVA，找点击卸下的 UI handler
const UINT_PTR RVA_IBOX_CLICK   = 0x35A560; // 27136843：-0x10 修正（原 0x35CE80 在函数内 +0x10）
const UINT_PTR RVA_INV_UPDATE   = 0x35E0F0; // buildid 27215874：InventoryScreen2 vtable slot10（RTTI 0xF47DC0；旧 0x35AF00）
const UINT_PTR RVA_INV_REPACK   = 0x35CE10; // 1.3（27388741）：InventoryScreen2 重排 box（12-03 旧值 0x359C30=27109250；27215874=0x35F680；27102238=0x359B10）
const UINT_PTR RVA_STORE_ENUM   = 0x2EE7C0; // 1.3（27388741）：ItemStore 分组枚举 (store,out*,group,filter*)（27102238 0x2EEBD0 → 27215874 0x2F10A0 → 1.3 0x2F11D0）
const UINT_PTR RVA_CRT_FREE     = 0xD99450; // 1.3：CRT free 实现（.pdata 函数，0x3C 字节，HeapFree；0xD7AFE4 是 jmp 它的 thunk 不在 pdata）——释放 RVA_STORE_ENUM 的 vector（旧文档 0xD75354 是误记：那在 strtol 内）
const UINT_PTR RVA_BTN_CLICK    = 0x99DF70; // 1.3：Button 原生点击（rcx=btn, dl=1）→ 0x9A0330 状态检查 → 音效 → [btn+0xF0] vt[2]
const UINT_PTR RVA_BTN_CLICK_LT = 0x99E130; // 1.3：轻点击（手动点 backpack 时日志 click80 命中它；[btn+0x59] 才转 0x9A0120，backpack 的该字节=0）
const UINT_PTR RVA_CATSEL_WRITE = 0xE6770;  // 1.3：CatSelector 写当前猫（sel,key → sel+0x88/+0x78/+0x80；27102238 0xE67A0 moved）
const UINT_PTR RVA_MAP_UPDATE   = 0x3A17F0; // buildid 27215874：MapScreen vtable slot10（RTTI 0xF49380；旧 0x39E740）
const UINT_PTR RVA_LEVEL_UPDATE = 0x395500; // buildid 27215874：LevelUpScreen vtable slot9（RTTI 0xF4B340；旧候选 0x392460 不在 pdata，已替换）
const UINT_PTR RVA_CLASS_UPDATE = 0x144F30; // buildid 27215874：ClassChooser vtable slot10（RTTI 0xF4BAB0；旧 0x144E70）
const UINT_PTR SLOT_HOUSE_INV_12 = 0x1415CC0; // buildid 27561992：HouseInventory@glaiel（27557204 0x1415B80；27388741 0x1417940；27215874 0x1417B00；旧 0x1411B00 过期）
const UINT_PTR RVA_PANEL_SYNC   = 0x318350; // 27136843：-0x10 修正（原 0x31AE20 在函数内 +0x10）
const UINT_PTR RVA_PANEL_REFRESH = 0x104D20; // 1.2：刷新面板候选（hunt-d；单参 panel，防重入）
// 2026-12-21：game 全局在 27561992 为 0x1415F50（27557204 为 0x1415E10；.data/BSS 平移 +0x140；引用 881、字段分布一致）。
// 2026-12-21：27557204 为 0x1415E10（27388741 为 0x1417BD0；.data/BSS 整体平移 -0x1DC0；引用 880、字段分布一致）。
// 2026-12-15：27388741 为 0x1417BD0（27215874 为 0x1417D90；RIP 引用 928/359 → 929/360）。
// 2026-12-08 历史：1.2.21698 时由旧 0x1411D90 平移 +0x6000 → 0x1417D90。
const UINT_PTR SLOT_GAME_PTR = 0x1415F50;
// 2026-12-08：主菜单「开始」的参数缓存（hook_savesel_init 抓到后，__menu_init__ 用它复现）
static void* g_menuInitRcx = nullptr;
static void* g_menuInitRdx = nullptr;
// 2026-12-08：factory / UI 点击事件的参数缓存（__menu_factory__ 用）
static void* g_menuFacRcx = nullptr;
static void* g_menuFacR8 = nullptr;
static unsigned long long g_menuFacR9 = 0;
// 2026-12-08：btn_play 按钮 + 其 lambda 回调（hook 0x99D650 抓，__menu_cb__ 调）
static void* g_uiMakeBtnOrig = nullptr;
static void* g_menuPlayBtn = nullptr;
// 2026-12-08：0x1C6980（lambda 里「创建组件」）参数缓存
static void* g_gotoOrig = nullptr;
static void* g_gotoRcx = nullptr;
static void* g_gotoRdx = nullptr;
static void* g_gotoR8 = nullptr;
// 2026-12-08：暂停菜单按钮（0x99D650 创建；名字见 0x29AE30 的 Button_PauseMenu_*）
static void* g_pauseResumeBtn = nullptr;
static void* g_pauseQuitMenuBtn = nullptr;
static void* g_pauseQuitDesktopBtn = nullptr;
// 2026-12-08：抽屉的「≪」按钮（名字 openclose；点它关抽屉，带鱼 2026-12-08 指认）
static void* g_openCloseBtn = nullptr;
static void* g_openCloseBtns[8] = {};
static int g_openCloseCnt = 0;
// 2026-12-08：商店「走了」按钮（名字 'exit'；0x99D650 创建时缓存，__shop_exit__ 点它）
static void* g_shopExitBtn = nullptr;
// 2026-12-08：宝箱「chest」与事件结果「skip」按钮（带鱼 2026-12-08 要求列入自动化清单：调用不模拟）
static void* g_chestBtn = nullptr;
// 2026-12-08 19:5x：事件选项按钮（名字 choice0..choiceN，0x99D650 创建）。手动点选项时 SWF 自己调
// roll/apply（日志 caller 0x9bfbfb）；旧 __event_pick__ 又手调一次 roll = 重复动作。改成点按钮。
// 2026-12-08 19:5x：通用「按钮名 → 指针」缓存（24 条）。事件选项实际是属性按钮（con_tt/dex_tt/int_tt…），
// 没有 choice0..2；有了这个缓存，`__btn__ <name>` 能点任意最近创建的 UI 按钮（不模拟键鼠）。
struct BtnSlot { char name[24]; void* ptr; DWORD born; };
static BtnSlot g_btnCache[48];
static int g_btnN = 0;
// 2026-12-09 00:1x：事件生命周期打点（状态机用）。hook_ev_init 时更新；
// 取事件内按钮只认 born >= 这个值，避免点到上一段事件的旧对象（StacyMutant2 点 bounds0 点不动就是旧对象）。
static DWORD g_evLifeTick = 0;
// 2026-12-08 20:0x：无名按钮（nm 为空）按创建顺序缓存——手动点事件选项时 click80 的按钮不是
// str_tt/choice* 这些有名按钮（旧会话实测地址 0xF28，列表里找不到），疑为无名点击层。
static void* g_anonBtns[16];
static int g_anonN = 0;
// 2026-12-08：存档选择页槽按钮（bounds0/1/2 → 槽 0/1/2；带鱼要求测试用槽 3 = bounds2）
static void* g_slotBtn = nullptr;
// 2026-12-08：点槽链路（0x1C2ED0 / 0x1C20B0）的缓存与探针数据（slot_probe_call 在前面用，声明提前）
static void* g_slotConfirmOrig = nullptr;
static void* g_slotTransOrig = nullptr;
static void* g_slotUpdateOrig = nullptr;
static void* g_slotSaveSel = nullptr;              // 0x1C20B0 的 this（疑似 SaveSelection，RTTI 待核）
static unsigned long long g_slotPCache = 0;        // 0x1C2ED0 的 [rcx]（槽数据对象指针）
static int g_slotIdxCache = -1;                    // 0x1C2ED0 的 [rcx+8]（槽号）
// 2026-12-08：暂停链路——0x298DD0（每帧输入检查）的 this（暂停管理器），0x298EE0 打开 PauseMenu。
static void* g_inputMgr = nullptr;
static void* g_298dd0Orig = nullptr;

// --- 2026-12-03：Mewgenics 1.2（1.2.21655，buildid 27102238）重定位后的 RVA -------------
// 旧 1.1 值在注释里；RTTI 定位脚本 tmp/20261203-update/locate_rtti.py，验证顺序见
// notes/mewgenics/1.2-db-update.md。1.2 下旧战斗/装备/console hook 全部失效，暂不安装。
const UINT_PTR RVA_DRAWER_UPDATE  = 0xF0610;  // 旧 0xE9AC0：CatStatsDrawer update（每帧，兼命令泵）
const UINT_PTR RVA_CATINFO        = 0xE68C0;  // 旧 0xE1A00：CatInfo 填充（候选，待真机核）
const UINT_PTR RVA_SELECTCAT      = 0xF1040;  // 旧 0xEBBA0：SelectCat(this, HouseCat*, bool)
const UINT_PTR RVA_SELECTCAT_OPEN = 0xF1C50;  // 旧 0xEC7B0：选中+打开抽屉（真入口；0xF1C92 只是 try 块中点）
const UINT_PTR RVA_GETCATDATA     = 0xDC0E0;  // 旧 0xD7220：GetCatDataByKey
const UINT_PTR RVA_VT_DRAWER      = 0xF17EA0; // buildid 27215874：RTTI CatStatsDrawer（旧 0xF13E60）
const UINT_PTR RVA_VT_HOUSECAT    = 0xF2EE78; // buildid 27215874：RTTI HouseCat（旧 0xF2ADC8）——家园扫描依赖它，必须先改

// --- 场景检测静态槽（2026-11-29，mod-state-survey 调研）--------------------------
const UINT_PTR SLOT_INV_SCREEN = 0x13F9450;  // 27388741：旧值在基线已失效（无静态新址，probe 未用；场景检测靠 tick）
const UINT_PTR SLOT_MAP_SCREEN = 0x13E2F70;  // 27388741：旧值指向字符串数据（无静态新址，probe 未用）
const UINT_PTR SLOT_HOUSE_INV  = 0x1415CC0;  // HouseInventory@glaiel（27561992 与 SLOT_HOUSE_INV_12 同址）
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
static void scene_watch();         // 场景变化事件（2026-12-06）
static void state_report(bool quiet);   // 2026-12-09 状态机：scene_watch 每 500ms 兜底写 game_state.json
static void exec_flush_pending();      // 2026-12-15：控制台命令队列补发（hook_frame 每帧）
static void skip_intro_poll();         // 2026-12-15：机制化跳过场状态机（hook_frame 每帧）
static const char* scene_now();        // 定义在 scene_watch 前
static void read_rogue_state();
static void poll_rogue_state();    // 定义在 read_rogue_state 后；hook_frame/init_thread 调用
static void poll_brain_auto();     // 2026-12-11：自动托管状态机（hook_13d230 记录 → 帧回调托管）
static void host_save_config();    // 2026-12-11：托管配置保存（run\host_config.json）
static int  host_name_of(void* ch, char* out, int cap);   // 2026-12-11：角色显示名
static int  host_name_in_list(const char* name);          // 2026-12-12：托管名单判定（前向）
static void weight_over_apply(void* ch, const char* catName);   // 2026-12-11：两级权重偏好应用
static void weight_over_set(const char* cat, const char* key, double v);   // 2026-12-11：权重偏好写入
static void stage_apply_at_turn(void* ch);   // 2026-12-11：阶段机（回合开始应用焦点+权重）
static void brain_unhost_char(void* ch);   // 2026-12-11：endTurn 前结束托管（交回 PlayerBrain，原生隐藏面板）
static void saved_brain_remove(void* ch);  // 2026-12-11：结束托管后从 saved 表移除（否则下回合被当成已托管）
static void poll_host_pending();   // 2026-12-11：面板/命令的托管请求（游戏线程执行）
static void host_snapshot();       // 2026-12-11：我方单位快照（overlay 面板用）
static void turn_state_write();    // 2026-12-11：回合信息实时落盘（run\turn_state.json，当前+后续，过滤死亡）

static int g_sampleEvery = 15;   // frames; ~4 samples/sec at 60fps

// 2026-12-08：缓存游戏自己传给 GetCatDataByKey 的 map（game 全局 0x1411D90 失效的替代）
static void* volatile g_catMapFromGame = nullptr;
static void* __fastcall hook_getcatdata(void* map, unsigned long long key);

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
// 2026-12-06：logf 被多线程并发调用（overlay 渲染线程 + 游戏线程 hook），
// 静态 CRT 的浮点格式化/locale 初始化在并发下会崩（movdqa 栈对齐）。加全局锁串行化。
static INIT_ONCE g_logOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_logCS;
static BOOL CALLBACK log_cs_init(PINIT_ONCE, PVOID, PVOID*) { InitializeCriticalSection(&g_logCS); return TRUE; }
static void maybe_rotate_big();   // 前置声明（定义在 logf 之后的 rotate 区）
void logf(const char* fmt, ...) {
    InitOnceExecuteOnce(&g_logOnce, log_cs_init, nullptr, nullptr);
    EnterCriticalSection(&g_logCS);
    const char* path = mp("run\\mewobs.log");
    FILE* f = fopen(path, "a");
    if (f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
        fputc('\n', f); fclose(f);
    }
    static int cnt = 0;
    if (++cnt % 500 == 0) maybe_rotate_big();
    LeaveCriticalSection(&g_logCS);
}

// 2026-12-13：按 fuzz_test 归档日志——每次开始新的 fuzz_test 时，把当前 mewobs.log 改名归档到
// run\logs\mewobs.YYYYMMDD-HHMMSS[-N].log，新 fuzz 从空日志开始。避免单文件无限增长。
// 调用者必须已持有 g_logCS（logf 内部调用时）或用 rotate_log_now 包装。
static void rotate_log_raw() {
    const char* dir = mp("run\\logs");
    CreateDirectoryA(dir, nullptr);
    const char* path = mp("run\\mewobs.log");
    SYSTEMTIME st; GetLocalTime(&st);
    char arch[512];
    for (int k = 0; k < 100; ++k) {
        if (k == 0) {
            _snprintf_s(arch, sizeof(arch), _TRUNCATE,
                        "run\\logs\\mewobs.%04d%02d%02d-%02d%02d%02d.log",
                        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        } else {
            _snprintf_s(arch, sizeof(arch), _TRUNCATE,
                        "run\\logs\\mewobs.%04d%02d%02d-%02d%02d%02d-%d.log",
                        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, k);
        }
        const char* ap = mp(arch);
        if (MoveFileA(path, ap)) break;
    }
}
static void rotate_log_now() {
    EnterCriticalSection(&g_logCS);
    rotate_log_raw();
    LeaveCriticalSection(&g_logCS);
}
// logf 内调用（已持锁）：单文件 >50MB 强制切分
static void maybe_rotate_big() {
    const char* path = mp("run\\mewobs.log");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return;
    if (fad.nFileSizeLow < 50u * 1024u * 1024u) return;
    rotate_log_raw();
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
static bool  g_frameOn = true, g_turnOn = true;
static void* g_tc = nullptr;              // TurnControl*
static volatile LONG g_frameCount = 0;
static volatile LONG g_unitSeq = 0;       // short ids for units

// 2026-12-11 回合历史：本场已发生的行动序列（供查阅/复盘）。
// 信息层（dump_turn_order）过滤死亡；记录层（这里）保留完整经历，不随死亡抹除。
// 空 actor 的 endTurn = 环境在轮末结算（如沙尘暴），记录为 env，不丢弃。
struct TurnRec { int round; const void* ch; char name[64]; int kind; char t[16]; };
static TurnRec g_turnRec[512];
static volatile LONG g_turnRecN = 0;
static volatile LONG g_turnRound = 0;
static unsigned long g_turnSeq = 0;   // 2026-12-14：每个 endTurn apply 递增（turn 边界；同一 actor 额外回合也能区分）
static void turn_rec_clear() { g_turnRecN = 0; g_turnRound = 0; }
static void turn_rec_add(const void* ch, const char* nm, int kind) {
    LONG n = g_turnRecN;
    if (n >= 512) return;
    TurnRec& r = g_turnRec[n];
    // 轮数以游戏自己的计数（TC+0x158）为准；读不到再退回自算值。
    r.round = g_tc ? rdv<int>(g_tc, off::TC_GameRound, (int)g_turnRound) : (int)g_turnRound;
    r.ch = ch;
    strncpy_s(r.name, (nm && nm[0]) ? nm : (ch ? "?" : "<env>"), sizeof(r.name) - 1);
    r.kind = kind;
    SYSTEMTIME st; GetLocalTime(&st);
    _snprintf_s(r.t, sizeof(r.t), _TRUNCATE, "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    g_turnRecN = n + 1;
    // 实时追加到 run\turn_history.jsonl（记录层；低频率，每行动一行）
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\turn_history.jsonl"), "a") == 0 && f) {
        fprintf(f, "{\"ev\":\"turn\",\"round\":%d,\"name\":\"%s\",\"ptr\":\"%p\",\"kind\":%d,\"env\":%s,\"t\":\"%s\"}\n",
                r.round, r.name, ch, kind, ch ? "false" : "true", r.t);
        fclose(f);
    }
}
// 战斗开始：重置本场回合历史（内存 + 文件）。
static void turn_hist_reset() {
    turn_rec_clear();
    g_turnRound = 1;   // 第 1 回合
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\turn_history.jsonl"), "w") == 0 && f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(f, "{\"ev\":\"battleStart\",\"t\":\"%04d-%02d-%02d %02d:%02d:%02d\"}\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        fclose(f);
    }
}
// 记录层事件：倒下（down）/ 复活（revive）。回合用游戏轮数。
static void turn_hist_event(const char* ev, const char* name) {
    int round = g_tc ? rdv<int>(g_tc, off::TC_GameRound, (int)g_turnRound) : (int)g_turnRound;
    SYSTEMTIME st; GetLocalTime(&st);
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\turn_history.jsonl"), "a") == 0 && f) {
        fprintf(f, "{\"ev\":\"%s\",\"round\":%d,\"name\":\"%s\",\"t\":\"%02d:%02d:%02d\"}\n",
                ev, round, (name && name[0]) ? name : "?", st.wHour, st.wMinute, st.wSecond);
        fclose(f);
    }
}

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
static int g_zeroFrames = 0;   // 角色单位连续为空帧数（battleEnd 确认用，2026-12-06）

typedef void (__fastcall *fn_void1)(void*);
static fn_void1 g_frameOrig = nullptr;
static fn_void1 g_nextTurnOrig = nullptr;
typedef void (__fastcall *fn_apply)(void*, const void*);
static fn_apply g_applyOrig = nullptr;
typedef void (__fastcall *fn_dmg)(void*, const void*);
static fn_dmg g_dmgOrig = nullptr;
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
// 1.2 场景判据（2026-12-06）：屏幕对象按需创建、旧静态槽失效——用各屏 update 的最近 tick。
static volatile DWORD g_tickHouse = 0, g_tickEquip = 0, g_tickMap = 0, g_tickLevel = 0, g_tickClass = 0, g_tickEvent = 0, g_tickShop = 0, g_tickSavesel = 0, g_tickSceneChange = 0;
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

// 2026-12-12：holder list 全量 dump（每轮重置/快照的前置观测）。
static void holder_dump() {
    if (!g_tc) { logf("heldump: no tc"); return; }
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    const void* list   = rdp(holder, off::Holder_List);
    if (!list) { logf("heldump: no list"); return; }
    uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
    const void* data = rdp(list, off::List_Data);
    logf("heldump: count=%u data=%p", count, data);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        const void* ch = rdp(data, i * sizeof(void*));
        if (!ch) { logf("heldump: [%u] null", i); continue; }
        char nm[64] = {0};
        read_wstring((const char*)ch + off::Ch_DisplayName, nm, sizeof(nm));
        logf("heldump: [%u] %p %s team=%d hp=%d kind=%d dead=%d", i, ch, nm,
             (int)rdv<short>(ch, off::Ch_Team, -1), rdv<int>(ch, off::Ch_HP, -1),
             rdv<int>(ch, off::Ch_Kind, -1), (int)rdv<unsigned char>(ch, off::Ch_Dead, 0));
    }
}

// 2026-12-12：holder 诊断探针 —— 入口/装场后/手动三处取数，判定快照为何读到 cap=0/count=-1。
// 只读。打前 0x28 字节 hex + list 三字段 + 前 8 个元素，足够分辨「空 list / 新 list / 垃圾指针」。
static void* g_diagLastHolder = nullptr;
static void holder_diag(const char* tag) {
    if (!g_tc) { logf("hdiag[%s]: no tc", tag); return; }
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    if (!holder) { logf("hdiag[%s]: no holder tc=%p scene=%p sub=%p", tag, g_tc, scene, sub); return; }
    const void* arr = rdp(holder, off::Holder_List);
    char hex[2 * 0x28 + 1] = {0};
    __try {
        for (int i = 0; i < 0x28; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", ((const unsigned char*)arr)[i]);
    } __except (EXCEPTION_EXECUTE_HANDLER) { hex[0] = 0; }
    int cap = -2, count = -2; void* data = nullptr;
    __try {
        cap   = *(int*)((char*)arr + 8);
        count = *(int*)((char*)arr + 0xC);
        data  = *(void**)((char*)arr + 0x10);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("hdiag[%s]: tc=%p holder=%p prevHolder=%p arr=%p cap=%d count=%d data=%p",
         tag, g_tc, holder, g_diagLastHolder, arr, cap, count, data);
    logf("hdiag[%s]: arrhex=%s", tag, hex);
    if (data && count > 0 && count <= 256) {
        int shown = 0;
        for (int i = 0; i < count && shown < 8; ++i) {
            const void* ch = rdp(data, i * sizeof(void*));
            if (!ch) continue;
            char nm[64] = {0};
            read_wstring((const char*)ch + off::Ch_DisplayName, nm, sizeof(nm));
            logf("hdiag[%s]: [%d] %p %s team=%d hp=%d kind=%d dead=%d", tag, i, ch, nm,
                 (int)rdv<short>(ch, off::Ch_Team, -1), rdv<int>(ch, off::Ch_HP, -1),
                 rdv<int>(ch, off::Ch_Kind, -1), (int)rdv<unsigned char>(ch, off::Ch_Dead, 0));
            ++shown;
        }
    }
    g_diagLastHolder = (void*)holder;
}

// 2026-12-12：holder 统计（不看前 8 个，直接数种类/队伍）——判断「我方猫什么时候进 list」。
static void holder_stat(const char* tag) {
    if (!g_tc) { logf("hstat[%s]: no tc", tag); return; }
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    if (!holder) { logf("hstat[%s]: no holder tc=%p", tag, g_tc); return; }
    const void* arr = rdp(holder, off::Holder_List);
    int cap = -2, count = -2; void* data = nullptr;
    __try {
        cap   = *(int*)((char*)arr + 8);
        count = *(int*)((char*)arr + 0xC);
        data  = *(void**)((char*)arr + 0x10);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    int nCat = 0, nSummon = 0, nEnemy = 0, nStatic = 0, nDead = 0, nOther = 0;
    char cats[1024] = {0};
    if (data && count > 0 && count <= 512) {
        for (int i = 0; i < count; ++i) {
            const void* ch = rdp(data, i * sizeof(void*));
            if (!ch) continue;
            int kind = rdv<int>(ch, off::Ch_Kind, -1);
            int team = (int)rdv<short>(ch, off::Ch_Team, -1);
            int dead = (int)rdv<unsigned char>(ch, off::Ch_Dead, 0);
            if (dead) ++nDead;
            if (kind == 4) ++nStatic;
            else if (kind == 3) {
                ++nCat;
                if (team == 1) {   // 只记我方猫（避免召唤/敌猫混淆）
                    char nm[64] = {0};
                    read_wstring((const char*)ch + off::Ch_DisplayName, nm, sizeof(nm));
                    int hp = rdv<int>(ch, off::Ch_HP, -1);
                    size_t off2 = strnlen(cats, sizeof(cats) - 1);
                    _snprintf_s(cats + off2, sizeof(cats) - off2, _TRUNCATE, "%s%s(hp%d%s)",
                                off2 ? " " : "", nm, hp, dead ? ",dead" : "");
                }
            }
            else if (kind == 0) ++nSummon;
            else if (kind == 1 || kind == 2) ++nEnemy;
            else ++nOther;
            (void)team;
        }
    }
    logf("hstat[%s]: tc=%p holder=%p cap=%d count=%d cat=%d summon=%d enemy=%d static=%d other=%d dead=%d",
         tag, g_tc, holder, cap, count, nCat, nSummon, nEnemy, nStatic, nOther, nDead);
    logf("hstat[%s]: cats=[%s]", tag, cats);
    static int s_lastCatN = -1;
    if (s_lastCatN >= 0 && nCat < s_lastCatN) logf("hstat[%s]: *** CAT DROP %d -> %d ***", tag, s_lastCatN, nCat);
    if (nCat > s_lastCatN) s_lastCatN = nCat;
}

static void snapshot() {
    if (!g_tc) return;
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    const void* list   = rdp(holder, off::Holder_List);
    if (!list) {
        // 2026-12-06 23:4x 实测：战斗结束后 tc→scene→sub→holder→list 链可能失效（读不到 list），
        // 原逻辑直接 return 会让 g_battleActive 卡 true——第二场不重发 battleStart、
        // 升级/地图屏全被 BATTLE 盖住。这里用 45 帧确认结束。
        if (g_battleActive && ++g_zeroFrames >= 45) {
            dump_json("battleEnd", "");
            logf("battle end detected (list gone)");
            g_battleActive = false;
            g_prevN = 0;
            g_zeroFrames = 0;
        }
        return;
    }
    uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
    const void* data = rdp(list, off::List_Data);
    if (!data || count == 0 || count > 254) {
        if (g_battleActive) {
            dump_json("battleEnd", "");
            logf("battle end detected");
            g_battleActive = false;
            g_prevN = 0;
        }
        g_zeroFrames = 0;
        return;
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

    // 战斗结束 = 角色单位清空（列表里可能残留尸体/物件，count 不为 0）。
    // 连续 45 帧 n==0 才认，避开加载/换场瞬间。2026-12-06：第一场打完列表没清空，
    // g_battleActive 一直 true，第二场就不重发 battleStart——就是这里漏的。
    if (n == 0) {
        if (g_battleActive) {
            if (++g_zeroFrames >= 45) {
                dump_json("battleEnd", "");
                logf("battle end detected (no units)");
                g_battleActive = false;
                g_prevN = 0;
                g_zeroFrames = 0;
            }
        }
        return;
    }
    g_zeroFrames = 0;
    if (!g_battleActive) {
        g_battleActive = true;
        dump_json("battleStart", "");
        turn_hist_reset();   // 2026-12-11：新一场战斗 → 清空回合历史
        logf("battle start detected");
    }

    static bool first = true;
    for (int i = 0; i < n; ++i) {
        const UnitSnap* p = find_prev(cur[i].ch);
        if (!p) {
            emit_unit_full(cur[i], first ? "unitInit" : "unitNew");
            continue;
        }
        if (!first && p->dead != cur[i].dead)
            turn_hist_event(cur[i].dead ? "down" : "revive", cur[i].name);   // 记录层：倒下/复活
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
static void poll_lvlup_wait();      // 2026-12-09：升级替换面板帧回调等待（不阻塞主线程）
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

// 2026-12-08：抓家园点击处理 0x20C870（0x8A8 字节，0 direct callers = 虚函数），参数限速打印。
static void* g_20c870Orig = nullptr;
static void __fastcall hook_20c870(void* a1, void* a2, void* a3, void* a4) {
    static DWORD lastLog = 0;
    DWORD now = GetTickCount();
    if (now - lastLog > 500) {
        lastLog = now;
        logf("click870: this=%p a2=%p a3=%p a4=%p", a1, a2, a3, a4);
    }
    if (g_20c870Orig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_20c870Orig)(a1, a2, a3, a4);
}

// 2026-12-08：抓 Button::Click(0x9A0080)——点击 ≪ 时它能带出真实按钮对象（对比缓存的 openclose）。
static void* g_9a0080Orig = nullptr;
static void* g_click80Btn = nullptr;   // 最近一次被 0x9A0080 点击的按钮（带鱼点 ≪ 后即 ≪ 本体）
static void __fastcall hook_9a0080(void* a1, void* a2, void* a3, void* a4) {
    static void* last80 = nullptr;
    if (a1 != last80) { last80 = a1; g_click80Btn = a1; logf("click80: btn=%p a2=%p a3=%p a4=%p", a1, a2, a3, a4); }
    if (g_9a0080Orig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_9a0080Orig)(a1, a2, a3, a4);
}

static void __fastcall hook_frame(void* self) {
    LONG f = InterlockedIncrement(&g_frameCount);
    if (g_injPhase != 0) {
        __try { inject_step(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (f % g_sampleEvery == 0) {
        // 2026-12-06：1.2 偏移链实测成立（tc+0x18→scene+0x08→sub+0x20→holder+0x1F90→list，count/data 有效），
        // 恢复战斗快照（battleStart/unitInit/chg/damage 依赖它）。
        __try { snapshot(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { turn_state_write(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    // 2026-12-15：控制台待执行队列（bg scan 找到 console 后补发）+ 机制化跳过场的每帧状态机
    __try { exec_flush_pending(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { skip_intro_poll(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (g_frameOrig) g_frameOrig(self);
    // 2026-12-08 19:5x：collar_scan 自动触发已关——每次全内存扫 2GB（日志 collar_scan scanned=2048MB，
    // 每 1-2 分钟一次，是带鱼报告的操作卡顿源）。项圈界面需要时用 `__collar__` 命令手动扫。
    if (f % 15 == 0) {
        __try { poll_rogue_state(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { poll_brain_auto(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { poll_host_pending(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { host_snapshot(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { scene_watch(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        __try { poll_lvlup_wait(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

static void __fastcall hook_nextturn(void* self) {
    g_tc = self;
    // 2026-12-11：本轮耗尽（从 cur 沿 next 跳过 type==7 后到达 head）→ NextTurn 会重建队列 = 新一回合。
    {
        const void* head = rdp(self, off::TC_PlanHead);
        const void* cur  = rdp(self, off::TC_PlanCur);
        if (head && cur) {
            const void* p = rdp(cur, off::Plan_Next);
            int guard = 0;
            while (p && p != head && guard++ < 64) {
                if (rdv<int>(p, off::Plan_Type, 0) != 7) break;
                p = rdp(p, off::Plan_Next);
            }
            if (!p || p == head) ++g_turnRound;
        }
    }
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
    logf("NextTurn tc=%p actor=%p seq158=%d", self, actor, rdv<int>(self, off::TC_GameRound, -1));
    if (g_nextTurnOrig) g_nextTurnOrig(self);
}

// 2026-12-11：托管操控——按模式改写 GetChoice 的返回（TurnAction），hook 返回前改，下游 0x13D3D0 拷贝的就是改后的。
// mode: 0=record, 1=force_end（强制 endTurn）, 2=allowlist（只允许指定技能名）, 3=freeze（执行层丢弃动作=等待）
// 定义放这里（hook_apply 和 hook_brain_getchoice 都用）。
static int g_aiMode = 0;
static char g_aiModeSkill[64] = {0};
static void* g_aiModeActor = nullptr;   // 仅该 Character 生效；null=所有 AI
static bool g_aiModeTeam1 = false;      // 2026-12-13：freeze 只作用于 team==1——全局冻会把敌方 endTurn 也丢掉，回合链断
// 2026-12-13：外部动作模式——freeze 卡住我方回合后，__ai_action__ 只存 intent（kind/skill/坐标/时间），
// GetChoice 里用当前 owner 现场算 ability、只替换 TA 的 4 个字段（保留游戏填的 actor/+0x28/子对象）。
// 21:55 崩溃根因：存整块 TA 含命令时刻的 ability 指针，跨单位重建后悬垂（rva=0x13E992）。
struct ExtAction { int kind; char skill[64]; int tx, ty; long issued; bool ready; };
static bool g_extMode = false;
static ExtAction g_extAction = {};
// 2026-12-14：token 加 tx/ty（目标格）+ 依赖 ta_make 写的 +0x38==1 作构造标记。
// 原因：AI 预演对同 actor 同技能会刷同型 TA（23:01:41 实测吃掉过外部攻击的令牌）。
struct ExtTok { unsigned type; const void* actor; const void* ability; int tx, ty; bool valid; };
static ExtTok g_extTok = {};
static bool g_extSelfCall = false;
static unsigned long g_extTokAt = 0;
static bool g_extConsumed = false;          // 本回合外部动作已消费 → GetChoice 直接返回 endTurn 收尾
static void* g_extConsumedActor = nullptr;
// 2026-12-14：① 是否已经为这个 actor 提交过 endTurn。为 true 时 GetChoice 返回 type=1（等待），
// 不再产生第二个 endTurn（之前 41 个动作 → 82 次 endTurn apply）。SubmitAction 失败时保持 false，
// 兜底仍由 GetChoice 强制 type=3（22:56 卡死的修复路径不变）。
static bool g_extEndQueued = false;
static bool g_extAutoEnd = true;   // 2026-12-14：外部动作后是否自动 endTurn（0 = 回合内多动作）
static char g_lastAiId[40] = {0};           // 2026-12-13：外部动作命令 id（同 id 重复投递只执行一次）
static const void* find_skill_by_name(void* actor, const char* name);   // 前向声明（定义在 skill 槽读区）
// 2026-12-11：托管「自动暂停」——watch 命中某动作后自动 freeze（停住，等外部决策/恢复）。
// kind: 0=off 1=skill 2=type 3=actor(名)
static int g_watchKind = 0;
static char g_watchVal[64] = {0};
static int g_watchType = 0;
// 2026-12-11：dll 直调 ApplyTurnAction 时置位——执行层拦截（freeze/allowlist）放行我们自己的指令（如 __endturn__）。
static bool g_selfCall = false;
// 2026-12-11：恢复 brain 后重建玩家技能面板（ui-panel：0x13D230 置 brain+0x3DC，0x7988B0 RefreshButtons）。
static void brain_refresh_ui(void* brain, void* ch);
// 2026-12-11：指令通道——缓存最近 8 次动作的 ability（名 + 指针 + actor），供 __battle_submit_skill__ 复用。
static const void* g_lastAbil[8] = {};
static void* g_lastAbilActor[8] = {};
static char g_lastAbilName[8][64] = {};
static int g_lastAbilN = 0;
// 2026-12-11：退出托管——保存每个角色换 brain 前的旧 brain（PlayerBrain），供恢复。
static void* g_savedBrainChar[16] = {};
static void* g_savedBrain[16] = {};
static int g_savedBrainN = 0;
// TurnAction (mgmp_turnaction.h): +0x00 type, +0x08 ability*, +0x10 target, +0x18 dir, +0x20 actor*
// 2026-12-11：指令通道缓存——最近一次 DefaultMove 的 ability* 与 actor（构造移动指令时复用）。
// +0x04 是可变字段（实测 0x226 / 0x21f 都出现过），改成缓存最近的存活值，不再硬编码。
static const void* g_lastMoveAbility = nullptr;
static const void* g_lastMoveActor = nullptr;
static unsigned int g_lastTa04 = 0x226;
static unsigned int g_lastMoveTa04 = 0;   // 与 g_lastMoveAbility 同一次真实移动的 +0x04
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
            g_lastTa04 = *(const unsigned int*)((const char*)ta + 0x04);
            if (!strcmp(aname, "DefaultMove")) {   // 缓存移动 ability，供 __battle_move__ 复用
                g_lastMoveAbility = ability;
                g_lastMoveActor = actor;
                g_lastMoveTa04 = *(const unsigned int*)((const char*)ta + 0x04);
            }
            {   // 缓存任意 ability（名/指针/actor），供 __battle_submit_skill__ 复用
                int slot = g_lastAbilN % 8;
                g_lastAbil[slot] = ability;
                g_lastAbilActor[slot] = (void*)actor;
                strcpy_s(g_lastAbilName[slot], aname);
                ++g_lastAbilN;
            }
            if (actor) {
                read_wstring((const char*)actor + off::Ch_DisplayName, oname, sizeof(oname));
                ohp = rdv<int>(actor, off::Ch_HP, -1);
                omana = rdv<int>(actor, off::Ch_Mana, -1);
            }
            char hex[2 * 0x40 + 1] = {0};
            {
                const unsigned char* p = (const unsigned char*)ta;
                for (int i = 0; i < 0x40; ++i) {
                    _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", p[i]);
                }
            }
            char extra[900];
            _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "\"type\":%u,\"actor\":\"%p\",\"name\":\"%s\",\"ability\":\"%s\",\"tx\":%d,\"ty\":%d,\"dx\":%d,\"dy\":%d,\"hp\":%d,\"mana\":%d,\"ta_raw\":\"%s\"",
                type, actor, oname, aname, tx, ty, dx, dy, ohp, omana, hex);
            dump_json(type == 3 ? "endTurn" : "action", extra);
            logf("action type=%u actor=%p %s ability=%s target=%d,%d", type, actor, oname, aname, tx, ty);
            if (type == 3) {   // 2026-12-11：本回合结束 → 记入回合历史（记录层，不因死亡抹除）
                ++g_turnSeq;   // 2026-12-14：turn 边界（写进 turn_state.json，供外部驱动重置动作标记）
                if (actor) turn_rec_add(actor, oname, 3);
                else if (g_battleActive) turn_rec_add(nullptr, "<env>", 3);   // 空 actor = 环境轮末结算（沙尘暴等）
                int team = actor ? (int)rdv<short>((const void*)actor, off::Ch_Team, -1) : -1;
                // 2026-12-12：unhost 也只对托管名单里的真猫——召唤物（乌鸦/跳蚤）的 brain 没被我们换过，
                // 对它们 unhost 会恢复出空函数指针（CRASH rva=0，22:09:56 实测）。
                if (team == 1) {
                    char uname[64] = {0};
                    __try { host_name_of((void*)actor, uname, sizeof(uname)); } __except (EXCEPTION_EXECUTE_HANDLER) { uname[0] = 0; }
                    if (uname[0] && host_name_in_list(uname)) {
                        // 2026-12-12：fuzz 模式单位每轮重建，saved old brain 可能已释放 → unhost 恢复会空指针崩
                        // （22:16:02 实测）。测试模式下跳过 unhost，保留我们的 brain。
                        bool testMode = false;
                        __try {
                            void* app = *(void**)((uintptr_t)GetModuleHandleA(nullptr) + 0x1404B30);
                            testMode = app && *(unsigned char*)((char*)app + 0x15C0) != 0;
                        } __except (EXCEPTION_EXECUTE_HANDLER) {}
                        if (!testMode) brain_unhost_char((void*)actor);
                    }
                }
            }
            // 2026-12-11：watch 命中 → 执行完这个动作后自动暂停（g_aiMode=3，且只冻该 actor）
            if (g_watchKind != 0 && g_aiMode == 0) {
                bool hit = false;
                if (g_watchKind == 1) hit = aname[0] && !strcmp(aname, g_watchVal);
                else if (g_watchKind == 2) hit = (int)type == g_watchType;
                else if (g_watchKind == 3) hit = oname[0] && !strcmp(oname, g_watchVal);
                if (hit) {
                    g_aiMode = 0;
                    g_aiModeActor = nullptr;
                    // 2026-12-11：退出托管（恢复旧 brain），交回玩家控制；没保存过旧 brain 才退化为冻结。
                    void* old = nullptr;
                    for (int i = 0; i < g_savedBrainN; ++i)
                        if (g_savedBrainChar[i] == actor) { old = g_savedBrain[i]; break; }
                    char ex[320];
                    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                        "\"kind\":%d,\"val\":\"%s\",\"type\":%u,\"ability\":\"%s\",\"actor\":\"%p\",\"name\":\"%s\",\"exit\":%d",
                        g_watchKind, g_watchVal, type, aname, actor, oname, old ? 1 : 0);
                    dump_json("suspend", ex);
                    logf("suspend: watch hit kind=%d val=%s ability=%s actor=%s", g_watchKind, g_watchVal, aname, oname);
                    if (old) {
                        void* actorv = (void*)actor;
                        *(void**)((char*)actorv + 0x68) = old;
                        logf("suspend: exited takeover (brain restored %p)", old);
                        brain_refresh_ui(old, actorv);
                    } else {
                        g_aiMode = 3; g_aiModeActor = (void*)actor;
                        logf("suspend: no saved brain -> freeze");
                    }
                    g_watchKind = 0;   // 触发一次即清
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    // 2026-12-11：执行层拦截（freeze/allowlist）——不调原函数 = 动作被丢弃（可用于「挂起等待指令」）。
    // 关键：只冻「该 actor 自己的回合」（主动决策）；别人回合里触发的被动反应（如 ShadowstepDodge 闪避）放行。
    if (g_aiMode != 0 && ta && !g_selfCall && !g_extSelfCall) {
        __try {
            void* actor0 = *(void**)((const char*)ta + 0x20);
            bool teamOk = true;
            if (g_aiModeTeam1 && actor0) {
                int at = -1;
                __try { at = (int)rdv<short>(actor0, off::Ch_Team, -1); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                teamOk = (at == 1);
            }
            if (teamOk && (!g_aiModeActor || g_aiModeActor == actor0)) {
                void* cur = (void*)rdp(self, off::TC_CurActor);
                if (g_aiMode == 3) {
                    // 2026-12-13：只丢我方「动作」（type!=3），放行 endTurn（type==3）——否则回合队列永不推进，
                    // 外部驱动器会永远卡在同一个 actor（22:17 实测）。
                    unsigned t = *(const uint32_t*)ta;
                    if (cur == actor0 && t != 3) {
                        static int s_dropN = 0;
                        if ((++s_dropN & 0x1F) == 0) logf("apply: freeze drop type=%u actor=%p (n=%d)", t, actor0, s_dropN);
                        return;
                    }
                    // 2026-12-13：AI 的 endTurn 放行（它是回合收尾，不是决策内容）——外部动作后由它推进队列；
                    // 收紧会要求外部自己 SubmitAction endTurn，而 poll 线程调 SubmitAction 会卡命令泵（22:49 实测）。
                    if (cur == actor0 && t == 3) { logf("apply: freeze pass endturn actor=%p", actor0); }
                    else {
                        logf("apply: freeze pass passive actor=%p cur=%p", actor0, cur);
                    }
                }
                if (g_aiMode == 2) {
                    const void* abil = *(const void* const*)((const char*)ta + 0x08);
                    char anm[64] = {0};
                    if (abil) { const void* def = rdp(abil, 0x28); if (def) read_string((const char*)def + 0x88, anm, sizeof(anm)); }
                    if (cur == actor0 && strcmp(anm, g_aiModeSkill)) { logf("apply: allowlist drop '%s'", anm); return; }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_extSelfCall) {
        // 2026-12-14：令牌匹配 type/ability/actor/tx/ty 全等，且 type==2 时要求 TA+0x38==1
        //（ta_make 构造标记；AI 预演 TA 的 +0x38 恒为 0）。不匹配时照常走 freeze，
        // 10s 未消费则 expire（防 g_extSelfCall 永挂 → 冻结被静默旁路）。
        bool match = false;
        int tx0 = 0, ty0 = 0; unsigned f38 = 0;
        __try {
            unsigned t0 = *(unsigned int*)ta;
            const void* ab0 = *(const void* const*)((const char*)ta + 0x08);
            void* a0 = *(void**)((const char*)ta + 0x20);
            tx0 = *(const int*)((const char*)ta + 0x10);
            ty0 = *(const int*)((const char*)ta + 0x14);
            f38 = *(const unsigned int*)((const char*)ta + 0x38);
            match = g_extTok.valid && t0 == g_extTok.type && ab0 == g_extTok.ability && a0 == g_extTok.actor
                    && tx0 == g_extTok.tx && ty0 == g_extTok.ty
                    && (t0 == 3 || f38 == 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (match) {
            void* tokActor = (void*)g_extTok.actor;
            unsigned tokType = g_extTok.type;
            g_extSelfCall = false; g_extTok.valid = false;
            g_extConsumed = true; g_extConsumedActor = tokActor;
            g_extEndQueued = false;   // 新一轮消费：清掉上一轮的「已排队」
            logf("ext: consumed type=%u target=%d,%d f38=%u", tokType, tx0, ty0, f38);
            // 2026-12-13：apply 在游戏线程——消费外部动作后直接 SubmitAction(endTurn) 推进回合。
            // 在 poll 线程调 SubmitAction 会卡命令泵（22:49 实测），这里是安全线程。
            if (tokType == 2 && tokActor && g_extAutoEnd) {
                unsigned char endta[0x88] = {0};
                *(unsigned int*)endta = 3;
                *(unsigned int*)(endta + 0x04) = 0x226;
                *(void**)(endta + 0x20) = tokActor;
                g_extTok.type = 3; g_extTok.ability = nullptr; g_extTok.valid = true; g_extTokAt = GetTickCount();
                g_extTok.tx = 0; g_extTok.ty = 0;
                g_extSelfCall = true;
                unsigned long long base2 = (unsigned long long)hc_game_base();
                bool submitted = false;
                __try { ((void(__fastcall*)(void*, void*))(base2 + 0x903CF0))(g_tc, endta); submitted = true; }   // 2026-12-16：0x903A90 是 1.2 地址；1.3 SubmitAction=0x903CF0（0x903A90 现在不是函数头，调用即崩）
                __except (EXCEPTION_EXECUTE_HANDLER) { logf("ext: submit endturn fault"); }
                g_extSelfCall = false;
                if (submitted) g_extEndQueued = true;
                logf("ext: submit endturn actor=%p ok=%d", tokActor, (int)submitted);
            }
        }
        else if (g_extTok.valid && (unsigned long)GetTickCount() - g_extTokAt > 10000) {
            g_extSelfCall = false; g_extTok.valid = false; logf("ext: expire");
        }
    }
    if (g_applyOrig) g_applyOrig(self, ta);
}

// 2026-12-11：Brain::GetChoice 观测（RVA 0x13DA70）——rcx=Brain* this、rdx=&TurnAction(sret)。
// 只读：先调原函数，再把决策结果（TurnAction 前 0x40 字节）与 Brain 身份写 dump 事件 aichoice。
// Brain→角色：用单位 list 的 Character+0x68 == brain 匹配（读实际对象，不猜）。
static void* g_brainChoiceOrig = nullptr;
// 去重：GetChoice 每帧都被调（同一 Brain 同一结果），只记变化。8 槽环形。
static const void* g_aiSeenBrain[8] = {};
static unsigned char g_aiSeenTa[8][0x40] = {};
static unsigned g_aiSeenW = 0;
static void* brain_owner_of(const void* brain) {
    if (!g_tc || !brain) return nullptr;
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    const void* list   = rdp(holder, off::Holder_List);
    if (!list) return nullptr;
    uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
    const void* data = rdp(list, off::List_Data);
    if (!data || count == 0 || count > 254) return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        const void* ch = rdp(data, i * sizeof(void*));
        if (ch && rdp(ch, 0x68) == brain) return (void*)ch;
    }
    return nullptr;
}
// 2026-12-14：GetChoice 的收尾统一入口——保证「每个外部动作恰好一个 endTurn」。
// 已排队（g_extEndQueued）→ 返回 type=1 等待（实测 type=1 从不进入 ApplyTurnAction）；
// 否则强制 type=3（兜底，覆盖 apply 内提交失败的场合）。
static void ext_finalize_ta(unsigned char* ta, void* o) {
    if (g_extEndQueued) {
        *(unsigned int*)ta = 1;
        logf("ext: wait (endturn queued) actor=%p", o);
    } else {
        *(unsigned int*)ta = 3;
        logf("ext: force endturn (fallback) actor=%p", o);
    }
    *(void**)((char*)ta + 0x08) = nullptr;
    *(int*)((char*)ta + 0x10) = 0;
    *(int*)((char*)ta + 0x14) = 0;
}
// 2026-12-11 14:0x：detour 必须返回被调函数的返回值——原函数返回 TurnAction*（rax），调用者会用它；
// hook 是 void 时会返回 dump 逻辑的垃圾 rax（实测：rax=0 → 0x13D304 拷贝 TA 崩溃）。
static void* __fastcall hook_brain_getchoice(void* brain, void* ta) {
    void* ret = nullptr;
    if (g_brainChoiceOrig) {
        __try { ret = ((void*(__fastcall*)(void*, void*))g_brainChoiceOrig)(brain, ta); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("aichoice: orig fault"); return ret; }
    }
    if (!brain || !ta) return ret;
    __try {
        // 2026-12-13：外部动作优先——必须在「同 TA 去重」之前。只改 4 个字段（type/ability/tx/ty），
        // ability 用当前 owner 现算（+0xD0/+0xD8/技能槽）——不存命令时刻的指针（21:55 悬垂崩溃根因）。
        if (g_aiMode == 3 && g_extMode && g_extAction.ready) {
            void* owner3 = brain_owner_of(brain);
            int t3 = -1;
            if (owner3) { __try { t3 = (int)rdv<short>(owner3, off::Ch_Team, -1); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
            void* curA = (void*)rdp(g_tc, off::TC_CurActor);
            bool fresh = ((unsigned long)GetTickCount() - (unsigned long)g_extAction.issued) < 10000;
            if (owner3 && owner3 == curA && fresh
                && (!g_aiModeTeam1 || t3 == 1) && (!g_aiModeActor || g_aiModeActor == owner3)) {
                unsigned type = 2;
                const void* abil = nullptr;
                if (g_extAction.kind == 3) type = 3;
                else if (g_extAction.kind == 0) abil = rdp(owner3, 0xD0);
                else if (g_extAction.kind == 1) abil = rdp(owner3, 0xD8);
                else if (g_extAction.kind == 2) abil = find_skill_by_name(owner3, g_extAction.skill);
                if (type == 3 || abil) {
                    *(unsigned int*)ta = type;
                    *(void**)((char*)ta + 0x08) = (void*)abil;
                    *(int*)((char*)ta + 0x10) = g_extAction.tx;
                    *(int*)((char*)ta + 0x14) = g_extAction.ty;
                    g_extSelfCall = true;
                    g_extTok.type = type; g_extTok.actor = owner3; g_extTok.ability = abil;
                    g_extTok.tx = g_extAction.tx; g_extTok.ty = g_extAction.ty;
                    g_extTok.valid = true; g_extTokAt = GetTickCount();
                    g_extAction.ready = false;
                    logf("ext: rewrite type=%u ability=%p target=%d,%d", type, abil, g_extAction.tx, g_extAction.ty);
                    return ret;
                }
                logf("ext: drop (no ability kind=%d)", g_extAction.kind);
            }
        }
        unsigned char raw[0x40] = {0};
        if (!mc::read_bytes(ta, raw, sizeof(raw))) return ret;
        // 去重：同一 Brain 的 TA 前 0x40 字节未变 → 不重复记（GetChoice 每帧被调）。
        // 2026-12-13：去重命中时**仍要执行 force endturn**——否则原始 type=2 原样返回、被游戏当正式决策消费，
        // TC 离开等待状态（22:56 卡死根因：apply 每帧 drop 游戏自己的 move，GetChoice 却不再被调）。
        for (int i = 0; i < 8; ++i) {
            if (g_aiSeenBrain[i] == brain && memcmp(g_aiSeenTa[i], raw, sizeof(raw)) == 0) {
                if (g_aiMode == 3 && g_extConsumed) {
                    const void* o = brain_owner_of(brain);
                    int t = -1;
                    if (o) t = (int)rdv<short>(o, off::Ch_Team, -1);
                    if (o && g_extConsumedActor == o && (!g_aiModeTeam1 || t == 1)) {
                        ext_finalize_ta((unsigned char*)ta, (void*)o);
                    }
                }
                return ret;
            }
        }
        unsigned slot = g_aiSeenW++ % 8;
        g_aiSeenBrain[slot] = brain;
        memcpy(g_aiSeenTa[slot], raw, sizeof(raw));
        unsigned int type = *(unsigned int*)raw;
        const void* abil  = *(const void* const*)(raw + 0x08);
        const void* actor = *(const void* const*)(raw + 0x20);
        char aname[64] = {0};
        if (abil) {
            const void* def = rdp(abil, 0x28);
            if (def) read_string((const char*)def + 0x88, aname, sizeof(aname));
        }
        const void* owner = brain_owner_of(brain);
        char oname[64] = {0}; int team = -1;
        if (owner) {
            read_wstring((const char*)owner + off::Ch_DisplayName, oname, sizeof(oname));
            if (!oname[0]) read_string((const char*)owner + off::Ch_NameKey, oname, sizeof(oname));
            team = (int)rdv<short>(owner, off::Ch_Team, -1);
        }
        const void* b38 = rdp(brain, 0x38);
        double w[8] = {0};
        mc::read_bytes((const char*)brain + 0x50, w, sizeof(w));
        char hex[2 * 0x40 + 1] = {0};
        for (int i = 0; i < 0x40; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", raw[i]);
        char extra[1200];
        _snprintf_s(extra, sizeof(extra), _TRUNCATE,
            "\"brain\":\"%p\",\"type\":%u,\"ability\":\"%s\",\"actor\":\"%p\",\"owner\":\"%s\",\"team\":%d,"
            "\"b38\":\"%p\",\"w\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f],\"raw\":\"%s\"",
            brain, type, aname, actor, oname, team, b38,
            w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], hex);
        dump_json("aichoice", extra);
        // 2026-12-11：托管操控——dump 原决策后改写（下游拷贝的是改后的 ta）
        if (g_aiMode != 0) {
            void* owner2 = brain_owner_of(brain);
            if (g_extConsumed && owner2 && owner2 != g_extConsumedActor) { g_extConsumed = false; g_extEndQueued = false; }   // 换 actor/新回合 → 重置
            if ((!g_aiModeTeam1 || team == 1) && (!g_aiModeActor || g_aiModeActor == owner2)) {
                // 2026-12-13：本回合外部动作已消费 → 直接返回 endTurn 收尾（AI 只收尾，不决策）。
                // 否则 AI 会持续给 move（被 drop）→ 回合队列永不推进。
                if (g_extConsumed && g_extConsumedActor == owner2) {
                    ext_finalize_ta((unsigned char*)ta, owner2);
                    return ret;
                }
                unsigned int nt = 0;
                if (g_aiMode == 1) nt = 3;
                else if (g_aiMode == 3) nt = 1;
                else if (g_aiMode == 2) {
                    if (strcmp(aname, g_aiModeSkill)) nt = 3;
                }
                if (nt == 1 || nt == 3) {
                    *(unsigned int*)ta = nt;   // 必改写 ta 本体（raw 只是本地副本，改了没用）
                    *(void**)((char*)ta + 0x08) = nullptr;
                    *(int*)((char*)ta + 0x10) = 0;
                    *(int*)((char*)ta + 0x14) = 0;
                    logf("aichoice: override mode=%d type->%u (was type=%u abil=%s owner=%s)",
                         g_aiMode, nt, type, aname, oname);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("aichoice: read fault"); }
    return ret;
}

// 2026-12-11：运行时换 brain（托管）——复刻 DebugBrainTakeover(0x919170) 的调用形状：
//   attach_brain(std::string name, Entity*, const GonObject&)。Entity = Character+0x18；
//   GonObject 用 DebugBrainTakeover 传的静态地址 0x13A1E60（RVA）。成功后写 Character+0x68 = 新 brain。
static void* find_char_by_name(const char* name) {
    if (!g_tc) return nullptr;
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    const void* list   = rdp(holder, off::Holder_List);
    if (!list) return nullptr;
    uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
    const void* data = rdp(list, off::List_Data);
    if (!data || count == 0 || count > 254) return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        const void* ch = rdp(data, i * sizeof(void*));
        if (!ch) continue;
        char nm[64] = {0};
        read_wstring((const char*)ch + off::Ch_DisplayName, nm, sizeof(nm));
        if (!nm[0]) read_string((const char*)ch + off::Ch_NameKey, nm, sizeof(nm));
        if (!strcmp(nm, name)) return (void*)ch;
    }
    return nullptr;
}
static void brain_set_ch(void* ch, const char* brain_name) {
    if (!ch) { logf("brain_set: no character"); return; }
    void* entity = (void*)rdp(ch, 0x18);
    void* old_brain = (void*)rdp(ch, 0x68);
    if (!entity || !old_brain) { logf("brain_set: entity=%p old_brain=%p", entity, old_brain); return; }
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("brain_set: no base"); return; }
    size_t L = strlen(brain_name);
    if (L > 15) { logf("brain_set: name too long"); return; }
    // MSVC std::string SSO 布局：+0x00 buf[16]，+0x10 size，+0x18 capacity
    char sobj[32] = {0};
    memcpy(sobj, brain_name, L);
    *(size_t*)(sobj + 0x10) = L;
    *(size_t*)(sobj + 0x18) = 15;
    void* gon = (void*)(base + 0x1400020);   // DebugBrainTakeover 调用者 0x916DFA lea 目标（27557204；27388741 为 0x1401CA0）
    void* nb = nullptr;
    __try { nb = ((void*(__fastcall*)(void*, void*, void*))(base + 0x3ED280))(sobj, entity, gon); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("brain_set: attach_brain fault"); return; }
    if (!nb) { logf("brain_set: attach_brain returned 0"); return; }
    // 保存旧 brain（退出托管时恢复）
    {
        bool found = false;
        for (int i = 0; i < g_savedBrainN; ++i)
            if (g_savedBrainChar[i] == ch) { g_savedBrain[i] = old_brain; found = true; break; }
        if (!found && g_savedBrainN < 16) {
            g_savedBrainChar[g_savedBrainN] = ch; g_savedBrain[g_savedBrainN] = old_brain; ++g_savedBrainN;
        }
    }
    logf("brain_set: char=%p entity=%p old=%p new=%p", ch, entity, old_brain, nb);
    __try { *(void**)((char*)ch + 0x68) = nb; }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("brain_set: write fault"); return; }
    logf("brain_set: done (char+0x68 = %p)", nb);
    {   // 2026-12-11：应用两级权重偏好（global + 该猫覆盖）——解决「重建 brain 丢权重」
        char cn[64] = {0};
        if (host_name_of(ch, cn, sizeof(cn))) weight_over_apply(ch, cn);
    }
}
static void brain_set(const char* who, const char* brain_name) {
    void* ch = nullptr;
    if (who && who[0]) ch = find_char_by_name(who);
    else ch = (void*)rdp(g_tc, off::TC_CurActor);
    if (!ch) { logf("brain_set: no character '%s'", (who && who[0]) ? who : "(cur)"); return; }
    brain_set_ch(ch, brain_name);
}
// 2026-12-11：恢复 brain 后重建玩家技能面板——直接写 Character+0x68 不经过 0x13D230，
// brain+0x3DC 仍为 0，PlayerBrain::RefreshButtons(0x7988B0) 会直接 return（面板不显示）。
static void brain_refresh_ui(void* brain, void* ch) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !brain || !ch) return;
    __try {
        ((void(__fastcall*)(void*, void*))(base + 0x13D240))(brain, (char*)ch + 0xDF0);
        ((void(__fastcall*)(void*, int))(base + 0x795E40))(brain, 1);
        logf("brain_refresh_ui: brain=%p char=%p ok", brain, ch);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("brain_refresh_ui: fault"); }
}
// 2026-12-11：退出托管——把角色的 brain 恢复成换之前的（PlayerBrain），交回玩家控制。
static void brain_restore(const char* who) {
    void* ch = (who && who[0]) ? find_char_by_name(who) : (void*)rdp(g_tc, off::TC_CurActor);
    if (!ch) { logf("brain_restore: no char '%s'", (who && who[0]) ? who : "(cur)"); return; }
    void* old = nullptr;
    for (int i = 0; i < g_savedBrainN; ++i)
        if (g_savedBrainChar[i] == ch) { old = g_savedBrain[i]; break; }
    if (!old) { logf("brain_restore: no saved brain for char %p", ch); return; }
    __try { *(void**)((char*)ch + 0x68) = old; }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("brain_restore: write fault"); return; }
    logf("brain_restore: char=%p -> %p (exit takeover)", ch, old);
    saved_brain_remove(ch);
    brain_refresh_ui(old, ch);
}

// 2026-12-11 15:5x：托管中的技能面板同步（带鱼需求：托管过程中即使连续托管，面板也一直显示和更新）。
// 机制（tmp/20261211-command/ui-panel.md）：回合开始 0x10FD20 → 0x13D230 → jmp [vptr+0xE8]。
// PlayerBrain 的槽是 begin_turn(0x795E10) 会置 brain+0x3DC=1，tick 再刷新；GenericBrain 的槽是空桩
// 0x363A0 → +0x3DC 恒 0 → 面板停在旧内容（bug）。修法：hook 0x13D230，对托管 brain 用它被换下的
// PlayerBrain（saved）调 0x795E10 + 0x7988B0，面板就显示当前行动者的技能。
static void* g_13d230Orig = nullptr;
static void* saved_brain_for_char(void* ch) {
    for (int i = 0; i < g_savedBrainN; ++i)
        if (g_savedBrainChar[i] == ch) return g_savedBrain[i];
    return nullptr;
}
static void saved_brain_remove(void* ch) {
    for (int i = 0; i < g_savedBrainN; ++i)
        if (g_savedBrainChar[i] == ch) {
            g_savedBrainChar[i] = g_savedBrainChar[g_savedBrainN - 1];
            g_savedBrain[i] = g_savedBrain[g_savedBrainN - 1];
            --g_savedBrainN;
            return;
        }
}
// 2026-12-12：测试模式判定（fuzz/stress：app+0x15C0==1）——UI 面板同步与托管撤销都用这个口径。
static int app_test_mode() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return 0;
    void* app = nullptr;
    __try { app = *(void**)((uintptr_t)base + 0x1404B30); } __except (EXCEPTION_EXECUTE_HANDLER) { app = nullptr; }
    if (!app) return 0;
    return *(volatile unsigned char*)((char*)app + 0x15C0) ? 1 : 0;
}
static void ui_show_panel_for(void* old, const char* tag) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !old) return;
    // 2026-12-12：测试模式（fuzz/stress）下跳过 UI 面板——RefreshButtons(0x7988B0) 在同步模拟循环里
    // 会空指针崩（CRASH rva=0xDB0A28, 22:35:43 实测）；fuzz 是 1 帧行动，没人看面板。
    {
        void* app = nullptr;
        __try { app = *(void**)((uintptr_t)base + 0x1404B30); } __except (EXCEPTION_EXECUTE_HANDLER) { app = nullptr; }
        if (app && *(volatile unsigned char*)((char*)app + 0x15C0)) return;
    }
    __try {
        ((void(__fastcall*)(void*))(base + 0x7933A0))(old);                       // begin_turn: 清 TA / +0x3DC=1
        ((void(__fastcall*)(void*, unsigned char))(base + 0x795E40))(old, 1);     // RefreshButtons → 显示面板
        logf("ui_sync: show panel via old=%p (%s)", old, tag);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("ui_sync: fault (%s)", tag); }
}
// 2026-12-11 16:0x：回合结束前结束托管——写回 PlayerBrain，原生 end_turn 槽(0x795F20)会隐藏面板。
// 这样每回合默认以非托管进回合（原生刷 UI），托管只覆盖本回合；下一回合按 __brain_auto__ 配置再托管。
static void brain_unhost_char(void* ch) {
    void* old = saved_brain_for_char(ch);
    if (!old) return;
    __try { *(void**)((char*)ch + 0x68) = old; }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("unhost: write fault"); return; }
    saved_brain_remove(ch);
    logf("unhost: char=%p -> old=%p (endTurn, native hide)", ch, old);
}
static void ui_sync_turn(void* brain) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !brain) return;
    void* vptr = (void*)rdp(brain, 0);
    // 玩家脑（含 Debug/Mount 变体）原生 begin_turn 已经会刷面板，不碰
    // 2026-12-21：旧值 0xFBF2D8/0xFBF1B0/0xFBF088 在 27388741 已全部失效（只有 FBF2D8 曾等于旧 PlayerBrain vtable 头）；改按 RTTI 当前 vptr
    if (vptr == (void*)(base + 0xFBD168) || vptr == (void*)(base + 0xFBD040) || vptr == (void*)(base + 0xFBC888))
        return;   // PlayerBrain / DbgPlayerBrain / MountBrain（RTTI，27557204）
    void* ch = nullptr;
    __try { ch = brain_owner_of(brain); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!ch) return;
    void* old = saved_brain_for_char(ch);
    if (!old || old == brain) return;
    ui_show_panel_for(old, "turn");
}
// 2026-12-11 16:1x：托管状态机配置（带鱼：即时调整哪些猫托管、随时开始/结束托管）。
// 模式 0=关 / 1=全队（team==1 自动托管）/ 2=名单（只托管名单里的名字）。
static int g_hostMode = 0;
static char g_hostNames[16][64] = {};
static int g_hostNameN = 0;
static void* g_autoHostChar = nullptr; // 本回合行动者
static int g_autoPending = 0;          // 待托管
static int host_name_in_list(const char* name) {
    for (int i = 0; i < g_hostNameN; ++i)
        if (!strcmp(g_hostNames[i], name)) return 1;
    return 0;
}
static int host_name_of(void* ch, char* out, int cap) {
    if (!ch || !out || cap <= 0) return 0;
    out[0] = 0;
    __try {
        read_wstring((const char*)ch + off::Ch_DisplayName, out, cap);
        if (!out[0]) read_string((const char*)ch + off::Ch_NameKey, out, cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
    return out[0] ? 1 : 0;
}
static void poll_brain_auto() {
    if (g_hostMode == 0 || !g_autoPending) return;
    g_autoPending = 0;
    void* ch = g_autoHostChar;
    if (!ch) return;
    int team = (int)rdv<short>(ch, off::Ch_Team, -1);
    if (team != 1) { logf("brain_auto: skip non-player char=%p team=%d", ch, team); return; }   // 只托管我方
    if (saved_brain_for_char(ch)) { logf("brain_auto: %p already hosted", ch); return; }
    char nm[64] = {0};
    if (!host_name_of(ch, nm, sizeof(nm)) || !host_name_in_list(nm)) { logf("brain_auto: %s not in list, skip", nm); return; }
    logf("brain_auto: host %p (%s)", ch, nm);
    brain_set_ch(ch, "GenericBrain");
}
// 供 overlay 面板用的快照（游戏线程每 15 帧更新，渲染线程只读）。
struct HostSnap { char name[64]; int hp, mhp; int hosted; int inlist; };
static HostSnap g_hostSnap[32] = {};
static volatile int g_hostSnapN = 0;
static void host_snapshot() {
    int n = 0;
    if (g_tc) {
        __try {
            const void* scene  = rdp(g_tc, off::TC_Scene);
            const void* sub    = rdp(scene, off::Scene_Sub);
            const void* holder = rdp(sub, off::Sub_Holder);
            const void* list   = rdp(holder, off::Holder_List);
            if (list) {
                uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
                const void* data = rdp(list, off::List_Data);
                if (data && count > 0 && count <= 254) {
                    for (uint32_t i = 0; i < count && n < 32; ++i) {
                        void* ch = (void*)rdp(data, i * sizeof(void*));
                        if (!ch) continue;
                        int team = (int)rdv<short>(ch, off::Ch_Team, -1);
                        if (team != 1) continue;
                        HostSnap& s = g_hostSnap[n];
                        if (!host_name_of(ch, s.name, sizeof(s.name))) continue;
                        s.hp = rdv<int>(ch, off::Ch_HP, -1);
                        s.mhp = rdv<int>(ch, off::Ch_MaxHP, -1);
                        s.hosted = saved_brain_for_char(ch) ? 1 : 0;
                        s.inlist = host_name_in_list(s.name) ? 1 : 0;
                        ++n;
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
    }
    g_hostSnapN = n;
}
// overlay 面板接口（渲染线程调用；写操作走 pending，由游戏线程执行）
int host_ui_count() { return g_hostSnapN; }
int host_ui_get(int i, char* name, int cap, int* hp, int* mhp, int* hosted, int* inlist) {
    if (i < 0 || i >= g_hostSnapN || !name || cap <= 0) return 0;
    strcpy_s(name, cap, g_hostSnap[i].name);
    if (hp) *hp = g_hostSnap[i].hp;
    if (mhp) *mhp = g_hostSnap[i].mhp;
    if (hosted) *hosted = g_hostSnap[i].hosted;
    if (inlist) *inlist = g_hostSnap[i].inlist;
    return 1;
}
int host_ui_get_auto() { return g_hostMode; }
void host_ui_set_auto(int on) { g_hostMode = on ? 1 : 0; logf("host_ui: auto=%d", g_hostMode); host_save_config(); }
static char g_hostPendingName[64] = {};
static int g_hostPendingToggle = 0;
static int g_hostPendingOn = -1;
void host_ui_toggle(int i) {
    if (i < 0 || i >= g_hostSnapN) return;
    strcpy_s(g_hostPendingName, g_hostSnap[i].name);
    g_hostPendingToggle = 1;
    g_hostPendingOn = -1;
}
void host_ui_set_hosted(const char* name, int on) {
    if (!name || !name[0]) return;
    strcpy_s(g_hostPendingName, name);
    g_hostPendingToggle = 0;
    g_hostPendingOn = on ? 1 : 0;
}
void host_ui_add_name(const char* name) {
    if (!name || !name[0] || g_hostNameN >= 16 || host_name_in_list(name)) return;
    strcpy_s(g_hostNames[g_hostNameN], name);
    ++g_hostNameN;
    logf("host_ui: add name %s", name);
    host_save_config();
}
void host_ui_del_name(const char* name) {
    for (int i = 0; i < g_hostNameN; ++i) {
        if (!strcmp(g_hostNames[i], name)) {
            for (int j = i; j + 1 < g_hostNameN; ++j) strcpy_s(g_hostNames[j], g_hostNames[j + 1]);
            --g_hostNameN;
            logf("host_ui: del name %s", name);
            host_save_config();
            return;
        }
    }
}
// 2026-12-11：名单勾选（面板唯一选项）——勾上 = 加名单 + 立即托管；取消 = 移名单 + 立即取消。
void host_ui_toggle_name(const char* name) {
    if (!name || !name[0]) return;
    if (host_name_in_list(name)) {
        host_ui_del_name(name);
        host_ui_set_hosted(name, 0);
    } else {
        host_ui_add_name(name);
        host_ui_set_hosted(name, 1);
    }
}
// 2026-12-11：托管配置持久化 run\host_config.json（重启恢复）
static void host_save_config() {
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\host_config.json"), "w") != 0 || !f) return;
    fprintf(f, "{\"mode\":%d,\"names\":[", g_hostMode);
    for (int i = 0; i < g_hostNameN; ++i) fprintf(f, "%s\"%s\"", i ? "," : "", g_hostNames[i]);
    fprintf(f, "]}");
    fclose(f);
}
static void host_load_config() {
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\host_config.json"), "r") != 0 || !f) return;
    char buf[4096] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (!n) return;
    const char* pm = strstr(buf, "\"mode\"");
    if (pm) { int m = 0; if (sscanf_s(pm, "\"mode\":%d", &m) == 1) g_hostMode = m ? 1 : 0; }
    const char* pn = strstr(buf, "\"names\"");
    if (pn) {
        g_hostNameN = 0;
        const char* p = strchr(pn, '[');
        if (p) {
            ++p;
            while (*p && *p != ']' && g_hostNameN < 16) {
                while (*p && *p != '"' && *p != ']') ++p;
                if (*p != '"') break;
                ++p;
                const char* s = p;
                while (*p && *p != '"') ++p;
                size_t len = (size_t)(p - s);
                if (len > 0 && len < 64) { memcpy(g_hostNames[g_hostNameN], s, len); g_hostNames[g_hostNameN][len] = 0; ++g_hostNameN; }
                if (*p == '"') ++p;
            }
        }
    }
    logf("host: config loaded mode=%d names=%d", g_hostMode, g_hostNameN);
}
static void poll_host_pending() {   // hook_frame（游戏线程）：执行面板/命令的托管请求
    if (!g_hostPendingName[0]) return;
    char nm[64];
    strcpy_s(nm, g_hostPendingName);
    g_hostPendingName[0] = 0;
    int on = g_hostPendingOn;
    int toggle = g_hostPendingToggle;
    g_hostPendingToggle = 0;
    g_hostPendingOn = -1;
    void* ch = find_char_by_name(nm);
    if (!ch) { logf("host_ui: no char %s", nm); return; }
    if (toggle) {
        if (saved_brain_for_char(ch)) {
            if (app_test_mode()) logf("host_ui: toggle %s -> unhost deferred (test mode)", nm);
            else { brain_unhost_char(ch); logf("host_ui: toggle %s -> unhost", nm); }
        }
        else { brain_set_ch(ch, "GenericBrain"); logf("host_ui: toggle %s -> host", nm); }
    } else if (on >= 0) {
        if (on) { if (!saved_brain_for_char(ch)) brain_set_ch(ch, "GenericBrain"); }
        else if (app_test_mode()) {
            // 2026-12-12 23:1x 带鱼：只在 fuzz/stress 测试下等下一轮撤，常规状态立即撤。
            // 原因：测试模式下回合由同步模拟驱动，非当前行动者立即写回 brain 会让游戏状态不一致
            // （23:13:29 逐一关托管 → ui_sync orig fault → CRASH rva=0x101）。常规战斗里立即撤是安全的。
            logf("host_ui: set %s -> 0 (defer unhost to end_turn, test mode)", nm);
            return;
        } else {
            brain_unhost_char(ch);
        }
        logf("host_ui: set %s -> %d", nm, on);
    }
}
static void __fastcall hook_13d230(void* brain, int flags) {
    if (g_13d230Orig) {
        __try { ((void(__fastcall*)(void*, int))g_13d230Orig)(brain, flags); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("ui_sync: orig fault"); return; }
    }
    if (g_hostMode) {
        void* ch = nullptr;
        __try { ch = brain_owner_of(brain); } __except (EXCEPTION_EXECUTE_HANDLER) { ch = nullptr; }
        if (ch && ch != g_autoHostChar) { g_autoHostChar = ch; g_autoPending = 1; logf("brain_auto: turn actor %p", ch); }
    }
    {   // 2026-12-11：阶段机——回合开始应用焦点 + 权重覆盖
        void* ch2 = nullptr;
        __try { ch2 = brain_owner_of(brain); } __except (EXCEPTION_EXECUTE_HANDLER) { ch2 = nullptr; }
        if (ch2) { __try { stage_apply_at_turn(ch2); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    }
    ui_sync_turn(brain);
}
// 2026-12-11：目标级评分偏置（hook 0x8C1D40，单受影响单位计分，返回 double）。
// 逆向结论（getchoice-score.md）：rec+0=目标 Character*；double 是次键，加分只能「倾向」不能「必选」。
struct FocusEntry { void* target; double bonus; };
static FocusEntry g_focusMap[16] = {};
static int g_focusMapN = 0;
static void focus_map_clear() { g_focusMapN = 0; }
static void focus_map_set(void* tgt, double bonus) {
    if (!tgt) return;
    for (int i = 0; i < g_focusMapN; ++i)
        if (g_focusMap[i].target == tgt) { g_focusMap[i].bonus = bonus; return; }
    if (g_focusMapN < 16) {
        g_focusMap[g_focusMapN].target = tgt;
        g_focusMap[g_focusMapN].bonus = bonus;
        ++g_focusMapN;
    }
}
// 2026-12-12：consoleObj 探测。静态结论：DebugConsole vtable = RVA 0x116B278；
// 唯一创建点 0xA55E20（app 初始化），push 进 app 的 vector（候选 +0x98/+0x170/+0x368）。
// 目标：拿到 consoleObj 后 dll 直调 ExecuteCommand(0xA37A90)，摆脱 keybd_event。
static void* g_debugConsole = nullptr;
static void* g_appFromSysReg = nullptr;
// 2026-12-12：通过 0x98C920（系统对象注册）捕获 DebugConsole（vtable RVA 0x116B278）。
// 0x98C920(rcx=App, rdx=obj)：app 初始化时注册 console；dll 注入晚于构造时抓不到，但任何后续
// 系统注册调用都会把 App 指针（rcx=self）带给我们，可用来遍历 console 所在 vector。
static void* g_sysRegOrig = nullptr;
static void __fastcall hook_sys_register(void* self, void* obj, void* a3) {
    if (self && !g_appFromSysReg) g_appFromSysReg = self;
    if (obj) {
        __try {
            uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
            if ((uintptr_t)*(void**)obj == base + 0x1169458) {
                if (!g_debugConsole) logf("consolept: CAPTURED console=%p", obj);
                g_debugConsole = obj;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_sysRegOrig) ((void(__fastcall*)(void*, void*, void*))g_sysRegOrig)(self, obj, a3);
}
// 2026-12-12：兜底扫描——按 DebugConsole vtable 在堆里找 console 对象（一次性，约数秒）。
// 2026-12-12：轮次收尾（0x37F6B0，第二轮入口调一次）——置 flag，命令泵里重发上一条 fuzz_test（官方重开一场）。
static void* g_roundEndOrig = nullptr;
static volatile int g_testRoundDone = 0;
static volatile int g_restartDelay = 0;
static char g_lastFuzz[260] = {0};
static void* g_loadAct = nullptr;
static void* g_loadCtx = nullptr;
static char g_loadLevel[260] = {0};
static volatile int g_reloadArmed = 0;
static volatile int g_reloadPending = 0;
static char g_wantLevel[260] = {0};   // 2026-12-14：fuzz 每轮指定关卡（__set_level__；空 = 随机池）
static int g_wantLogN = 0;

// 2026-12-12：后台扫描 console（避免首次 __exec__ 在游戏线程卡 ~10 秒）。
static void* scan_for_console();
static volatile int g_scanRunning = 0;
static DWORD WINAPI scan_console_thread(LPVOID) {
    logf("consolept: bg scan start");
    void* c = scan_for_console();
    if (c) { g_debugConsole = c; logf("consolept: bg scan found %p", c); }
    else logf("consolept: bg scan failed");
    g_scanRunning = 0;
    return 0;
}

static void* scan_for_console() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    uintptr_t want = base + 0x1169458;
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t addr = 0;
    void* found = nullptr;
    while (VirtualQuery((void*)addr, &mbi, sizeof(mbi))) {
        uintptr_t b = (uintptr_t)mbi.BaseAddress;
        size_t sz = mbi.RegionSize;
        if (!sz) break;
        addr = b + sz;
        if (mbi.State != MEM_COMMIT || mbi.Type == MEM_IMAGE) continue;
        DWORD prot = mbi.Protect & 0xFF;
        if (prot != PAGE_READWRITE && prot != PAGE_EXECUTE_READWRITE) continue;
        __try {
            uint8_t* p = (uint8_t*)b;
            for (size_t off = 0; off + 8 <= sz; off += 8) {
                if (*(uintptr_t*)(p + off) == want) {
                    void* cand = (void*)(p + off);
                    __try {
                        void* vb = *(void**)((char*)cand + 0xA8);
                        void* ve = *(void**)((char*)cand + 0xB0);
                        ptrdiff_t nb = (char*)ve - (char*)vb;
                        if (vb && ve && ve > vb && nb > 0 && nb < 0x8000 && nb % 0x78 == 0) {
                            found = cand; break;
                        }
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (found) break;
    }
    return found;
}

// 2026-12-12：hook ExecuteCommand(0xA37A90) 观察实际进入的命令行（也用于验证 __exec__ 通道）。
static void* g_execCmdOrig = nullptr;
static void __fastcall hook_exec_cmd(void* con, void* line, void* a3) {
    __try {
        size_t len = *(size_t*)((char*)line + 0x10);
        const char* s = (len > 15) ? *(const char**)((char*)line) : (const char*)line;
        logf("execcmd: con=%p len=%llu '%s'", con, (unsigned long long)len, s ? s : "(null)");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("execcmd: read fault"); }
    if (g_execCmdOrig) ((void(__fastcall*)(void*, void*, void*))g_execCmdOrig)(con, line, a3);
}

// 2026-12-12：用捕获的 console 直调 ExecuteCommand(0xA37A90)——不按键、不抢前台。
// C2712：__try 函数内不能有 std::string 局部，拆成「构造」+「受保护调用」两个函数。
static bool call_exec_guarded(void* con, void* line) {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    __try {
        ((void(__fastcall*)(void*, void*))(base + 0xA35B40))(con, line);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// 2026-12-15：尚未抓到 console 时不再等 2 秒就丢命令——入队，等后台扫描找到后由游戏线程（hook_frame）补执行。
static char g_execQ[8][300];
static int g_execQN = 0;
static void exec_flush_pending() {
    if (!g_debugConsole || g_execQN <= 0) return;
    int n = g_execQN;
    for (int i = 0; i < n; ++i) {
        const char* s = g_execQ[i];
        if (strncmp(s, "fuzz_test", 9) == 0) { strcpy_s(g_lastFuzz, s); g_testRoundDone = 0; }
        std::string line(s);
        bool ok = call_exec_guarded(g_debugConsole, &line);
        logf(ok ? "exec: sent(queued) '%s'" : "exec: fault(queued) '%s'", s);
    }
    g_execQN = 0;
}
static void exec_console_line(const char* s) {
    if (!s) s = "";
    if (!g_debugConsole) {
        if (!g_scanRunning) { g_scanRunning = 1; CreateThread(nullptr, 0, scan_console_thread, nullptr, 0, nullptr); }
        if (g_execQN < 8) {
            strncpy_s(g_execQ[g_execQN], s, _TRUNCATE);
            ++g_execQN;
            logf("exec: queued '%s' (console scan in progress)", s);
        } else {
            logf("exec: queue full, dropped '%s'", s);
        }
        return;
    }
    if (strncmp(s, "fuzz_test", 9) == 0) { strcpy_s(g_lastFuzz, s); g_testRoundDone = 0; }
    std::string line(s);
    bool ok = call_exec_guarded(g_debugConsole, &line);
    logf(ok ? "exec: sent '%s'" : "exec: fault '%s'", s);
}

static void console_probe() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    __try {
        logf("consolept: captured=%p appFromSysReg=%p", g_debugConsole, g_appFromSysReg);
        if (g_debugConsole) { logf("consolept: use captured %p", g_debugConsole); return; }
        if (g_appFromSysReg) {
            void* app = g_appFromSysReg;
            int count = *(int*)((char*)app + 0x94);
            void** items = *(void***)((char*)app + 0x98);
            logf("consolept: app=%p vec count=%d items=%p", app, count, items);
        }
        DWORD t0 = GetTickCount();
        void* c = scan_for_console();
        logf("consolept: scan found=%p in %lu ms", c, (unsigned long)(GetTickCount() - t0));
        if (c) g_debugConsole = c;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("consolept: fault"); }
}

static void* g_focusTarget = nullptr;   // 单焦点兼容（__focus_ptr__）
static double g_focusBonus = 0.0;
static int g_focusLogN = 0;

// 2026-12-12：fuzz/stress 测试模式收尾崩溃修复。
// 崩溃：0x3728F0 遍历 [this+0xE0]..[this+0xE8] 的同步队列，元素 0x10 字节 (Unit*, param)，
//      unit==NULL 时未判空 → NULL+0x88 AV（真机：0xC0000005 rva=0x372953 av_addr=0x88）。
// 修法：入口把空 unit 原地替换成零缓冲 dummy（dummy+0x88 读 0 → 原函数走 test rdx,rdx / je 跳过）。
static void* g_testSweepOrig = nullptr;
static int g_sweepLogN = 0;
static char g_sweepDummy[0x1000] = {};
static void __fastcall hook_test_sweep(void* self, void* a2) {
    if (self) {
        __try {
            char* b = *(char**)((char*)self + 0xE0);
            char* e = *(char**)((char*)self + 0xE8);
            if (b && e && b < e) {
                size_t n = (size_t)(e - b);
                if (n % 0x10 == 0 && n <= 0x10000) {
                    int fixed = 0;
                    for (char* r = b; r < e; r += 0x10) {
                        if (!*(void**)r) { *(void**)r = g_sweepDummy; ++fixed; }
                    }
                    if (fixed && g_sweepLogN < 8) { logf("testsweep: fixed %d null units", fixed); g_sweepLogN++; }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (g_sweepLogN < 8) { logf("testsweep: guard fault"); g_sweepLogN++; }
        }
    }
    if (g_testSweepOrig) {
        __try { ((void(__fastcall*)(void*, void*))g_testSweepOrig)(self, a2); }
        __except (EXCEPTION_EXECUTE_HANDLER) { if (g_sweepLogN < 8) { logf("testsweep: orig fault"); g_sweepLogN++; } }
    }
}
// 2026-12-12：fuzz 轮次限制实验（已撤，勿再启用）。
// 曾 hook 0x37DEB0 在第二轮直接 ret，真机结果：外层继续执行到无效状态（0x98CAA0 引用计数悬空 /
// 0x37DCA8），挡后 0.1s 必崩。保持注释以记教训。
// 2026-12-12：GetChoice 外层（0x13D3D0）入口——确认 fuzz 下我方 brain 类型 + 就地换脑（解决抢跑）。
// ai-recon：GetChoice 每帧轮询，dll 托管是「begin_turn 记 pending → 渲染帧才换」，旧 brain 早已算好 → 抢跑。
// 这里在 GetChoice 入口（team==1 且 brain 不是我们设的）就地 brain_set_ch，缓存 char→brain 防每帧重复 attach。
static void* g_gcOuterOrig = nullptr;
static int g_gcOuterLogN = 0;
static void* g_gcOuterChar[64] = {};
static void* g_gcOuterBrain[64] = {};
static int g_gcSwapCount[64] = {};
static int g_gcOuterN = 0;
static void* __fastcall hook_getchoice_outer(void* brain, void* ta) {
    if (g_hostMode && brain) {
        void* ch = nullptr;
        __try { ch = brain_owner_of(brain); } __except (EXCEPTION_EXECUTE_HANDLER) { ch = nullptr; }
        if (ch) {
            int team = -1;
            __try { team = (int)rdv<short>(ch, off::Ch_Team, -1); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (team == 1) {
                // 2026-12-12：只给「托管名单里的真玩家猫」换脑——召唤物（乌鸦/跳蚤）换脑后 unhost 会恢复出
                // 空函数指针（CRASH rva=0），且它们每帧 GetChoice 会造成无限换脑卡死。名单外的单位不碰。
                char nm[64] = {0};
                __try { host_name_of(ch, nm, sizeof(nm)); } __except (EXCEPTION_EXECUTE_HANDLER) { nm[0] = 0; }
                if (nm[0] && host_name_in_list(nm)) {
                    if (g_gcOuterLogN < 8) {
                        logf("gc2: brain=%p vt=%p owner=%p name=%s", brain, ((void**)brain) ? *(void**)brain : nullptr, ch, nm);
                        g_gcOuterLogN++;
                    }
                    void* cur = nullptr;
                    __try { cur = (void*)rdp(ch, 0x68); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    int idx = -1;
                    for (int i = 0; i < g_gcOuterN; ++i) if (g_gcOuterChar[i] == ch) { idx = i; break; }
                    if (idx < 0 && g_gcOuterN < 64) { idx = g_gcOuterN++; g_gcOuterChar[idx] = ch; g_gcSwapCount[idx] = 0; }
                    bool ours = (idx >= 0 && g_gcOuterBrain[idx] == cur);
                    if (!ours && cur && idx >= 0 && g_gcSwapCount[idx] < 3) {
                        brain_set_ch(ch, "GenericBrain");
                        void* nb = nullptr;
                        __try { nb = (void*)rdp(ch, 0x68); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                        g_gcOuterBrain[idx] = nb;
                        ++g_gcSwapCount[idx];
                        if (g_gcOuterLogN < 16) { logf("gc2: swapped %s %p -> %p (n=%d)", nm, cur, nb, g_gcSwapCount[idx]); g_gcOuterLogN++; }
                    } else if (!ours && cur && idx >= 0 && g_gcSwapCount[idx] == 3) {
                        ++g_gcSwapCount[idx];
                        if (g_gcOuterLogN < 20) { logf("gc2: give up on %s (redrawn brain)", nm); g_gcOuterLogN++; }
                    }
                }
            }
        }
    }
    if (g_gcOuterOrig) return ((void*(__fastcall*)(void*, void*))g_gcOuterOrig)(brain, ta);
    return nullptr;
}
// 2026-12-12：轮次收尾（0x37F6B0）——置 reload flag，命令泵里调 0x8B7450 重新加载（不是重发 fuzz_test）。
// 2026-12-13：这里也是**一小局的边界**——写 `fuzzround`（round + 关卡），cutter --mode fuzz 按它切场。
static void __fastcall hook_round_end(void* self, void* a2) {
    if (g_lastFuzz[0]) {
        int round = -1;
        int mode = -99;
        __try { round = *(int*)((char*)self + 0x70); mode = *(int*)((char*)self + 0x74); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (g_testRoundDone < 8) { logf("roundend: fuzz round done n=%d mode=%d, reload pending", round, mode); }
        holder_stat("roundend");
        {
            char rbuf[320];
            _snprintf_s(rbuf, sizeof(rbuf), _TRUNCATE, "\"round\":%d,\"fuzz\":\"%s\"", round, g_lastFuzz);
            dump_json("fuzzround", rbuf);
        }
        g_testRoundDone = 1;
        g_restartDelay = 0;
        // 2026-12-12 观测期：暂不重载，先数 0x36F760 每轮调用次数（loop-recon §7.5 决策树）
        // g_reloadPending = 1;
    }
    if (g_roundEndOrig) {
        __try { ((void(__fastcall*)(void*, void*))g_roundEndOrig)(self, a2); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("roundend: orig fault"); }
    }
}
// 2026-12-12：每轮重载（loop-recon §6）。0x387900 每轮被 0x37DEB0 调，参数 (rcx=activity, rdx=ctx, r8=&levelStr)
// 正是 0x8B7450 所需；0x8B7450 内部才调 0x36F760 加载+跑。重发 fuzz_test 只走 0x37D4E0 setup、不经过加载器，
// 所以第二轮起我方单位空。修法：hook 0x387900 保存参数，轮次收尾后由命令泵调 0x8B7450 重新加载。
// 2026-12-12：每轮重载（已确认多余，2026-12-12 21:50 观测：游戏自己的轮次循环每轮都调 0x36F760 装场，
// 带玩家队伍；我们的重载叠出双倍单位）。保留代码以备将来，但不再安装 hook、不再调用。
static void write_string_any(void* obj, uintptr_t off, const char* s);   // 定义在后面（5206 行附近）
static void* g_387900Orig = nullptr;
static void __fastcall hook_387900(void* act, void* ctx, void* levelStr, void* a4) {
    if (levelStr) {
        __try {
            size_t len = *(size_t*)((char*)levelStr + 0x10);
            const char* s = (len > 15) ? *(const char**)(levelStr) : (const char*)levelStr;
            if (s && len < 200) { strncpy_s(g_loadLevel, s, _TRUNCATE); g_loadAct = act; g_loadCtx = ctx; g_reloadArmed = 1; }
            // 2026-12-14：fuzz 每轮指定关卡（测试模式才生效）；write_string_any 负责 SSO/堆，不改对象析构。
            if (g_wantLevel[0] && app_test_mode()) {
                write_string_any(levelStr, 0, g_wantLevel);
                if (g_wantLogN < 16) { logf("setlevel: round -> '%s'", g_wantLevel); g_wantLogN++; }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_387900Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_387900Orig)(act, ctx, levelStr, a4);
}
static void call_8b7450_guarded(void* act, void* ctx, void* level) {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    __try { ((void*(__fastcall*)(void*, void*, void*))(base + 0x8B5180))(act, ctx, level); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("reload: 0x8B7450 fault"); }
}
// 2026-12-14：fuzz 加速（批推进）。0x375CB0 每游戏帧推进 1 帧；测试模式下循环 orig N 次 = N 倍速。
// 结束/暂停判定：+0x1BA != 0（场结束）、+0x1B9 == 0（暂停）、帧号 > 预算 → 立即 break，别在已结束状态上重放。
static void* g_375cb0Orig = nullptr;
static int g_batchN = 1;
static int g_batchLogN = 0;
static int g_slowN = 1;    // 2026-12-14：减速——每 N 次调用只推进 1 帧（验证 0x375CB0 是否活动帧驱动）
static int g_slowC = 0;
static void __fastcall hook_375cb0(void* self) {
    if (self && g_slowN > 1 && app_test_mode() && g_375cb0Orig) {
        if ((++g_slowC % g_slowN) != 0) return;   // 跳过这次推进（下一次还会被调）
        ((void(__fastcall*)(void*))g_375cb0Orig)(self);
        return;
    }
    if (self && g_batchN > 1 && app_test_mode() && g_375cb0Orig) {
        for (int i = 0; i < g_batchN; ++i) {
            ((void(__fastcall*)(void*))g_375cb0Orig)(self);
            __try {
                int cur = *(int*)((char*)self + 0x1A4);
                int bud = *(int*)((char*)self + 0x1A0);
                unsigned char fEnd = *(unsigned char*)((char*)self + 0x1BA);
                unsigned char fPause = *(unsigned char*)((char*)self + 0x1B9);
                if (g_batchLogN < 10) { logf("batch: i=%d cur=%d bud=%d fEnd=%d fPause=%d", i + 1, cur, bud, (int)fEnd, (int)fPause); g_batchLogN++; }
                if (cur > bud || fEnd) break;   // 2026-12-14：先只认「帧号追上预算 / 结束位」；fPause 在 fuzz 下可能恒 0，不拿它当 break
            } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        }
        return;
    }
    if (g_375cb0Orig) ((void(__fastcall*)(void*))g_375cb0Orig)(self);
}
// 2026-12-12 观测：0x36F760 装场的名单来源。0x36F760 内调 0x378BB0 取系统对象（单例），
// 名单在 [obj+0x668..0x670]（vector<string>，元素 0x20）。用户假设：每局继承上一局状态，死猫不再进入 → 递减。
static void* g_sysObj = nullptr;
static void* g_378bb0Orig = nullptr;
static int g_378bb0LogN = 0;
static int roster_count_of(void* sys) {
    if (!sys) return -1;
    void* b = nullptr; void* e = nullptr;
    __try { b = *(void**)((char*)sys + 0x668); e = *(void**)((char*)sys + 0x670); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!b || !e || (char*)e <= (char*)b) return 0;
    return (int)((char*)e - (char*)b) / 0x20;
}
static void* __fastcall hook_378bb0(void* a1, void* a2) {
    void* ret = nullptr;
    if (g_378bb0Orig) ret = ((void*(__fastcall*)(void*, void*))g_378bb0Orig)(a1, a2);
    if (ret) {
        g_sysObj = ret;
        if (g_378bb0LogN < 40) { logf("observe378: ret=%p roster=%d", ret, roster_count_of(ret)); g_378bb0LogN++; }
    }
    return ret;
}
// 2026-12-12：holder 快照/恢复（统一初始化）。holder+0x1F90 = 24B 引用计数数组对象
// {refcount@0, cap@8, count@0xC, data@0x10}，元素 Character*。首轮快照整个 list，之后每轮装场前恢复，
// 让 fuzz 每轮回到「进战斗那一刻」的单位集合（配合 0x37C830 不销毁，快照指针仍有效）。
static void* g_holderArr = nullptr;
static void* g_listSnapChars[128] = {};
static int g_listSnapN = 0;
static int g_listRestoreN = 0;
static void* holder_arr_obj() {
    if (!g_tc) return nullptr;
    const void* scene  = rdp(g_tc, off::TC_Scene);
    const void* sub    = rdp(scene, off::Scene_Sub);
    const void* holder = rdp(sub, off::Sub_Holder);
    if (!holder) return nullptr;
    return (void*)rdp(holder, 0x1F90);
}
static void take_holder_snapshot() {
    void* arr = holder_arr_obj();
    if (!arr) return;
    void* data = nullptr; int count = 0;
    __try { data = *(void**)((char*)arr + 0x10); count = *(int*)((char*)arr + 0xC); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!data || count <= 0 || count > 128) return;
    g_holderArr = arr;
    g_listSnapN = count;
    for (int i = 0; i < count; ++i) g_listSnapChars[i] = ((void**)data)[i];
    logf("holder: snapshot n=%d arr=%p", count, arr);
}
static void restore_holder_snapshot() {
    if (!g_holderArr || g_listSnapN <= 0) return;
    if (g_listRestoreN >= 8) return;   // 限日志
    void** data = nullptr; int cap = 0, count = 0;
    __try {
        data = *(void***)((char*)g_holderArr + 0x10);
        cap = *(int*)((char*)g_holderArr + 8);
        count = *(int*)((char*)g_holderArr + 0xC);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (g_listRestoreN < 4) {
        char hex[2 * 0x20 + 1] = {0};
        __try { for (int i = 0; i < 0x20; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", ((unsigned char*)g_holderArr)[i]); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        logf("holder: arr=%s", hex);
    }
    if (!data || cap < g_listSnapN) { if (g_listRestoreN++ < 8) logf("holder: restore skip (cap=%d count=%d need=%d)", cap, count, g_listSnapN); return; }
    for (int i = 0; i < g_listSnapN; ++i) data[i] = g_listSnapChars[i];
    *(int*)((char*)g_holderArr + 0xC) = g_listSnapN;
    if (g_listRestoreN++ < 8) logf("holder: restore n=%d (was %d)", g_listSnapN, count);
}

// 2026-12-13 00:3x：装场队列观测（回答 holder-breakthrough 的三个未闭合项，只读）。
// ① 0x3D3C60（场景数据包反序列化 → 填 sys+0x5E0/0x610 队列）在 fuzz 每轮被调几次；
// ② 0x371D30（队列消费者 → 工厂造猫）每轮被调几次；
// ③ 数据包里的 0x18 记录长什么样（catid/HP/mode 候选）。
static void* g_3d3c60Orig = nullptr;
static int g_fillN = 0;
static void __fastcall hook_3d3c60(void* a1, void* a2, void* a3, void* a4) {
    ++g_fillN;
    if (g_fillN <= 16) {
        int cnt = -1;
        void* data = nullptr;
        __try {
            cnt = *(int*)((char*)a1 + 0x5DC);
            data = *(void**)((char*)a1 + 0x5E0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        char hex[256] = {0};
        if (data && cnt > 0 && cnt < 16) {
            __try {
                for (int i = 0; i < cnt && i < 4; ++i) {
                    unsigned long long* r = (unsigned long long*)((char*)data + i * 0x18);
                    char one[80];
                    _snprintf_s(one, sizeof(one), _TRUNCATE, "[%d]%llx/%llx/%llx ", i, r[0], r[1], r[2]);
                    strcat_s(hex, sizeof(hex), one);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        logf("fill3d: #%d mgr=%p count=%d %s", g_fillN, a1, cnt, hex);
    }
    if (g_3d3c60Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_3d3c60Orig)(a1, a2, a3, a4);
}
// 2026-12-13 00:4x：0x371090（装场单位创建，调工厂 0x37A870）——它遍历 [cmd+0x38]→+0xA8 的 vector（元素 0x28），
// 这才是「每轮装场读的单位配置表」。dump 每轮元素数/内容，看掉猫时是否减少。
// 2026-12-13 01:0x：真正的「队伍名单」= sys+0x644(count) / sys+0x648(data, 8 字节 id)，
// 0x371090 在 0x371AAB 遍历它（sys = 0x378BB0(cmd)，0x3715A8 处 rcx=r12=cmd）。
static void* sys_of_cmd(void* cmd) {
    uintptr_t base = (uintptr_t)(hc_game_base());
    if (!base || !cmd) return nullptr;
    void* sys = nullptr;
    __try { sys = ((void*(__fastcall*)(void*))(base + 0x376340))(cmd); } __except (EXCEPTION_EXECUTE_HANDLER) { sys = nullptr; }
    return sys;
}
static void dump_roster_ids(const char* tag, void* cmd) {
    void* sys = sys_of_cmd(cmd);
    if (!sys) { logf("%s: no sys", tag); return; }
    uintptr_t base = (uintptr_t)(hc_game_base());
    // 2026-12-13：注册对象列表 = sys+0x5BC(count)/0x5C0(data, 8 字节 id)；
    // 对象 +0x7AC 非 0 → 0x371846 整只跳过（agent-2 静态结论）。
    int cnt = -1;
    unsigned long long* data = nullptr;
    __try {
        cnt = *(int*)((char*)sys + 0x5BC);
        data = *(unsigned long long**)((char*)sys + 0x5C0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    char buf[1400] = {0};
    if (base && data && cnt > 0 && cnt < 64) {
        for (int i = 0; i < cnt && i < 12; ++i) {
            unsigned long long id = data[i];
            void* obj = nullptr;
            void* tbl = nullptr;
            __try { tbl = *(void**)((char*)sys + 0x598); } __except (EXCEPTION_EXECUTE_HANDLER) { tbl = nullptr; }
            __try { obj = ((void*(__fastcall*)(void*, unsigned long long))(base + 0xDC0E0))(tbl, id); }
            __except (EXCEPTION_EXECUTE_HANDLER) { obj = nullptr; }
            int f7ac = -1, f7b0 = -1;
            if (obj) {
                __try {
                    f7ac = (int)*(unsigned char*)((char*)obj + 0x7AC);
                    f7b0 = *(int*)((char*)obj + 0x7B0);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            char one[64];
            _snprintf_s(one, sizeof(one), _TRUNCATE, "%llx(7ac%d,7b0%d) ", id, f7ac, f7b0);
            strcat_s(buf, sizeof(buf), one);
        }
    }
    logf("%s: sys=%p cnt=%d [%s]", tag, sys, cnt, buf);
}

// 2026-12-13 01:0x：每轮满编实验——装场入口把注册对象的 +0x7AC 清 0（0x371846 读它，非 0 就整只跳过）。
// 用游戏自己的 0xDC110 取对象、0x371090 自己的工厂造猫，不是伪造对象。
static int g_resetUnits = 1;   // 2026-12-13：默认开（测试模式下每轮清 7AC+7B0 配额）；__reset_units__ 可关
static int g_resetInj = 1;     // 2026-12-13：默认开（测试模式下每轮清伤残 +0x728）；__cat_reset_inj__ 可关

// 2026-12-13：只在测试模式（fuzz/stress，app+0x15C0==1）下清状态，正常游戏不受影响。
static bool cmd_test_mode(void* cmd) {
    void* ctx = nullptr;
    void* app = nullptr;
    __try {
        ctx = *(void**)((char*)cmd + 0x18);
        app = ctx ? *(void**)((char*)ctx + 8) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!app) return false;
    __try { return *(int*)((char*)app + 0x15C0) == 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static int clear_unit_flags(void* cmd) {
    void* sys = sys_of_cmd(cmd);
    uintptr_t base = (uintptr_t)(hc_game_base());
    if (!sys || !base) return 0;
    int cnt = 0;
    unsigned long long* data = nullptr;
    void* tbl = nullptr;
    __try {
        cnt = *(int*)((char*)sys + 0x5BC);
        data = *(unsigned long long**)((char*)sys + 0x5C0);
        tbl = *(void**)((char*)sys + 0x598);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (!data) return 0;
    int cleared = 0;
    for (int i = 0; i < cnt && i < 64; ++i) {
        void* obj = nullptr;
        __try { obj = ((void*(__fastcall*)(void*, unsigned long long))(base + 0xDC0E0))(tbl, data[i]); }
        __except (EXCEPTION_EXECUTE_HANDLER) { obj = nullptr; }
        if (obj) {
            __try {
                if (*(unsigned char*)((char*)obj + 0x7AC)) {
                    *(unsigned char*)((char*)obj + 0x7AC) = 0;
                    ++cleared;
                }
                // 2026-12-13：+0x7B0 是每轮递减的「可造次数」配额（0x371AF5 读它，<=0 只递减不造）。
                // 只清 7AC 不够——配额耗尽照样不造（真机：掉到 1 只时 7b0=0）。
                if (*(int*)((char*)obj + 0x7B0) < 100) {
                    *(int*)((char*)obj + 0x7B0) = 999;
                    ++cleared;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    return cleared;
}

// 2026-12-13 01:2x：猫的持久状态（CatData base/growth/inj/stats）——带鱼观察「倒地→伤残→属性永久降」。
// 伤残字段 = CatData+0x728（7×i32），与掉猫标记 +0x7AC 在同一对象（sys+0x598 表的 4 个 id）。
static int cat_state_walk(void* sys, int do_reset_inj, int verbose) {
    uintptr_t base = (uintptr_t)(hc_game_base());
    if (!sys || !base) return 0;
    int cnt = 0;
    unsigned long long* data = nullptr;
    void* tbl = nullptr;
    __try {
        cnt = *(int*)((char*)sys + 0x5BC);
        data = *(unsigned long long**)((char*)sys + 0x5C0);
        tbl = *(void**)((char*)sys + 0x598);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (!data) return 0;
    int nDone = 0;
    for (int i = 0; i < cnt && i < 16; ++i) {
        void* obj = nullptr;
        __try { obj = ((void*(__fastcall*)(void*, unsigned long long))(base + 0xDC0E0))(tbl, data[i]); }
        __except (EXCEPTION_EXECUTE_HANDLER) { obj = nullptr; }
        if (!obj) continue;
        mc::CatInfo ci;
        __try { mc::read_cat(obj, ci); } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        char inj[96] = {0}, bs[96] = {0}, st[96] = {0};
        for (int j = 0; j < 7; ++j) {
            char one[16];
            _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%d", j ? "," : "", ci.inj[j]);
            strcat_s(inj, sizeof(inj), one);
            _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%d", j ? "," : "", ci.base[j]);
            strcat_s(bs, sizeof(bs), one);
            _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%d", j ? "," : "", ci.stats[j]);
            strcat_s(st, sizeof(st), one);
        }
        if (do_reset_inj) {
            __try {
                for (int j = 0; j < 7; ++j) *(int*)((char*)obj + 0x728 + j * 4) = 0;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        int f7ac = 0, f7b0 = 0;
        __try {
            f7ac = (int)*(unsigned char*)((char*)obj + 0x7AC);
            f7b0 = *(int*)((char*)obj + 0x7B0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (verbose) {
            logf("cat_state%s: id=%llx name=%s 7ac=%d 7b0=%d lvl=%d base=[%s] inj=[%s] stats=[%s]",
                 do_reset_inj ? "_reset" : "", data[i], ci.name, f7ac, f7b0, ci.level, bs, inj, st);
        }
        ++nDone;
    }
    return nDone;
}

static void* g_371090Orig = nullptr;
static int g_unitsN = 0;
static void __fastcall hook_371090(void* a1, void* a2, void* a3, void* a4) {
    int n = ++g_unitsN;
    // 2026-12-13：不做 app+0x15C0 测试模式门控（fuzz 跑起来后该值不是稳定 1，导致清理没执行）。
    // 这个 dll 只在测试台启动时注入，开关默认开、命令可关即可。
    if (g_resetUnits || g_resetInj) {
        void* sys = sys_of_cmd(a1);
        if (g_resetInj) cat_state_walk(sys, 1, 0);   // 静默清伤残（+0x728）
        if (g_resetUnits) {
            int c = clear_unit_flags(a1);           // 清 7AC + 7B0 配额
            if (c) {
                dump_roster_ids("roster_reset", a1);   // 只在真清到东西时打
                logf("reset_units: cleared %d (round %d)", c, n);
            }
        }
    } else if (n <= 10) {
        dump_roster_ids("roster_in", a1);
    }
    if (n <= 20) {
        void* obj = nullptr;
        char* b = nullptr;
        char* e = nullptr;
        __try {
            obj = *(void**)((char*)a1 + 0x38);
            if (obj) {
                b = *(char**)((char*)obj + 0xA8);
                e = *(char**)((char*)obj + 0xB0);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        int cnt = (b && e && e > b) ? (int)((e - b) / 0x28) : -1;
        char hex[512] = {0};
        char hx[1024] = {0};
        if (b && cnt > 0 && cnt < 64) {
            for (int i = 0; i < cnt && i < 8; ++i) {
                char* el = b + i * 0x28;
                int w4 = -1, b8 = -1, b9 = -1;
                __try {
                    w4 = (int)*(unsigned short*)(el + 4);
                    b8 = (int)*(unsigned char*)(el + 8);
                    b9 = (int)*(unsigned char*)(el + 9);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                char one[64];
                _snprintf_s(one, sizeof(one), _TRUNCATE, "[%d w4=%d b8=%d b9=%d]", i, w4, b8, b9);
                strcat_s(hex, sizeof(hex), one);
            }
            // 2026-12-13：前 4 个元素的完整 0x28 hex（找类型 id/名字字段/玩家标记）
            for (int i = 0; i < 4 && i < cnt; ++i) {
                char* el = b + i * 0x28;
                __try {
                    for (int j = 0; j < 0x28; ++j) {
                        char two[4];
                        _snprintf_s(two, sizeof(two), _TRUNCATE, "%02x", (unsigned char)el[j]);
                        strcat_s(hx, sizeof(hx), two);
                    }
                    strcat_s(hx, sizeof(hx), " | ");
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        }
        logf("units371090: #%d cmd=%p obj=%p cnt=%d %s", n, a1, obj, cnt, hex);
        if (hx[0]) logf("units371090: #%d elhex=%s", n, hx);
        // 2026-12-13：全部元素概要 w0/w2/type + +0x8 的 8 字节（找名字字段 = 玩家猫）
        if (b && cnt > 0 && cnt < 64) {
            char all[3072] = {0};
            for (int i = 0; i < cnt && i < 40; ++i) {
                char* el = b + i * 0x28;
                int w0 = 0, w2 = 0, w4 = 0;
                long long ref = 0;
                __try {
                    w0 = (int)*(unsigned short*)el;
                    w2 = (int)*(unsigned short*)(el + 2);
                    w4 = (int)*(unsigned short*)(el + 4);
                    ref = *(long long*)(el + 8);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                char nm[64] = {0};
                if (ref) {
                    __try { read_wstring((const char*)(intptr_t)ref + off::Ch_DisplayName, nm, sizeof(nm)); }
                    __except (EXCEPTION_EXECUTE_HANDLER) { nm[0] = 0; }
                }
                char one[128];
                _snprintf_s(one, sizeof(one), _TRUNCATE, "%d(%d,%d,t%d,ref%llx,%s) ", i, w0, w2, w4, (unsigned long long)ref, nm);
                strcat_s(all, sizeof(all), one);
            }
            logf("units371090: #%d all=%s", n, all);
        }
    }
    if (g_371090Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_371090Orig)(a1, a2, a3, a4);
    if (n <= 20) { dump_roster_ids("roster_out", a1); holder_stat("after371090"); }
}

// 2026-12-13 01:0x：工厂 0x37A870 内部查询 0x98AAD0 —— 返回 null 就跳过创建（0x37A8BF je 0x37A8DE）。
// 记录每次调用的参数与返回值，找出「死猫那次」ret=null 的参数特征。
static void* g_98aad0Orig = nullptr;
static int g_q98N = 0;
static void* __fastcall hook_98aad0(void* a1, void* a2, void* a3, void* a4) {
    void* ret = nullptr;
    if (g_98aad0Orig) {
        __try { ret = ((void*(__fastcall*)(void*, void*, void*, void*))g_98aad0Orig)(a1, a2, a3, a4); }
        __except (EXCEPTION_EXECUTE_HANDLER) { ret = nullptr; }
    }
    int n = ++g_q98N;
    if (n <= 400) logf("q98: #%d a1=%p a2=%p a3=%p a4=%p ret=%p", n, a1, a2, a3, a4, ret);
    return ret;
}

static void* g_371d30Orig = nullptr;
static int g_consumeN = 0;
// 2026-12-13：工厂 0x37B140（0x37241D 调用，参数 rcx=app rdx=ctx r8=entry(0x58) r9=&out）——
// 用「每轮被调几次 + entry 内容」确认它是否就是「每轮创建我方 4 只猫」的点。
static void* g_37b140Orig = nullptr;
static int g_b140N = 0;
static void __fastcall hook_37b140(void* a1, void* a2, void* a3, void* a4) {
    int n = ++g_b140N;
    if (n <= 40) {
        int hp = -1, f24 = -1;
        __try {
            hp = *(int*)((char*)a3 + 0x20);
            f24 = *(int*)((char*)a3 + 0x24);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        logf("factory37B140: #%d entry=%p hp=%d f24=%d ret=%p", n, a3, hp, f24, _ReturnAddress());
    }
    if (g_37b140Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_37b140Orig)(a1, a2, a3, a4);
}
static void __fastcall hook_371d30(void* a1, void* a2, void* a3, void* a4) {
    int n = ++g_consumeN;
    if (n <= 14) {
        uintptr_t base = (uintptr_t)(hc_game_base());
        void* sys = nullptr;
        if (base) {
            // 2026-12-13：sys 要现取——0x371D30 自己就是 call 0x378bb0(a1) 拿 sys（0x371D57），
            // 外部缓存的 g_sysObj 会被别的调用覆盖（q=-1 的原因）。
            __try { sys = ((void*(__fastcall*)(void*, void*))(base + 0x376340))(a1, a2); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        if (sys) {
            char* tb = nullptr;
            char* te = nullptr;
            __try {
                tb = *(char**)((char*)sys + 0x628);   // vector.begin（元素 0x58）
                te = *(char**)((char*)sys + 0x630);   // vector.end
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            int cnt = (tb && te && te > tb) ? (int)((te - tb) / 0x58) : -1;
            char hex[512] = {0};
            if (tb && cnt > 0 && cnt < 64) {
                for (int i = 0; i < cnt && i < 6; ++i) {
                    int hp = 0, f24 = -1;
                    __try {
                        hp = *(int*)(tb + i * 0x58 + 0x20);
                        f24 = *(int*)(tb + i * 0x58 + 0x24);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    char one[64];
                    _snprintf_s(one, sizeof(one), _TRUNCATE, "[%d hp=%d f24=%d]", i, hp, f24);
                    strcat_s(hex, sizeof(hex), one);
                }
            }
            logf("consume371: #%d sys=%p t628=%p cnt=%d %s", n, sys, tb, cnt, hex);
        }
    }
    if (g_371d30Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_371d30Orig)(a1, a2, a3, a4);
}

static void* g_36f760Orig = nullptr;
static void* g_lastCmd = nullptr;   // 2026-12-13：装场 cmd（0x36F760 的 a1），__mew_cat__ 用它取 app/ctx
static int g_36f760Count = 0;
// 2026-12-12：装场后延迟采样（看新 list 里的猫何时就位/何时少）。
static DWORD WINAPI holder_late_thread(LPVOID) {
    Sleep(600);  holder_stat("t+0.6s");
    Sleep(1200); holder_stat("t+1.8s");
    Sleep(2000); holder_stat("t+3.8s");
    return 0;
}
static void log_roster(void* sys, const char* tag) {
    if (!sys) { logf("%s roster: sys null", tag); return; }
    char* b = nullptr; char* e = nullptr;
    __try { b = *(char**)((char*)sys + 0x668); e = *(char**)((char*)sys + 0x670); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("%s roster: read fault", tag); return; }
    int n = (b && e && e > b) ? (int)(e - b) / 0x20 : 0;
    char buf[256] = {0};
    for (int i = 0; i < n && i < 8; ++i) {
        char* el = b + i * 0x20;
        size_t len = 0; const char* s = nullptr;
        __try {
            len = *(size_t*)(el + 0x10);
            s = (len > 15) ? *(const char**)el : el;
            if (!s || len > 100) continue;
            size_t off = strnlen(buf, sizeof(buf) - 1);
            _snprintf_s(buf + off, sizeof(buf) - off, _TRUNCATE, "%s%.*s", off ? "|" : "", (int)len, s);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    logf("%s roster: n=%d [%s]", tag, n, buf);
}
static void __fastcall hook_36f760(void* cmd, void* levelStr) {
    ++g_36f760Count;
    g_lastCmd = cmd;
    // 2026-12-12：快照/恢复暂时停用（22:44 实测读到垃圾），改为诊断探针，等结构看清再恢复。
    // if (g_listSnapN == 0) take_holder_snapshot(); else restore_holder_snapshot();
    if (g_36f760Count <= 12) holder_diag("in");
    if (g_36f760Count < 40) logf("observe36: call #%d cmd=%p", g_36f760Count, cmd);
    if (g_36f760Count < 8) log_roster(g_sysObj, "observe36");
    if (g_36f760Orig) ((void(__fastcall*)(void*, void*))g_36f760Orig)(cmd, levelStr);
    if (g_36f760Count <= 12) holder_diag("out");
    if (g_lastFuzz[0]) CreateThread(nullptr, 0, holder_late_thread, nullptr, 0, nullptr);
    // 2026-12-12：orig 后看 cmd+0x60 的 0x40 字节战斗上下文（0x3D2350 拷进来的）——找「继承」的载体。
    if (g_36f760Count < 8 && cmd) {
        unsigned char* c = (unsigned char*)cmd + 0x60;
        char hex[2 * 0x40 + 1] = {0};
        __try { for (int i = 0; i < 0x40; ++i) _snprintf_s(hex + i * 2, 3, _TRUNCATE, "%02x", c[i]); } __except (EXCEPTION_EXECUTE_HANDLER) { hex[0] = 0; }
        logf("observe36: ctx=%s", hex);
    }
}

// 2026-12-12：fuzz 速度节流（speed-recon §4d）。0x373180 是两个驱动（0x36F760/0x375CB0）唯一的公共
// 执行点；测试模式（app+0x15C0==1）下每动作 Sleep 50ms ≈ 2 倍慢。纯延迟，不丢动作、不改数据。
static void* g_373180Orig = nullptr;
static int g_throttleMs = 0;   // 2026-12-12 实测：Sleep 节流对稳定性/空转无帮助（22:06 仍 n=54 后无单位），默认关；要调试手动改 50。
static int g_373LogN = 0;
static void __fastcall hook_373180(void* a1, void* a2, void* a3, void* a4) {
    __try {
        uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
        void* app = *(void**)(base + 0x1404B30);
        int flag = -1;
        if (app) flag = *(volatile unsigned char*)((char*)app + 0x15C0);
        if (g_373LogN < 3) { logf("throttle: app=%p flag=%d ms=%d", app, flag, g_throttleMs); g_373LogN++; }
        if (app && flag == 1 && g_throttleMs > 0) Sleep(g_throttleMs);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (g_373180Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_373180Orig)(a1, a2, a3, a4);
}

// 2026-12-12：Character destroying destructor（0x37C830）——只观测，不阻止。
// 2026-12-12 23:0x 带鱼明确：不要阻止尸体摧毁（它是游戏原生机制，测试台不伪造状态）。
static void* g_charDtorOrig = nullptr;
static int g_dtorSkipN = 0;
static void __fastcall hook_char_dtor(void* self, void* flags) {
    if (g_dtorSkipN < 8) { logf("dtor: pass %p flags=%p", self, flags); g_dtorSkipN++; }
    if (g_charDtorOrig) ((void(__fastcall*)(void*, void*))g_charDtorOrig)(self, flags);
}

static void* g_8c1d40Orig = nullptr;
// 查表：先单焦点，再多目标表（每敌一个 bonus）
static double focus_bonus_for(void* tgt) {
    if (!tgt) return 0.0;
    if (g_focusTarget && tgt == g_focusTarget) return g_focusBonus;
    for (int i = 0; i < g_focusMapN; ++i)
        if (g_focusMap[i].target == tgt) return g_focusMap[i].bonus;
    return 0.0;
}
static double __fastcall hook_8c1d40(void* self, void* caster, void* rec, void* metric, int count) {
    double r = 0.0;
    __try {
        r = ((double(__fastcall*)(void*, void*, void*, void*, int))g_8c1d40Orig)(self, caster, rec, metric, count);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0; }
    __try {
        void* tgt = rec ? *(void**)rec : nullptr;
        if (!g_focusTarget && g_focusMapN == 0 && g_focusLogN < 10) {   // 观察模式
            logf("focus: obs tgt=%p score=%.3f count=%d", tgt, r, count);
            ++g_focusLogN;
        }
        double fb = focus_bonus_for(tgt);
        if (fb != 0.0) {
            if (g_focusLogN < 12) { logf("focus: HIT tgt=%p score=%.3f bonus=%.1f", tgt, r, fb); ++g_focusLogN; }
            // 2026-12-11 17:51：只对正向贡献加分（Inspire 给敌方加魔这类负贡献不被抬高）
            if (r > 0.0) r += fb;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return r;
}

// 2026-12-11：配置桥——run\stage_config.json 文件驱动（版本自增防重复应用）。
// 格式：{"v":N, "focus":[{"target":"0x...","bonus":x}], "weights":{"key":v}}
static long long g_configVersion = -1;
static void config_apply() {
    const char* path = mp("run\\stage_config.json");
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return;
    char buf[8192] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (!n) return;
    JVal root; char err[128] = {0};
    if (!json_parse(buf, root, err, sizeof(err))) { logf("config: parse fail %s", err); return; }
    long long v = (long long)root.num("v", -1);
    if (v == g_configVersion) return;
    g_configVersion = v;
    const JVal* fa = root.get("focus");
    if (fa && fa->t == JVal::ARR) {
        focus_map_clear();
        for (int i = 0; i < fa->count() && i < 16; ++i) {
            const JVal& e = fa->at(i);
            const char* ts = e.str("target", "");
            unsigned long long tgt = 0;
            if (ts && ts[0]) sscanf_s(ts, "%llx", &tgt);
            if (tgt) focus_map_set((void*)tgt, e.num("bonus", 0));
        }
    }
    int wn = 0;
    const JVal* w = root.get("weights");
    if (w && w->t == JVal::OBJ) {
        for (auto& kv : w->o) {
            if (kv.second.t == JVal::NUM) { weight_over_set("", kv.first.c_str(), kv.second.n); ++wn; }
        }
    }
    logf("config: apply v=%lld focus=%d weights=%d", v, g_focusMapN, wn);
}

// 2026-12-11：阶段机——回合开始应用（配置桥优先 + 旧阶段命令兼容）
struct StageDef {
    char focusName[64];
    double focusBonus;
    int active;
};
static StageDef g_stage = {};
static void stage_apply_at_turn(void* ch) {
    config_apply();   // 配置桥（文件驱动）
    if (!ch) return;
    if (g_stage.active && g_stage.focusName[0]) {
        void* tgt = find_char_by_name(g_stage.focusName);
        if (tgt) { g_focusTarget = tgt; if (g_stage.focusBonus != 0.0) g_focusBonus = g_stage.focusBonus; }
        else g_focusTarget = nullptr;
    }
    char nm[64] = {0};
    if (host_name_of(ch, nm, sizeof(nm))) weight_over_apply(ch, nm);
    logf("stage: apply ch=%p focus=%p bonus=%g", ch, g_focusTarget, g_focusBonus);
}

// 2026-12-11：TurnAction 构造（模板来自真机样本 + ui-bridge 纠正：结构实际 0x88 字节，+0x3C=0x74）。
// 字段：+0x00 type / +0x04 ta04 / +0x08 ability* / +0x10 tx / +0x14 ty / +0x18 dx / +0x1C dy
//       +0x20 actor* / +0x38=1 / +0x3C=0x74；+0x40..0x88 保留 0（type7 的 +0x78 子对象除外）。
static void ta_make(unsigned char* ta, unsigned type, const void* ability,
                    int tx, int ty, int dx, int dy, void* actor, unsigned ta04) {
    memset(ta, 0, 0x88);
    *(unsigned int*)ta = type;
    *(unsigned int*)(ta + 0x04) = ta04;
    *(const void**)(ta + 0x08) = ability;
    *(int*)(ta + 0x10) = tx;
    *(int*)(ta + 0x14) = ty;
    *(int*)(ta + 0x18) = dx;
    *(int*)(ta + 0x1C) = dy;
    *(void**)(ta + 0x20) = actor;
    // 2026-12-16：ApplyTurnAction(1.3 0x905260) 对非 3/6 类型校验 [ta+0x28] == *(actor-8)（见 0x9058C0/0x9058C4）。
    // 以前这里留 0 → 动作日志照写、游戏静默丢弃（move 无位移）。TurnControl 入队时会填这个校验值。
    unsigned long long actorChk = 0;
    if (actor) {
        __try { actorChk = *(const unsigned long long*)((const char*)actor - 8); }
        __except (EXCEPTION_EXECUTE_HANDLER) { actorChk = 0; }
    }
    *(unsigned long long*)(ta + 0x28) = actorChk;
    *(unsigned int*)(ta + 0x38) = 1;
    *(unsigned int*)(ta + 0x3C) = 0x74;
}

// 2026-12-11：移动指令——构造 TurnAction(type=2, DefaultMove) 直调 ApplyTurnAction。
// 模板来自 14:22:50 真实 DefaultMove 样本；ability* 用最近一次同 actor 的 DefaultMove（hook_apply 缓存）。
static void battle_move(int tx, int ty) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("bmove: no base/tc"); return; }
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor) { logf("bmove: no actor"); return; }
    // 2026-12-13：优先用 actor 自己的 bMove（Character+0xD0），缓存只做兜底
    const void* moveAbil = rdp(actor, 0xD0);
    if (!moveAbil) moveAbil = g_lastMoveAbility;
    if (!moveAbil) {
        logf("bmove: no move ability (actor=%p char+0xD0=null cache=%p/%p)", actor,
             g_lastMoveAbility, g_lastMoveActor);
        return;
    }
    int curX = 0, curY = 0;
    {
        const void* tobj = rdp(actor, off::Ch_TObj);
        if (tobj) { curX = rdv<int>(tobj, off::TO_Tile, 0); curY = rdv<int>(tobj, off::TO_Tile + 4, 0); }
    }
    int mdx = (tx > curX) - (tx < curX);
    int mdy = (ty > curY) - (ty < curY);
    unsigned char ta[0x88];
    ta_make(ta, 2, moveAbil, tx, ty, mdx, mdy, actor,
            g_lastMoveTa04 ? g_lastMoveTa04 : (g_lastTa04 ? g_lastTa04 : 0x226));
    logf("bmove: tc=%p actor=%p ability=%p cur=(%d,%d) target=(%d,%d) dxdy=(%d,%d)",
         g_tc, actor, moveAbil, curX, curY, tx, ty, mdx, mdy);
    g_selfCall = true;
    __try { ((void(__fastcall*)(void*, void*))(base + 0x902D50))(g_tc, ta); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("bmove: fault"); }
    g_selfCall = false;
    logf("bmove: done");
}
// 2026-12-11：指令通道——走 SubmitAction(0x903A90) 入队（与 AI 同路：游戏自己 pop/apply，比直调安全）。
// type<=1 直接返回；type=2 拷进 TC+0x40 队列，TurnControl::update pop 后调 ApplyTurnAction。
static void battle_submit(int tx, int ty) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("bsubmit: no base/tc"); return; }
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor) { logf("bsubmit: no actor"); return; }
    // 2026-12-13：优先用 actor 自己的 bMove
    const void* moveAbil = rdp(actor, 0xD0);
    if (!moveAbil) moveAbil = g_lastMoveAbility;
    if (!moveAbil) {
        logf("bsubmit: no move ability (actor=%p char+0xD0=null cache=%p/%p)", actor,
             g_lastMoveAbility, g_lastMoveActor);
        return;
    }
    int curX = 0, curY = 0;
    {
        const void* tobj = rdp(actor, off::Ch_TObj);
        if (tobj) { curX = rdv<int>(tobj, off::TO_Tile, 0); curY = rdv<int>(tobj, off::TO_Tile + 4, 0); }
    }
    int mdx = (tx > curX) - (tx < curX);
    int mdy = (ty > curY) - (ty < curY);
    unsigned char ta[0x88];
    ta_make(ta, 2, moveAbil, tx, ty, mdx, mdy, actor,
            g_lastMoveTa04 ? g_lastMoveTa04 : (g_lastTa04 ? g_lastTa04 : 0x226));
    logf("bsubmit: tc=%p actor=%p ability=%p cur=(%d,%d) target=(%d,%d)", g_tc, actor, moveAbil, curX, curY, tx, ty);
    __try { ((void(__fastcall*)(void*, void*))(base + 0x9017E0))(g_tc, ta); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("bsubmit: fault"); }
    logf("bsubmit: queued");
}
// 2026-12-11：读角色主动技能槽（Character+0xEC count / +0xF0 Ability**，4 槽，空槽 nullptr）。
static const void* find_skill_by_name(void* actor, const char* name) {
    int cnt = rdv<int>(actor, 0xEC, 0);
    const void* data = rdp(actor, 0xF0);
    if (!data || cnt <= 0 || cnt > 16) return nullptr;
    for (int i = 0; i < cnt; ++i) {
        const void* ab = rdp(data, i * sizeof(void*));
        if (!ab) continue;
        const void* def = rdp(ab, 0x28);
        char nm[64] = {0};
        if (def) read_string((const char*)def + 0x88, nm, sizeof(nm));
        if (!strcmp(nm, name)) return ab;
    }
    return nullptr;
}
static void battle_skills() {
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor) { logf("bskills: no actor"); return; }
    int cnt = rdv<int>(actor, 0xEC, 0);
    const void* data = rdp(actor, 0xF0);
    logf("bskills: actor=%p count=%d data=%p", actor, cnt, data);
    for (int i = 0; i < cnt && i < 16; ++i) {
        const void* ab = rdp(data, i * sizeof(void*));
        char nm[64] = {0};
        if (ab) { const void* def = rdp(ab, 0x28); if (def) read_string((const char*)def + 0x88, nm, sizeof(nm)); }
        logf("bskills: [%d] %s (%p)", i, nm, ab);
    }
}
// 2026-12-11：普通攻击——ability = Character+0xD8（bAttack 基础攻击实例），普攻只需目标地格。
static void battle_attack(int tx, int ty) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("battack: no base/tc"); return; }
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor) { logf("battack: no actor"); return; }
    const void* abil = rdp(actor, 0xD8);
    if (!abil) { logf("battack: no bAttack (char+0xD8)"); return; }
    int curX = 0, curY = 0;
    {
        const void* tobj = rdp(actor, off::Ch_TObj);
        if (tobj) { curX = rdv<int>(tobj, off::TO_Tile, 0); curY = rdv<int>(tobj, off::TO_Tile + 4, 0); }
    }
    if (tx == curX && ty == curY) { logf("battack: refuse self-target (%d,%d)", tx, ty); return; }
    int mdx = (tx > curX) - (tx < curX);
    int mdy = (ty > curY) - (ty < curY);
    unsigned char ta[0x88];
    ta_make(ta, 2, abil, tx, ty, mdx, mdy, actor, g_lastTa04 ? g_lastTa04 : 0x226);
    __try { *(void**)((char*)actor + 0xD8) = (void*)abil; }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("battack: actor=%p ability=%p cur=(%d,%d) target=(%d,%d)", actor, abil, curX, curY, tx, ty);
    __try { ((void(__fastcall*)(void*, void*))(base + 0x9017E0))(g_tc, ta); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("battack: fault"); }
    logf("battack: queued");
}
// 2026-12-11：技能入队——用缓存的 ability（名匹配 + actor 匹配）构造 TA(type=2) → SubmitAction。
static void battle_submit_skill(const char* name, int tx, int ty) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("bskill: no base/tc"); return; }
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor) { logf("bskill: no actor"); return; }
    const void* abil = find_skill_by_name(actor, name);
    if (!abil) {
        for (int i = 0; i < 8; ++i)
            if (g_lastAbilName[i][0] && !strcmp(g_lastAbilName[i], name) && g_lastAbilActor[i] == actor) { abil = g_lastAbil[i]; break; }
    }
    if (!abil) { logf("bskill: no ability '%s' for actor %p (slot or cache)", name, actor); return; }
    int curX = 0, curY = 0;
    {
        const void* tobj = rdp(actor, off::Ch_TObj);
        if (tobj) { curX = rdv<int>(tobj, off::TO_Tile, 0); curY = rdv<int>(tobj, off::TO_Tile + 4, 0); }
    }
    int mdx = (tx > curX) - (tx < curX);
    int mdy = (ty > curY) - (ty < curY);
    if (tx == curX && ty == curY) { logf("bskill: refuse self-target (%d,%d)", tx, ty); return; }
    unsigned char ta[0x88];
    ta_make(ta, 2, abil, tx, ty, mdx, mdy, actor, g_lastTa04 ? g_lastTa04 : 0x226);
    // 2026-12-11：技能执行需要「选中态」（Character+0xD8，UI 点技能卡时设置）——这里模拟，免去手动点卡。
    __try { *(void**)((char*)actor + 0xD8) = (void*)abil; }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("bskill: select write fault"); }
    logf("bskill: tc=%p actor=%p ability=%p name=%s cur=(%d,%d) target=(%d,%d)", g_tc, actor, abil, name, curX, curY, tx, ty);
    __try { ((void(__fastcall*)(void*, void*))(base + 0x9017E0))(g_tc, ta); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("bskill: fault"); }
    logf("bskill: queued");
}
// 2026-12-11：直接调 0x1138c0（Ability 执行函数）——绕过 ApplyTurnAction 外层（type 分派/尾部推进）。
// 用于定位 __battle_move__ fault：若这里能执行，说明外层路径有问题；若也崩，说明 ability 实例缺前置状态。
// 2026-12-11：运行时改 AI 权重——Brain+0x50 是 SpeculativeAbilityMetric（0x1D8 字节），
// 偏移表见 tmp/20261211-brain/brain-weights.md §3.1。type: 0=double, 1=int32, 2=bool。
struct WeightKey { const char* name; unsigned short off; unsigned char type; };
static const WeightKey g_weightKeys[] = {
    {"damage_ally", 0x00, 0}, {"damage_enemy", 0x08, 0}, {"heal_ally", 0x10, 0}, {"heal_enemy", 0x18, 0},
    {"kill_enemy", 0x20, 0}, {"kill_ally", 0x28, 0}, {"debuff_ally", 0x30, 0}, {"buff_ally", 0x38, 0},
    {"debuff_enemy", 0x40, 0}, {"buff_enemy", 0x48, 0}, {"damage_self", 0x50, 0}, {"heal_self", 0x58, 0},
    {"buff_self", 0x60, 0}, {"debuff_self", 0x68, 0}, {"damage_ally_corpse", 0x70, 0},
    {"damage_enemy_corpse", 0x78, 0}, {"damage_neutral_corpse", 0x80, 0}, {"revive_ally_corpse", 0x88, 0},
    {"revive_enemy_corpse", 0x90, 0}, {"revive_neutral_corpse", 0x98, 0}, {"ally_corpse_priority", 0xA0, 1},
    {"enemy_corpse_priority", 0xA4, 1}, {"neutral_corpse_priority", 0xA8, 1}, {"spawn_object", 0xB0, 0},
    {"spawn_object_distance_to_enemy", 0xB8, 0}, {"spawn_object_distance_to_ally", 0xC0, 0},
    {"spawn_object_preferred_distance", 0xC8, 0}, {"spend_mana_scale", 0xD0, 0}, {"negative_weight_scale", 0xD8, 0},
    {"flat_cast_bonus", 0xE0, 0}, {"consider_total_damage", 0xE8, 2}, {"consider_secondary_damage", 0xE9, 2},
    {"accurate_knockback", 0xEA, 2}, {"consider_overkill", 0xEB, 2}, {"consider_aoe", 0xEC, 2}, {"simple", 0xED, 2},
};
static void brain_weight(const char* who, const char* key, double val) {
    void* ch = (who && who[0]) ? find_char_by_name(who) : (void*)rdp(g_tc, off::TC_CurActor);
    if (!ch) { logf("bweight: no char '%s'", (who && who[0]) ? who : "(cur)"); return; }
    void* brain = (void*)rdp(ch, 0x68);
    if (!brain) { logf("bweight: no brain"); return; }
    const WeightKey* wk = nullptr;
    for (const auto& k : g_weightKeys) if (!strcmp(k.name, key)) { wk = &k; break; }
    if (!wk) { logf("bweight: unknown key '%s'", key); return; }
    char* p = (char*)brain + 0x50 + wk->off;
    __try {
        if (wk->type == 0) *(double*)p = val;
        else if (wk->type == 1) *(int*)p = (int)val;
        else *(unsigned char*)p = val != 0.0 ? 1 : 0;
        logf("bweight: brain=%p %s = %g (off 0x%X type %d)", brain, key, val, wk->off, wk->type);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("bweight: write fault"); }
}

// 2026-12-11：读当前权重（27 项）——调权重前先看基线。托管中 char+0x68 是 GenericBrain，读的是它。
static void brain_weights(const char* who) {
    void* ch = (who && who[0]) ? find_char_by_name(who) : (void*)rdp(g_tc, off::TC_CurActor);
    if (!ch) { logf("bweights: no char '%s'", (who && who[0]) ? who : "(cur)"); return; }
    void* brain = (void*)rdp(ch, 0x68);
    if (!brain) { logf("bweights: no brain"); return; }
    char* p = (char*)brain + 0x50;
    logf("bweights: char=%p brain=%p", ch, brain);
    for (const auto& k : g_weightKeys) {
        __try {
            if (k.type == 0) logf("bweights: %s = %.3f", k.name, *(double*)(p + k.off));
            else if (k.type == 1) logf("bweights: %s = %d", k.name, *(int*)(p + k.off));
            else logf("bweights: %s = %d", k.name, (int)*(unsigned char*)(p + k.off));
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("bweights: read fault @%s", k.name); break; }
    }
}

// 2026-12-11：两级权重偏好（global + per-cat），持久化 run\host_weights.txt；
// 每次 brain_set 后自动应用（解决瞬时托管重建 brain 丢权重）。
struct WeightOver { char cat[64]; char key[64]; double val; };
static WeightOver g_weightOver[64];
static int g_weightOverN = 0;
static void weight_over_save() {
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\host_weights.txt"), "w") != 0 || !f) return;
    for (int i = 0; i < g_weightOverN; ++i)
        fprintf(f, "%s %s %.6f\n", g_weightOver[i].cat[0] ? g_weightOver[i].cat : "global", g_weightOver[i].key, g_weightOver[i].val);
    fclose(f);
}
static void weight_over_load() {
    FILE* f = nullptr;
    if (fopen_s(&f, mp("run\\host_weights.txt"), "r") != 0 || !f) return;
    char line[256];
    g_weightOverN = 0;
    while (fgets(line, sizeof(line), f) && g_weightOverN < 64) {
        char cat[64] = {0}, key[64] = {0}; double v = 0;
        if (sscanf_s(line, "%63s %63s %lf", cat, (unsigned)sizeof(cat), key, (unsigned)sizeof(key), &v) == 3) {
            WeightOver& o = g_weightOver[g_weightOverN];
            strcpy_s(o.cat, cat); strcpy_s(o.key, key); o.val = v;
            ++g_weightOverN;
        }
    }
    fclose(f);
    logf("weights: loaded %d overrides", g_weightOverN);
}
static void weight_over_set(const char* cat, const char* key, double v) {
    if (!key || !key[0]) return;
    const char* c = (cat && cat[0]) ? cat : "global";
    for (int i = 0; i < g_weightOverN; ++i) {
        if (!strcmp(g_weightOver[i].cat, c) && !strcmp(g_weightOver[i].key, key)) { g_weightOver[i].val = v; weight_over_save(); return; }
    }
    if (g_weightOverN < 64) {
        WeightOver& o = g_weightOver[g_weightOverN++];
        strcpy_s(o.cat, c); strcpy_s(o.key, key); o.val = v;
        weight_over_save();
    }
}
static void weight_over_apply(void* ch, const char* catName) {
    if (!ch || !catName) return;
    void* brain = (void*)rdp(ch, 0x68);
    if (!brain) return;
    int applied = 0;
    for (int i = 0; i < g_weightOverN; ++i) {
        WeightOver& o = g_weightOver[i];
        if (o.cat[0] && strcmp(o.cat, "global") && strcmp(o.cat, catName)) continue;
        const WeightKey* wk = nullptr;
        for (const auto& k : g_weightKeys) if (!strcmp(k.name, o.key)) { wk = &k; break; }
        if (!wk) continue;
        char* p = (char*)brain + 0x50 + wk->off;
        __try {
            if (wk->type == 0) *(double*)p = o.val;
            else if (wk->type == 1) *(int*)p = (int)o.val;
            else *(unsigned char*)p = o.val != 0.0 ? 1 : 0;
            ++applied;
        } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
    }
    logf("weights: apply %s -> %d overrides (brain=%p)", catName, applied, brain);
}

static void battle_exec(int tx, int ty) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("bexec: no base/tc"); return; }
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    if (!actor || !g_lastMoveAbility || g_lastMoveActor != actor) {
        logf("bexec: actor=%p cache=%p/%p", actor, g_lastMoveAbility, g_lastMoveActor);
        return;
    }
    unsigned char ta[0x88];
    ta_make(ta, 2, g_lastMoveAbility, tx, ty, 0, 0, actor,
            g_lastMoveTa04 ? g_lastMoveTa04 : 0x226);
    logf("bexec: actor=%p ability=%p target=(%d,%d)", actor, g_lastMoveAbility, tx, ty);
    __try { ((void(__fastcall*)(void*, void*, int))(base + 0x1138D0))(actor, ta, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("bexec: fault"); }
    logf("bexec: done");
}

static void battle_end_turn() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base || !g_tc) { logf("endturn: no base/tc"); return; }
    // 模板来自真实 endTurn 样本（2026-12-11 14:23:30，ta_raw）：
    // type=3, +0x04=0x226, actor=当前行动者, +0x38=1, +0x3C=0x7400，其余 0。
    void* actor = (void*)rdp(g_tc, off::TC_CurActor);
    unsigned char ta[0x88];
    ta_make(ta, 3, nullptr, 0, 0, 0, 0, actor, 0x226);
    // 2026-12-13：只结束我方回合（外部驱动用）——敌方回合直接拒绝，避免误推进敌方（23:19 实测发生过）
    if (actor) {
        int gteam = -1;
        __try { gteam = (int)rdv<short>(actor, off::Ch_Team, -1); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (gteam != 1) { logf("endturn: refuse team=%d actor=%p", gteam, actor); return; }
    }
    logf("endturn: tc=%p actor=%p", g_tc, actor);
    g_selfCall = true;
    __try { ((void(__fastcall*)(void*, void*))(base + 0x902D50))(g_tc, ta); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("endturn: fault"); }
    g_selfCall = false;
    logf("endturn: done");
}

// 2026-12-11 回合读取/实时回合信息。逆向依据：tmp/20261211-brain/turn-order.md。
// 队列：TC+0x118 哨兵 → 节点 {next@0, type@0x10, actor@0x18, vtbl@0x20, seq@0x28}；
// TC+0x128 当前节点；TC+0x68 当前行动者。type==7=已消费；死亡单位执行时跳过（信息层也过滤）。
// 信息与记录分开：这里只读信息（当前+后续）；已发生序列在 run\turn_history.jsonl（记录层，不随死亡抹除）。

// 节点是否是「真正会行动」的单位：type!=7、actor 存活、未死亡、HP>0。
static bool turn_unit_ok(const void* p, const void** chOut) {
    if (!p) return false;
    if (rdv<int>(p, off::Plan_Type, -1) == 7) return false;
    const void* ch = rdp(p, off::Plan_Actor);
    if (!ch) return false;
    const void* vt = rdp(p, off::Plan_Vtbl);
    void* liveVt = nullptr;
    if (!read_bytes((const char*)ch - 8, &liveVt, sizeof(liveVt)) || liveVt != vt) return false;
    if (rdv<unsigned char>(ch, off::Ch_Dead, 0)) return false;
    if (rdv<int>(ch, off::Ch_HP, -1) <= 0) return false;
    if (chOut) *chOut = ch;
    return true;
}

// 单个单位的 JSON 片段（turn_state.json 用）。
static int unit_json(const void* ch, char* out, int cap) {
    if (!ch || cap <= 0) { if (cap > 0) out[0] = 0; return 0; }
    char nm[64] = {0};
    host_name_of((void*)ch, nm, sizeof(nm));
    return _snprintf_s(out, cap, _TRUNCATE,
        "{\"name\":\"%s\",\"ptr\":\"%p\",\"team\":%d,\"kind\":%d,\"hp\":%d,\"mhp\":%d,\"ini\":%d,\"elite\":%d,\"champion\":%d,\"dead\":%d}",
        nm, ch, (int)rdv<short>(ch, off::Ch_Team, -1), rdv<int>(ch, off::Ch_Kind, -1),
        rdv<int>(ch, off::Ch_HP, -1), rdv<int>(ch, off::Ch_MaxHP, -1),
        rdv<int>(ch, off::Ch_Initiative, -1),
        rdv<unsigned char>(ch, off::Ch_Elite, 0) ? 1 : 0,
        rdv<unsigned char>(ch, off::Ch_Champion, 0) ? 1 : 0,
        rdv<unsigned char>(ch, off::Ch_Dead, 0) ? 1 : 0);
}

// 实时写 run\turn_state.json：current（TC+0x68）+ queue（cur→head，过滤死亡/已消费）。
// 召唤/复活的新节点会自然出现在 queue 里（每次采样重读，不缓存）。
static void turn_state_write() {
    static uint64_t lastHash = 0;
    char body[8192]; int at = 0;
    int battle = (g_tc && g_battleActive) ? 1 : 0;
    int gameRound = g_tc ? rdv<int>(g_tc, off::TC_GameRound, -1) : -1;
    int roundNow = gameRound >= 0 ? gameRound : (int)g_turnRound;   // 以游戏轮数为准（含第 0 轮）
    at += _snprintf_s(body + at, sizeof(body) - at, _TRUNCATE,
        "\"battle\":%d,\"round\":%d,\"turn\":%lu,\"current\":", battle, roundNow, g_turnSeq);
    {
        const void* now = g_tc ? rdp(g_tc, off::TC_CurActor) : nullptr;
        char tmp[512]; int n = unit_json(now, tmp, sizeof(tmp));
        at += _snprintf_s(body + at, sizeof(body) - at, _TRUNCATE, "%s", n > 0 ? tmp : "null");
    }
    at += _snprintf_s(body + at, sizeof(body) - at, _TRUNCATE, ",\"queue\":[");
    int nq = 0, drops = 0;
    if (g_tc) {
        const void* head = rdp(g_tc, off::TC_PlanHead);
        const void* cur  = rdp(g_tc, off::TC_PlanCur);
        for (const void* p = cur; p && p != head && nq < 32 && at < (int)sizeof(body) - 700; p = rdp(p, off::Plan_Next)) {
            const void* ch = nullptr;
            if (!turn_unit_ok(p, &ch)) { ++drops; continue; }
            char tmp[512]; int n = unit_json(ch, tmp, sizeof(tmp));
            if (n > 0) at += _snprintf_s(body + at, sizeof(body) - at, _TRUNCATE, "%s%s", nq ? "," : "", tmp);
            ++nq;
        }
    }
    at += _snprintf_s(body + at, sizeof(body) - at, _TRUNCATE, "],\"dropped\":%d", drops);
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < at; ++i) { h ^= (unsigned char)body[i]; h *= 1099511628211ull; }
    if (h == lastHash) return;   // 无变化不写盘
    lastHash = h;
    SYSTEMTIME st; GetLocalTime(&st);
    char out[8400];
    _snprintf_s(out, sizeof(out), _TRUNCATE,
        "{\"t\":\"%04d-%02d-%02d %02d:%02d:%02d\",%s}\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, body);
    write_text_file(mp("run\\turn_state.json"), out);
}

// 手动 dump（验证用）：当前 + 后续（过滤死亡/已消费）+ 镜像对照。
static void dump_turn_order() {
    void* tc = g_tc;
    if (!tc) { logf("turn_order: no TurnControl (not in battle)"); return; }
    const void* head = rdp(tc, off::TC_PlanHead);
    const void* cur  = rdp(tc, off::TC_PlanCur);
    const void* now  = rdp(tc, off::TC_CurActor);
    uint64_t size = rdv<uint64_t>(tc, off::TC_PlanSize, 0);
    char nowName[64] = {0};
    if (now) host_name_of((void*)now, nowName, sizeof(nowName));
    int gameRound = rdv<int>(tc, off::TC_GameRound, -1);
    int roundNow = gameRound >= 0 ? gameRound : (int)g_turnRound;
    logf("turn_order: round=%d tc=%p cur=%p size=%llu current=%p(%s)",
         roundNow, tc, cur, (unsigned long long)size, now, nowName);
    int idx = 0, drops = 0;
    for (const void* p = cur; p && p != head && idx < 64; p = rdp(p, off::Plan_Next)) {
        const void* ch = nullptr;
        if (!turn_unit_ok(p, &ch)) { ++drops; continue; }
        char nm[64] = {0};
        host_name_of((void*)ch, nm, sizeof(nm));
        logf("turn_order: [%d] %s ini=%d tie=%d team=%d hp=%d elite=%d champion=%d ch=%p",
             idx, nm, rdv<int>(ch, off::Ch_Initiative, -1), rdv<int>(ch, off::Ch_TieBreak, -1),
             (int)rdv<short>(ch, off::Ch_Team, -1), rdv<int>(ch, off::Ch_HP, -1),
             rdv<unsigned char>(ch, off::Ch_Elite, 0) ? 1 : 0,
             rdv<unsigned char>(ch, off::Ch_Champion, 0) ? 1 : 0, ch);
        ++idx;
    }
    if (idx == 0) logf("turn_order: no pending actions");
    if (drops) logf("turn_order: skipped dead/consumed nodes=%d", drops);
    // 镜像对照：holder 里存活单位按 0x954 降序 / 0x958 降序（NextTurn 重建口径，未做 team 过滤）。
    if (g_tc) {
        const void* scene  = rdp(g_tc, off::TC_Scene);
        const void* sub    = rdp(scene, off::Scene_Sub);
        const void* holder = rdp(sub, off::Sub_Holder);
        const void* list   = rdp(holder, off::Holder_List);
        if (list) {
            uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
            const void* data = rdp(list, off::List_Data);
            struct MirrorRow { const void* ch; int ini, tie; char name[64]; };
            MirrorRow rows[64];
            int n = 0;
            if (data && count > 0 && count <= 254) {
                for (uint32_t i = 0; i < count && n < 64; ++i) {
                    const void* ch = rdp(data, i * sizeof(void*));
                    if (!ch) continue;
                    if (rdv<unsigned char>(ch, off::Ch_Dead, 0)) continue;
                    if (!rdv<unsigned char>(ch, off::Ch_TakesTurns, 0)) continue;   // 只列参战单位
                    MirrorRow& r = rows[n];
                    r.ch = ch;
                    r.ini = rdv<int>(ch, off::Ch_Initiative, -1);
                    r.tie = rdv<int>(ch, off::Ch_TieBreak, -1);
                    host_name_of((void*)ch, r.name, sizeof(r.name));
                    ++n;
                }
            }
            std::sort(rows, rows + n, [](const MirrorRow& a, const MirrorRow& b) {
                if (a.ini != b.ini) return a.ini > b.ini;
                return a.tie > b.tie;
            });
            for (int i = 0; i < n; ++i)
                logf("turn_order: mirror[%d] %s ini=%d tie=%d ch=%p", i, rows[i].name, rows[i].ini, rows[i].tie, rows[i].ch);
        }
    }
}

// 2026-12-11：单单位回合信息（只读）。名字为空 = TC 的下一行动者。
static void dump_unit_info(const char* name) {
    void* ch = (name && name[0]) ? find_char_by_name(name) : (void*)rdp(g_tc, off::TC_NextActor);
    if (!ch) { logf("unit_info: not found '%s'", (name && name[0]) ? name : "(next)"); return; }
    char nm[64] = {0};
    host_name_of(ch, nm, sizeof(nm));
    int hp = rdv<int>(ch, off::Ch_HP, -1), mhp = rdv<int>(ch, off::Ch_MaxHP, -1);
    int sh = rdv<int>(ch, off::Ch_Shield, -1);
    int team = (int)rdv<short>(ch, off::Ch_Team, -1);
    int kind = rdv<int>(ch, off::Ch_Kind, -1);
    int ini = rdv<int>(ch, off::Ch_Initiative, -9999), tie = rdv<int>(ch, off::Ch_TieBreak, -9999);
    int elite = rdv<unsigned char>(ch, off::Ch_Elite, 0) ? 1 : 0;
    int champ = rdv<unsigned char>(ch, off::Ch_Champion, 0) ? 1 : 0;
    int takes = rdv<unsigned char>(ch, off::Ch_TakesTurns, 0) ? 1 : 0;
    int disp  = rdv<unsigned char>(ch, off::Ch_Disperse, 0) ? 1 : 0;
    int isDead = rdv<unsigned char>(ch, off::Ch_Dead, 0) ? 1 : 0;
    int bA = rdv<int>(ch, off::Ch_BonusA, -1), bB = rdv<int>(ch, off::Ch_BonusB, -1), bS = rdv<int>(ch, off::Ch_BonusStep, -1);
    logf("unit_info: name=%s ptr=%p team=%d kind=%d hp=%d/%d sh=%d ini=%d tie=%d elite=%d champion=%d takes=%d disperse=%d dead=%d downed=%d bonusA=%d bonusB=%d bonusStep=%d",
         nm, ch, team, kind, hp, mhp, sh, ini, tie, elite, champ, takes, disp, isDead,
         (isDead || hp <= 0) ? 1 : 0, bA, bB, bS);
    uint32_t n = rdv<uint32_t>(ch, off::Ch_PassCount, 0);
    const void* data = rdp(ch, off::Ch_PassData);
    int shown = 0;
    if (data && n <= 128) {
        for (uint32_t i = 0; i < n && shown < 32; ++i) {
            const void* p = rdp(data, i * sizeof(void*));
            if (!p) continue;
            char cls[96];
            if (rtti_name(p, cls, sizeof(cls))[0] == '?') continue;
            const char* c = strrchr(cls, ':');
            c = c ? c + 1 : cls;
            logf("unit_info:   pass[%u] %s stk=%d", i, c, rdv<int>(p, off::Pass_Stacks, 0));
            ++shown;
        }
    }
    if (shown == 0) logf("unit_info:   pass none");
}

// 2026-12-11：战场 AI / 托管命令集中分发（返回 true = 已处理）。命令解析从主 if 链移到这里。
static volatile unsigned long g_softWatchUntil = 0;   // 2026-12-12：soft_reset 观察窗（scene 时间线）
// 2026-12-15：机制化跳过开场（方案 A）——不按键盘/鼠标、不抢前台。
// 逆向（见 notes/data/intro-cutscene.md）：开场 = SwfCutscene(vtable 0x11563A8) 播 game_intro；
// 它的跳过逻辑 0x849330 读 [0x553C0(self)+0xEE8] 的 SkipCutscene 控制状态（0x9A7620 held：比 +0x10/+0x18 与阈值 +0x40）。
// 做法：hook 0x849FD0 返回捕获 SwfCutscene 实例 → 游戏线程调 0x553C0(self) 取管理器+0xEE8 →
// 写线程连续写入「按住」量 → 游戏自己的跳过逻辑累加进度（到阈值后走原版结束路径）。
static void* g_swfCut = nullptr;                 // 当前 SwfCutscene 实例（hook_swfcut_start 捕获）
static void* g_swfCutOrig = nullptr;
static volatile LONG g_skipIntroWanted = 0;
static volatile LONG g_skipIntroSawOther = 0;
static char* volatile g_skipIntroCtrl = nullptr; // mgr+0xEE8（SkipCutscene 控制状态）
static volatile DWORD g_skipIntroTick = 0;
static volatile DWORD g_tickMainMenu = 0;        // hook_menu_btn 见到 btn_play 时打点
static volatile LONG g_skipIntroWriterStarted = 0;
static void* __fastcall hook_swfcut_start(void* a1, void* a2, void* a3, void* a4, void* a5) {
    typedef void* (__fastcall* Fn)(void*, void*, void*, void*, void*);
    void* r = nullptr;
    __try { r = ((Fn)g_swfCutOrig)(a1, a2, a3, a4, a5); }
    __except (EXCEPTION_EXECUTE_HANDLER) { r = nullptr; }
    if (r) {
        uintptr_t base = (uintptr_t)hc_game_base();
        unsigned long long vt = 0;
        static int s_hits = 0;
        if (mc::read_bytes(r, &vt, 8) && s_hits < 3) {
            ++s_hits;
            logf("swfcut: hook hit r=%p vt=%llx (want %llx)", r, vt, (unsigned long long)(base + 0x1154588));
        }
        if (mc::read_bytes(r, &vt, 8) && vt == (unsigned long long)(base + 0x1154588)) {
            g_swfCut = r;
            logf("swfcut: captured %p", r);
        }
    }
    return r;
}
// 注入时开场过场可能已经建好（hook 来不及）→ 按 vtable 0x11563A8 并行扫堆找现存 SwfCutscene（4 线程，约数秒）。
static uintptr_t g_vtWant = 0;
static void* g_vtCand[256];
static volatile LONG g_vtCandN = 0;
static volatile LONG g_swfCutScanBusy = 0;
static DWORD WINAPI vt_scan_worker(LPVOID p) {
    int wi = (int)(intptr_t)p;
    uintptr_t addr = 0; int ri = 0;
    MEMORY_BASIC_INFORMATION mbi;
    while (VirtualQuery((void*)addr, &mbi, sizeof(mbi))) {
        uintptr_t b = (uintptr_t)mbi.BaseAddress; size_t sz = mbi.RegionSize;
        if (!sz) break; addr = b + sz;
        if (mbi.State != MEM_COMMIT || mbi.Type == MEM_IMAGE) continue;
        DWORD prot = mbi.Protect & 0xFF;
        if (prot != PAGE_READWRITE && prot != PAGE_EXECUTE_READWRITE) continue;
        if ((ri++ % 4) != wi) continue;
        __try {
            uint8_t* q = (uint8_t*)b;
            for (size_t off = 0; off + 8 <= sz; off += 8) {
                if (*(uintptr_t*)(q + off) == g_vtWant) {
                    LONG k = InterlockedIncrement(&g_vtCandN) - 1;
                    if (k < 256) g_vtCand[k] = (void*)(q + off);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return 0;
}
// 候选对象结构打分（字段依据 0x849330 / 0x849000 反汇编）；临时栈/偶然命中的 qword 通常过不了。
static int vt_score(void* obj, char* info, int cap) {
    int score = 0;
    __try {
        unsigned long long* q = (unsigned long long*)obj;
        unsigned long long p18 = q[0x18 / 8], p28 = q[0x28 / 8], p108 = q[0x108 / 8], p110 = q[0x110 / 8];
        double d30 = *(double*)((char*)obj + 0x30), d128 = *(double*)((char*)obj + 0x128);
        unsigned char b119 = *(unsigned char*)((char*)obj + 0x119), b138 = *(unsigned char*)((char*)obj + 0x138);
        if (p18 > 0x10000 && p18 < 0x00007FFFFFFFFFFFULL) ++score;
        if (p28 > 0x10000 && p28 < 0x00007FFFFFFFFFFFULL) ++score;
        if (p108 > 0x10000 && p108 < 0x00007FFFFFFFFFFFULL) ++score;
        if (p110 > 0x10000 && p110 < 0x00007FFFFFFFFFFFULL) ++score;
        if (b119 <= 1) ++score;
        if (b138 <= 1) ++score;
        if (d128 >= 0 && d128 < 1e6) ++score;
        if (d30 > 0 && d30 < 1000) ++score;
        _snprintf_s(info, cap, _TRUNCATE, "p18=%llx p28=%llx p108=%llx p110=%llx d30=%.3f d128=%.3f b119=%u b138=%u",
                    p18, p28, p108, p110, d30, d128, b119, b138);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return score;
}
static DWORD WINAPI swfcut_scan_thread(LPVOID) {
    uintptr_t base = (uintptr_t)hc_game_base();
    g_vtWant = base + 0x1154588;
    g_vtCandN = 0;
    DWORD t0 = GetTickCount();
    HANDLE hs[4];
    for (int i = 0; i < 4; ++i) hs[i] = CreateThread(nullptr, 0, vt_scan_worker, (LPVOID)(intptr_t)i, 0, nullptr);
    WaitForMultipleObjects(4, hs, TRUE, INFINITE);
    for (int i = 0; i < 4; ++i) if (hs[i]) CloseHandle(hs[i]);
    int n = (int)g_vtCandN; if (n > 256) n = 256;
    void* best = nullptr; int bestS = -1;
    for (int i = 0; i < n; ++i) {
        char info[220] = {0};
        int s = vt_score(g_vtCand[i], info, sizeof(info));
        if (i < 8 && s >= 5) logf("swfcut: cand[%d] %p score=%d %s", i, g_vtCand[i], s, info);
        if (s > bestS) { bestS = s; best = g_vtCand[i]; }
    }
    if (best && bestS >= 5) { g_swfCut = best; logf("swfcut: scan picked %p score=%d in %lums (n=%d)", best, bestS, (unsigned long)(GetTickCount() - t0), n); }
    else logf("swfcut: scan found no valid candidate in %lums (n=%d best=%p score=%d)", (unsigned long)(GetTickCount() - t0), n, best, bestS);
    InterlockedExchange(&g_swfCutScanBusy, 0);
    return 0;
}
// 写线程：仅当 armed 且已拿到控制结构时运行；连续写入四个可能生效的偏移（见 0x9A7620/0x9A75C0）。
static DWORD WINAPI skip_intro_writer(LPVOID) {
    for (;;) {
        if (!g_skipIntroWanted || !g_skipIntroCtrl) { Sleep(2); continue; }
        uintptr_t base = (uintptr_t)hc_game_base();
        DWORD end = GetTickCount() + 4000;
        while (g_skipIntroWanted && (int)(end - GetTickCount()) > 0) {
            char* ctrl = g_skipIntroCtrl;
            __try {
                unsigned long long vt = 0;
                if (ctrl && g_swfCut && mc::read_bytes(g_swfCut, &vt, 8) && vt == (unsigned long long)(base + 0x1154588)) {
                    *(double*)(ctrl + 0x00) = 1000000.0;
                    *(double*)(ctrl + 0x08) = 1000000.0;
                    *(double*)(ctrl + 0x10) = 1000000.0;
                    *(double*)(ctrl + 0x18) = 1000000.0;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                logf("skipintro: writer fault -> disarm");
                g_skipIntroWanted = 0;
            }
            YieldProcessor();
        }
        Sleep(1);
    }
    return 0;
}
// 游戏线程每帧：完成时记录成功/超时；取控制结构并打诊断（阈值/当前值/全局闸门 0x13FCBB0 的 +0x4DC）。
static void skip_intro_poll() {
    if (!g_skipIntroWanted) return;
    DWORD now = GetTickCount();
    if (g_tickMainMenu && (int)(g_tickMainMenu - g_skipIntroTick) >= 0) {
        logf("skipintro: menu reached in %lums (mech)", (unsigned long)(g_tickMainMenu - g_skipIntroTick));
        g_skipIntroWanted = 0;
        return;
    }
    if ((int)(now - g_skipIntroTick) > 30000) {
        logf("skipintro: timeout %lums scene=%s cut=%p ctrl=%p", (unsigned long)(now - g_skipIntroTick), scene_now(), g_swfCut, (void*)g_skipIntroCtrl);
        g_skipIntroWanted = 0;
        return;
    }
    const char* sc = scene_now();
    if (!strcmp(sc, "OTHER")) g_skipIntroSawOther = 1;
    else if (g_skipIntroSawOther) {
        logf("skipintro: scene=%s after %lums", sc, (unsigned long)(now - g_skipIntroTick));
        g_skipIntroWanted = 0;
        return;
    }
    if (g_skipIntroCtrl) return;
    if (!g_swfCut) {
        // 2026-12-15：开场对象可能晚于第一次扫描才就绪（结构字段未初始化/尚未创建）——不定时重试扫描，直到超时。
        if (!g_swfCutScanBusy) {
            if (InterlockedCompareExchange(&g_swfCutScanBusy, 1, 0) == 0) {
                HANDLE th = CreateThread(nullptr, 0, swfcut_scan_thread, nullptr, 0, nullptr);
                if (th) CloseHandle(th); else InterlockedExchange(&g_swfCutScanBusy, 0);
            }
        }
        return;
    }
    uintptr_t base = (uintptr_t)hc_game_base();
    unsigned long long vt = 0;
    bool vtok = false;
    __try { vtok = mc::read_bytes(g_swfCut, &vt, 8); } __except (EXCEPTION_EXECUTE_HANDLER) { vtok = false; }
    if (!vtok || vt != (unsigned long long)(base + 0x1154588)) {
        static int s_vtLogged = 0;
        if (!s_vtLogged) { s_vtLogged = 1; logf("skipintro: cut=%p vt=%llx mismatch/fault -> rescan", g_swfCut, vt); }
        g_swfCut = nullptr;   // 2026-12-15：旧实例失效（回主菜单重播过场/对象换新）→ 重新扫描
        return;
    }
    __try {
        void* mgr = ((void* (__fastcall*)(void*))(base + 0x553C0))(g_swfCut);
        if (mgr) {
            char* c = (char*)mgr + 0xEE8;
            double thr = *(double*)(c + 0x40);
            void* g = *(void**)(base + 0x13FCBB0);
            int f4dc = -1;
            if (g) { __try { f4dc = *(unsigned char*)((char*)g + 0x4DC); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
            logf("skipintro: cut ctrl=%p mgr=%p thr=%.4f v0=%.2f v8=%.2f v10=%.2f v18=%.2f g=%p f4dc=%d",
                 c, mgr, thr, *(double*)(c + 0), *(double*)(c + 0x08), *(double*)(c + 0x10), *(double*)(c + 0x18), g, f4dc);
            // 0x9A7620：阈值 +0x40 <0 = 未设，游戏用默认 0.5（RVA 0x1174A50）；mode 全局(0x1402060)=0 → 读 +0x10
            if (thr < 0.0 || (thr > 0.0001 && thr < 1000.0)) { g_skipIntroCtrl = c; logf("skipintro: bound ctrl via cutscene"); }
            else logf("skipintro: ctrl thr implausible (%.3f) -> not bound", thr);
        } else {
            logf("skipintro: mgr null (0x553C0 returned 0)");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("skipintro: get ctrl fault"); }
}
// 2026-12-13：按名字造猫的调用体（std::string 构造放这里，避开 C2712：__try 不能在对象展开函数里）
static void* call_factory_37ae70(uintptr_t base, void* app, void* ctx, const char* nm) {
    std::string s(nm);
    return ((void*(__fastcall*)(void*, void*, void*))(base + 0x378600))(app, ctx, &s);
}
static void* safe_mewcat(uintptr_t base, void* app, void* ctx, const char* nm) {
    __try { return call_factory_37ae70(base, app, ctx, nm); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// 2026-12-13：CatData 字段写入（定义在 mark_cats 之后；命令在 battle_ai_cmd 里分发）
static void cat_set_field(const char* keyStr, const char* field, const char* value);
static bool catdata_lookup(unsigned long long key, void** outCat);
static void copy_equip_slot(unsigned long long srcKey, int srcKind, unsigned long long dstKey, int dstKind);
static void map_nodes_dump();

static bool battle_ai_cmd(const char* name, char lines[][2048], int ln) {
    if (!strcmp(name, "__console_ptr__")) { console_probe(); return true; }
    if (!strcmp(name, "__skipintro__")) {   // 2026-12-15：机制化跳过场（方案 A）——armed；游戏线程取控制结构、写线程驱动
        g_skipIntroTick = GetTickCount();
        g_skipIntroSawOther = 0;
        g_skipIntroCtrl = nullptr;
        g_swfCut = nullptr;   // 2026-12-15：每次 arm 都重新扫描当前实例（回主菜单可能重播过场，对象可能换新）
        g_tickMainMenu = 0;
        g_skipIntroWanted = 1;
        if (InterlockedCompareExchange(&g_skipIntroWriterStarted, 1, 0) == 0) {
            HANDLE th = CreateThread(nullptr, 0, skip_intro_writer, nullptr, 0, nullptr);
            if (th) CloseHandle(th);
        }
        logf("skipintro: armed (mech) cut=%p", g_swfCut);
        return true;
    }
    if (!strcmp(name, "__mew_cat__")) {   // 2026-12-13：按名字工厂直接造一只猫（0x37AE70）
        const char* nm = lines[1][0] ? lines[1] : "";
        void* cmd = g_lastCmd;
        if (!cmd || !nm[0]) { logf("mewcat: no cmd/name"); return true; }
        void* ctx = nullptr;
        void* app = nullptr;
        __try {
            ctx = *(void**)((char*)cmd + 0x18);
            app = ctx ? *(void**)((char*)ctx + 8) : nullptr;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        uintptr_t base = (uintptr_t)(hc_game_base());
        if (!app || !base) { logf("mewcat: no app (cmd=%p)", cmd); return true; }
        void* ch = safe_mewcat(base, app, ctx, nm);
        if (!ch) logf("mewcat: factory returned null/fault for %s", nm);
        if (ch) {
            __try { *(short*)((char*)ch + 0x350) = 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}   // team=1
            logf("mewcat: created %s -> %p", nm, ch);
            holder_stat("after_mewcat");
        }
        return true;
    }
    if (!strcmp(name, "__cat_state__")) {   // 2026-12-13：读 4 只猫的 CatData（base/inj/stats）
        void* sys = sys_of_cmd(g_lastCmd);
        int n = cat_state_walk(sys, 0, 1);
        logf("cat_state: done n=%d", n);
        return true;
    }
    if (!strcmp(name, "__cat_set__")) {   // 2026-12-13：写 CatData 字段（友方配置实验）
        cat_set_field(lines[1], lines[2], lines[3]);
        return true;
    }
    if (!strcmp(name, "__cat_addr__")) {   // 2026-12-13：按 key 查 CatData 地址（catMap O(1)，给外部脚本省全内存扫）
        unsigned long long key = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu", &key);
        void* cat = nullptr;
        bool ok = catdata_lookup(key, &cat);
        logf("cat_addr: key=%llu ok=%d addr=%p", key, ok ? 1 : 0, cat);
        return true;
    }
    if (!strcmp(name, "__cat_copy_equip__")) {   // 2026-12-13：装备整槽复制（绕开 Equip2）
        unsigned long long sk = 0, dk = 0;
        int skind = 0, dkind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu %d %llu %d", &sk, &skind, &dk, &dkind);
        if (sk && dk) copy_equip_slot(sk, skind, dk, dkind);
        else logf("copy_equip: usage line2 = '<srcKey> <srcKind> <dstKey> <dstKind>'");
        return true;
    }
    if (!strcmp(name, "__cat_reset_inj__")) {   // 2026-12-13：开关「每轮装场前清伤残」
        int v = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_resetInj = v >= 1 ? 1 : 0;
        logf("reset_inj: mode=%d", g_resetInj);
        return true;
    }
    if (!strcmp(name, "__reset_units__")) {   // 2026-12-13：每轮满编实验开关（装场入口清 +0x7AC）
        int v = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_resetUnits = v >= 1 ? 1 : 0;
        logf("reset_units: mode=%d", g_resetUnits);
        return true;
    }
    if (!strcmp(name, "__set_level__")) {   // 2026-12-14：fuzz 每轮指定关卡（空参数 = 恢复随机池）
        strncpy_s(g_wantLevel, lines[1][0] ? lines[1] : "", _TRUNCATE);
        g_wantLogN = 0;
        logf("set_level: '%s'", g_wantLevel);
        return true;
    }
    if (!strcmp(name, "__batch_n__")) {   // 2026-12-14：fuzz 加速倍率（0x375CB0 每游戏帧推进 N 帧；1 = 关）
        int v = 1;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_batchN = v >= 1 ? v : 1;
        g_batchLogN = 0;
        logf("batch_n: %d", g_batchN);
        return true;
    }
    if (!strcmp(name, "__slow_n__")) {   // 2026-12-14：fuzz 减速（每 N 次调用只推进 1 帧，1 = 关）
        int v = 1;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_slowN = v >= 1 ? v : 1;
        g_slowC = 0;
        logf("slow_n: %d", g_slowN);
        return true;
    }
    if (!strcmp(name, "__holder_dump__")) { holder_dump(); return true; }
    if (!strcmp(name, "__holder_diag__")) { holder_diag("manual"); return true; }
    if (!strcmp(name, "__exec__")) {
        // 2026-12-15：多行参数拼成一条命令行（mewctl cmd __exec__ force_next_event TestAbilityPool 会按行拆开）——
        // 旧版只取 lines[1]，参数被丢成 'force_next_event'（len=16）；现在 lines[1..ln-1] 用空格拼回。
        char cmdjoin[600] = {0};
        for (int i = 1; i < ln; ++i) {
            if (cmdjoin[0]) strcat_s(cmdjoin, sizeof(cmdjoin), " ");
            strcat_s(cmdjoin, sizeof(cmdjoin), lines[i]);
        }
        const char* l = cmdjoin;
        if (strstr(l, "fuzz_test")) {
            rotate_log_now();   // 2026-12-13：每次 fuzz_test 前归档旧日志
            // 2026-12-13：fuzz 场起点标记（切场用；见 notes/data/testbed.md）。
            // fuzz_test 本身不会自己停——单场时长由外部控制（testbed_runner.py --maxtime，默认 300s=5 分钟，可调）；
            // 游戏每轮结束会自己重装下一轮，所以「一场」= 外部发命令到外部收场之间。
            // 命令由测试台发（fuzz_test levels/...），不含双引号；原样写进 JSON。
            char fb[400];
            _snprintf_s(fb, sizeof(fb), _TRUNCATE, "\"cmd\":\"%s\"", l);
            dump_json("fuzzbegin", fb);
        }
        // 2026-12-12：soft_reset 后每 100ms 打一条 scene 时间线——定位「过场动画到底从哪一刻开始」。
        if (strstr(l, "soft_reset")) { g_softWatchUntil = GetTickCount() + 25000; logf("softwatch: start (cmd=%s)", l); }
        exec_console_line(l);
        return true;
    }
    if (!strcmp(name, "__endturn__")) { battle_end_turn(); return true; }
    if (!strcmp(name, "__brain_auto__")) {   // 2026-12-11：托管总开关 0 关 / 1 开（名单里的猫）
        int v = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_hostMode = v >= 1 ? 1 : 0;
        logf("brain_auto: auto=%d", g_hostMode);
        host_save_config();
        return true;
    }
    if (!strcmp(name, "__host_add__")) {   // 名单：加名字
        const char* nm = lines[1][0] ? lines[1] : "";
        host_ui_add_name(nm);
        return true;
    }
    if (!strcmp(name, "__host_del__")) {   // 名单：删名字
        const char* nm = lines[1][0] ? lines[1] : "";
        host_ui_del_name(nm);
        return true;
    }
    if (!strcmp(name, "__host_clear__")) {
        g_hostNameN = 0;
        logf("host_ui: clear list");
        return true;
    }
    if (!strcmp(name, "__host_now__")) {   // 立即托管/取消托管：名字 + 0|1
        const char* nm = lines[1][0] ? lines[1] : "";
        int on = 1;
        if (lines[2][0]) sscanf_s(lines[2], "%d", &on);
        host_ui_set_hosted(nm, on);
        return true;
    }
    if (!strcmp(name, "__host_list__")) {   // 列我方单位 + 状态（读快照）
        int n = g_hostSnapN;
        logf("host_list: mode=%d count=%d", g_hostMode, n);
        for (int i = 0; i < n; ++i)
            logf("host_list: [%d] %s hp=%d/%d hosted=%d inlist=%d", i, g_hostSnap[i].name,
                 g_hostSnap[i].hp, g_hostSnap[i].mhp, g_hostSnap[i].hosted, g_hostSnap[i].inlist);
        return true;
    }
    if (!strcmp(name, "__battle_move__")) {
        int tx = 0, ty = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &tx);
        if (lines[2][0]) sscanf_s(lines[2], "%d", &ty);
        battle_move(tx, ty);
        return true;
    }
    if (!strcmp(name, "__battle_submit__")) {   // 2026-12-11：入队（SubmitAction 0x903A90）
        int tx = 0, ty = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &tx);
        if (lines[2][0]) sscanf_s(lines[2], "%d", &ty);
        battle_submit(tx, ty);
        return true;
    }
    if (!strcmp(name, "__battle_submit_skill__")) {   // 2026-12-11：技能入队（名 tx ty）
        const char* sn = lines[1][0] ? lines[1] : "";
        int tx = 0, ty = 0;
        if (lines[2][0]) sscanf_s(lines[2], "%d", &tx);
        if (lines[3][0]) sscanf_s(lines[3], "%d", &ty);
        battle_submit_skill(sn, tx, ty);
        return true;
    }
    if (!strcmp(name, "__battle_skills__")) {   // 2026-12-11：列出当前行动者主动技能槽
        battle_skills();
        return true;
    }
    if (!strcmp(name, "__turn_order__")) {   // 2026-12-11：剩余行动顺序（只读）
        dump_turn_order();
        return true;
    }
    if (!strcmp(name, "__unit_info__")) {   // 2026-12-11：单位回合信息（只读）
        dump_unit_info(lines[1][0] ? lines[1] : "");
        return true;
    }
    if (!strcmp(name, "__turn_history__")) {   // 2026-12-11：本场已发生的行动序列（记录层，可查阅/复盘）
        int n = (int)g_turnRecN;
        logf("turn_history: round=%d count=%d", (int)g_turnRound, n);
        for (int i = 0; i < n; ++i)
            logf("turn_history: R%d [%d] %s kind=%d t=%s%s",
                 g_turnRec[i].round, i, g_turnRec[i].name, g_turnRec[i].kind, g_turnRec[i].t,
                 g_turnRec[i].ch ? "" : "  (env)");
        return true;
    }
    if (!strcmp(name, "__battle_attack__")) {   // 2026-12-11：普攻（bAttack 到地格 tx ty）
        int tx = 0, ty = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &tx);
        if (lines[2][0]) sscanf_s(lines[2], "%d", &ty);
        battle_attack(tx, ty);
        return true;
    }
    if (!strcmp(name, "__map_nodes__")) {   // 2026-12-13：地图节点列表（idx/type/visited/sel/name）
        map_nodes_dump();
        return true;
    }
    if (!strcmp(name, "__battle_exec__")) {
        int tx = 0, ty = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &tx);
        if (lines[2][0]) sscanf_s(lines[2], "%d", &ty);
        battle_exec(tx, ty);
        return true;
    }
    if (!strcmp(name, "__brain_set__")) {
        const char* who = lines[1][0] ? lines[1] : "";
        const char* bn = lines[2][0] ? lines[2] : "GenericBrain";
        brain_set(who, bn);
        return true;
    }
    if (!strcmp(name, "__brain_restore__")) {   // 2026-12-11：退出托管（恢复旧 brain）
        const char* who = lines[1][0] ? lines[1] : "";
        brain_restore(who);
        return true;
    }
    if (!strcmp(name, "__brain_weight__")) {
        const char* who = lines[1][0] ? lines[1] : "";
        const char* key = lines[2][0] ? lines[2] : "";
        double val = 0;
        if (lines[3][0]) sscanf_s(lines[3], "%lf", &val);
        brain_weight(who, key, val);
        return true;
    }
    if (!strcmp(name, "__brain_weights__")) {   // 2026-12-11：读当前 27 项权重
        const char* who = lines[1][0] ? lines[1] : "";
        brain_weights(who);
        return true;
    }
    if (!strcmp(name, "__weight_global__")) {   // 2026-12-11：全局权重偏好 键 值（所有猫）
        const char* key = lines[1][0] ? lines[1] : "";
        double v = 0;
        if (lines[2][0]) sscanf_s(lines[2], "%lf", &v);
        weight_over_set("", key, v);
        logf("weights: global %s = %g", key, v);
        void* cur = (void*)rdp(g_tc, off::TC_CurActor);
        if (cur && rdp(cur, 0x68)) { char cn[64] = {0}; if (host_name_of(cur, cn, sizeof(cn))) weight_over_apply(cur, cn); }
        return true;
    }
    if (!strcmp(name, "__weight_cat__")) {   // 2026-12-11：单猫权重偏好 猫 键 值
        const char* cn = lines[1][0] ? lines[1] : "";
        const char* key = lines[2][0] ? lines[2] : "";
        double v = 0;
        if (lines[3][0]) sscanf_s(lines[3], "%lf", &v);
        weight_over_set(cn, key, v);
        logf("weights: cat %s %s = %g", cn, key, v);
        void* ch = find_char_by_name(cn);
        if (ch && rdp(ch, 0x68)) weight_over_apply(ch, cn);
        return true;
    }
    if (!strcmp(name, "__weight_show__")) {
        logf("weights: %d overrides", g_weightOverN);
        for (int i = 0; i < g_weightOverN; ++i)
            logf("weights: [%d] %s %s = %g", i, g_weightOver[i].cat[0] ? g_weightOver[i].cat : "global", g_weightOver[i].key, g_weightOver[i].val);
        return true;
    }
    if (!strcmp(name, "__focus_set__")) {   // 2026-12-11：目标级评分偏置——指定单位
        const char* who = lines[1][0] ? lines[1] : "";
        void* ch = find_char_by_name(who);
        g_focusTarget = ch;
        g_focusLogN = 0;
        logf("focus: set '%s' -> %p", who, ch);
        return true;
    }
    if (!strcmp(name, "__focus_ptr__")) {   // 指针直接聚焦（名字匹配不到时用）
        unsigned long long p = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llx", &p);
        g_focusTarget = (void*)p;
        g_focusLogN = 0;
        logf("focus: set ptr %p", (void*)p);
        return true;
    }
    if (!strcmp(name, "__focus_clear__")) {
        g_focusTarget = nullptr;
        g_focusLogN = 0;
        logf("focus: cleared");
        return true;
    }
    if (!strcmp(name, "__focus_bonus__")) {
        double v = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%lf", &v);
        g_focusBonus = v;
        logf("focus: bonus=%g", v);
        return true;
    }
    if (!strcmp(name, "__focus_map__")) {   // 2026-12-11：调试——多目标偏置 <hex> <bonus> [<hex> <bonus> ...]
        focus_map_clear();
        for (int i = 1; i + 1 < ln; i += 2) {
            unsigned long long t = 0; double b = 0;
            if (lines[i][0]) sscanf_s(lines[i], "%llx", &t);
            if (lines[i + 1][0]) sscanf_s(lines[i + 1], "%lf", &b);
            if (t) focus_map_set((void*)t, b);
        }
        logf("focus_map: %d entries", g_focusMapN);
        return true;
    }
    if (!strcmp(name, "__config_reload__")) {
        g_configVersion = -1;
        config_apply();
        logf("config: reloaded v=%lld", g_configVersion);
        return true;
    }
    if (!strcmp(name, "__config_show__")) {
        logf("config: v=%lld focusN=%d", g_configVersion, g_focusMapN);
        for (int i = 0; i < g_focusMapN; ++i)
            logf("config: focus[%d] %p = %g", i, g_focusMap[i].target, g_focusMap[i].bonus);
        for (int i = 0; i < g_weightOverN; ++i)
            logf("config: weight [%s] %s = %g", g_weightOver[i].cat[0] ? g_weightOver[i].cat : "global", g_weightOver[i].key, g_weightOver[i].val);
        return true;
    }
    if (!strcmp(name, "__stage_set__")) {   // 2026-12-11：阶段定义 焦点名 bonus [key=val ...]
        const char* focus = lines[1][0] ? lines[1] : "";
        double bonus = 0;
        if (lines[2][0]) sscanf_s(lines[2], "%lf", &bonus);
        strcpy_s(g_stage.focusName, focus);
        g_stage.focusBonus = bonus;
        g_stage.active = 1;
        for (int i = 3; i < 16 && i < ln; ++i) {   // 可选权重覆盖：每行 key=val
            char key[64] = {0}; double v = 0;
            if (sscanf_s(lines[i], "%63[^=]=%lf", key, (unsigned)sizeof(key), &v) == 2)
                weight_over_set("", key, v);
        }
        logf("stage: set focus='%s' bonus=%g", focus, bonus);
        return true;
    }
    if (!strcmp(name, "__stage_ptr__")) {   // 指针版阶段：<hex 目标> <bonus>（名字匹配不可靠时用）
        unsigned long long p = 0;
        double bonus = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llx", &p);
        if (lines[2][0]) sscanf_s(lines[2], "%lf", &bonus);
        g_stage.focusName[0] = 0;
        g_stage.focusBonus = bonus;
        g_stage.active = 1;
        g_focusTarget = (void*)p;
        g_focusBonus = bonus;
        logf("stage: set ptr %p bonus=%g", (void*)p, bonus);
        return true;
    }
    if (!strcmp(name, "__stage_clear__")) {
        g_stage.active = 0;
        g_focusTarget = nullptr;
        g_focusBonus = 0;
        logf("stage: cleared");
        return true;
    }
    if (!strcmp(name, "__stage_show__")) {
        logf("stage: active=%d focus='%s' bonus=%g", g_stage.active, g_stage.focusName, g_stage.focusBonus);
        return true;
    }
    if (!strcmp(name, "__brain_mode__")) {
        int mode = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &mode);
        g_aiMode = mode;
        g_aiModeSkill[0] = 0;
        g_aiModeTeam1 = false;
        const char* who = "";
        if (mode == 2) {
            if (lines[2][0]) strcpy_s(g_aiModeSkill, lines[2]);
            if (lines[3][0]) who = lines[3];
        } else if (lines[2][0]) {
            if (!strcmp(lines[2], "self")) g_aiModeTeam1 = true;   // __brain_mode__ 3 self：只冻我方
            else who = lines[2];
        }
        g_aiModeActor = who[0] ? find_char_by_name(who) : nullptr;
        logf("brain_mode: mode=%d actor=%p skill='%s'", g_aiMode, g_aiModeActor, g_aiModeSkill);
        return true;
    }
    if (!strcmp(name, "__ai_ext__")) {   // 2026-12-13：外部动作模式（freeze 下 GetChoice 改写）
        int v = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &v);
        g_extMode = v >= 1;
        logf("ai_ext: mode=%d", (int)g_extMode);
        return true;
    }
    if (!strcmp(name, "__tc_dump__")) {   // 2026-12-13：回合控制探针（卡住时区分 TC+0x90 / g_tc 过期）
        if (!g_tc) { logf("tcdump: no tc"); return true; }
        __try {
            logf("tcdump: tc=%p round=%d cur=%p next=%p qsize=%d cap=%d read=%p actType=%u actActor=%p roundB=%d",
                 g_tc,
                 rdv<int>(g_tc, 0x158, -1),
                 rdp(g_tc, 0x68), rdp(g_tc, 0x78),
                 rdv<int>(g_tc, 0x60, -1), rdv<int>(g_tc, 0x50, -1), rdp(g_tc, 0x58),
                 rdv<unsigned int>(g_tc, 0x90, 0), rdp(g_tc, 0xB0),
                 rdv<int>(g_tc, 0x158, -1));
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("tcdump: fault"); }
        return true;
    }
    if (!strcmp(name, "__units_pos__")) {   // 2026-12-13：实时单位位置（TO_Tile）——统一数据源
        if (!g_tc) { logf("uunits: no tc"); return true; }
        __try {
            const void* scene  = rdp(g_tc, off::TC_Scene);
            const void* sub    = rdp(scene, off::Scene_Sub);
            const void* holder = rdp(sub, off::Sub_Holder);
            const void* list   = rdp(holder, off::Holder_List);
            uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
            const void* data = rdp(list, off::List_Data);
            int n = 0;
            for (uint32_t i = 0; data && i < count && n < 100; ++i) {
                const void* ch = rdp(data, i * sizeof(void*));
                if (!ch) continue;
                const void* tobj = rdp(ch, off::Ch_TObj);
                if (!tobj) continue;
                // 2026-12-13：不过滤 link（地形/装饰也可能是 list 成员，link 不指回自己）——用 link= 标记
                int linkok = (rdp(tobj, off::TO_Char) == ch) ? 1 : 0;
                char nm[64] = {0};
                host_name_of((void*)ch, nm, sizeof(nm));
                logf("uunit: who=%p name='%s' team=%d kind=%d x=%d y=%d hp=%d dead=%d link=%d",
                     ch, nm, (int)rdv<short>(ch, off::Ch_Team, -1), rdv<int>(ch, off::Ch_Kind, -1),
                     rdv<int>(tobj, off::TO_Tile, 0), rdv<int>(tobj, off::TO_Tile + 4, 0),
                     rdv<int>(ch, off::Ch_HP, -1), (int)rdv<unsigned char>(ch, off::Ch_Dead, 0), linkok);
                ++n;
            }
            logf("uunits: count=%d", n);
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("uunits: fault"); }
        return true;
    }
    if (!strcmp(name, "__map_cells__")) {   // 2026-12-13：TacticsGrid 占据位图（格子可走性）
        // 依据 terrain-analyst 逆向（buildid 27215874）：Character+0x80 = TacticsGrid*；
        // grid+0xB8/+0xBC = 宽高；+0xD0 = u8 位图（1=不可站）；+0xD8 = 位图宽。
        if (!g_tc) { logf("mapcells: no tc"); return true; }
        __try {
            const void* ch = (const void*)rdp(g_tc, off::TC_CurActor);
            if (!ch) {
                const void* scene  = rdp(g_tc, off::TC_Scene);
                const void* sub    = rdp(scene, off::Scene_Sub);
                const void* holder = rdp(sub, off::Sub_Holder);
                const void* list   = rdp(holder, off::Holder_List);
                const void* data   = rdp(list, off::List_Data);
                ch = data ? rdp(data, 0) : nullptr;
            }
            const void* grid = ch ? rdp(ch, 0x80) : nullptr;
            if (!grid) { logf("mapcells: no grid"); return true; }
            int gw = rdv<int>(grid, 0xB8, 0), gh = rdv<int>(grid, 0xBC, 0);
            int bw = rdv<int>(grid, 0xD8, gw);
            const unsigned char* bmap = (const unsigned char*)rdp(grid, 0xD0);
            if (!bmap || gw <= 0 || gh <= 0 || gw > 32 || gh > 32) { logf("mapcells: bad grid"); return true; }
            logf("mapcells: w=%d h=%d bw=%d", gw, gh, bw);
            for (int y = 0; y < gh; ++y) {
                char row[40] = {0};
                for (int x = 0; x < gw && x < 32; ++x) row[x] = (bmap[y * bw + x] ? '1' : '0');
                logf("mapcells: row y=%d %s", y, row);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("mapcells: fault"); }
        return true;
    }
    // 2026-12-14：MoveAbility 虚槽 15（基类实现 RVA 0x38420）= 该 ability 的合法目标格集合。
    // 依据：vtable[15]（MoveAbility 0x114DBA8+0x78）；AI 决策 0x8C3840 在 0x8C394B 同姿势调用。
    // 出参 {u32 cap,u32 size,u64* data}，元素 x | (y<<32)；必须走虚表、必须用 exe 分配器 free。
    if (!strcmp(name, "__move_cells__")) {
        if (!g_tc) { logf("movecells: no tc"); return true; }
        __try {
            void* actor = (void*)rdp(g_tc, off::TC_CurActor);
            if (!actor) { logf("movecells: no actor"); return true; }
            void* ab = (void*)rdp(actor, 0xD0);
            if (!ab) { logf("movecells: no ability (char+0xD0=null)"); return true; }
            if (!rdp(ab, 0x10) || !rdp(ab, 0x20)) {
                logf("movecells: ability not ready (battle=%p grid=%p)", rdp(ab, 0x10), rdp(ab, 0x20));
                return true;
            }
            const void* tobj = rdp(actor, off::Ch_TObj);
            int x = tobj ? rdv<int>(tobj, off::TO_Tile, 0) : 0;
            int y = tobj ? rdv<int>(tobj, off::TO_Tile + 4, 0) : 0;
            struct CellVec { unsigned cap; unsigned size; unsigned long long* data; } out = { 0, 0, nullptr };
            unsigned long long origin = (unsigned long long)(unsigned)x
                | ((unsigned long long)(unsigned)y << 32);
            void** vt = *(void***)ab;
            void* slot15 = vt[15];
            logf("movecells: actor=%p ab=%p vt=%p slot15=%p origin=(%d,%d)",
                actor, ab, vt, slot15, x, y);
            ((void* (__fastcall*)(void*, void*, unsigned long long))slot15)(ab, &out, origin);
            logf("movecells: n=%u", out.size);
            for (unsigned i = 0; i < out.size && i < 400; ++i) {
                int cx = (int)(out.data[i] & 0xffffffffu);
                int cy = (int)(out.data[i] >> 32);
                logf("movecell: %d %d", cx, cy);
            }
            if (out.data) {
                unsigned long long base = (unsigned long long)(hc_game_base());
                ((void(__fastcall*)(void*))(base + RVA_CRT_FREE))(out.data);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("movecells: fault"); }
        return true;
    }
    if (!strcmp(name, "__ai_action__")) {   // 2026-12-13：直调 ApplyTurnAction（g_selfCall 放行 freeze）
        __try {
        unsigned long long base = (unsigned long long)(hc_game_base());
        if (!base || !g_tc) { logf("ai_action: no base/tc"); return true; }
        // 2026-12-13：命令 id——同 id 重复投递只执行一次（mewctl 重写重投时不会双执行）
        const char* id = lines[1][0] ? lines[1] : "";
        if (id[0] && !strcmp(id, g_lastAiId)) { logf("ai_action: dup id=%s", id); return true; }
        void* actor = (void*)rdp(g_tc, off::TC_CurActor);
        if (!actor) { logf("ai_action: no actor"); return true; }
        const char* kind = lines[2][0] ? lines[2] : "";
        int k = -1;
        if (!strcmp(kind, "move")) k = 0;
        else if (!strcmp(kind, "attack")) k = 1;
        else if (!strcmp(kind, "skill")) k = 2;
        else if (!strcmp(kind, "end")) k = 3;
        if (k < 0) { logf("ai_action: unknown kind '%s'", kind); return true; }
        int tx = 0, ty = 0;
        char sk[64] = {0};
        if (k == 2) {
            if (lines[3][0]) strcpy_s(sk, lines[3]);
            if (lines[4][0]) sscanf_s(lines[4], "%d", &tx);
            if (lines[5][0]) sscanf_s(lines[5], "%d", &ty);
        } else if (k == 0 || k == 1) {
            if (lines[3][0]) sscanf_s(lines[3], "%d", &tx);
            if (lines[4][0]) sscanf_s(lines[4], "%d", &ty);
        }
        // 2026-12-14：第 5/6 参数 "0" = 动作后不自动 endTurn（一回合可移动+攻击）。
        // move/attack: lines[5]；skill: lines[6]。
        g_extAutoEnd = true;
        if (k == 2) { if (lines[6][0]) g_extAutoEnd = strcmp(lines[6], "0") != 0; }
        else { if (lines[5][0]) g_extAutoEnd = strcmp(lines[5], "0") != 0; }
        // 2026-12-13：attack 目标在命令时刻校验——目标格必须有存活的 team2 敌人（可能已死/移动/重建）；
        // 没有就拒绝（客户端换目标），避免白提交后 fail。
        if (k == 1) {
            bool found = false;
            __try {
                const void* scene  = rdp(g_tc, off::TC_Scene);
                const void* sub    = rdp(scene, off::Scene_Sub);
                const void* holder = rdp(sub, off::Sub_Holder);
                const void* list   = rdp(holder, off::Holder_List);
                uint32_t count = rdv<uint32_t>(list, off::List_Count, 0);
                const void* data = rdp(list, off::List_Data);
                for (uint32_t i = 0; data && i < count; ++i) {
                    const void* ch = rdp(data, i * sizeof(void*));
                    if (!ch) continue;
                    const void* tobj = rdp(ch, off::Ch_TObj);
                    if (!tobj || rdp(tobj, off::TO_Char) != ch) continue;
                    if ((int)rdv<short>(ch, off::Ch_Team, -1) != 2) continue;
                    if (rdv<unsigned char>(ch, off::Ch_Dead, 0)) continue;
                    if (rdv<int>(ch, off::Ch_HP, 0) <= 0) continue;
                    if (rdv<int>(tobj, off::TO_Tile, 0) == tx && rdv<int>(tobj, off::TO_Tile + 4, 0) == ty) { found = true; break; }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (!found) { logf("ai_action: no target at %d,%d", tx, ty); return true; }
        }
        int curX = 0, curY = 0;
        {
            const void* tobj = rdp(actor, off::Ch_TObj);
            if (tobj) { curX = rdv<int>(tobj, off::TO_Tile, 0); curY = rdv<int>(tobj, off::TO_Tile + 4, 0); }
        }
        int dx = (tx > curX) - (tx < curX);
        int dy = (ty > curY) - (ty < curY);
        unsigned char ta[0x88];
        const void* abil = nullptr;
        if (k == 3) {
            ta_make(ta, 3, nullptr, 0, 0, 0, 0, actor, 0x226);
        } else {
            if (k == 0) abil = rdp(actor, 0xD0);
            else if (k == 1) abil = rdp(actor, 0xD8);
            else if (k == 2) abil = find_skill_by_name(actor, sk);
            if (!abil) { logf("ai_action: no ability kind=%d sk='%s'", k, sk); return true; }
            unsigned t04 = (k == 0) ? g_lastMoveTa04 : (g_lastTa04 ? g_lastTa04 : 0x226);
            ta_make(ta, 2, abil, tx, ty, dx, dy, actor, t04);
        }
        // 2026-12-13：SubmitAction 入队（TurnControl 弹队列 → apply → 推进回合）；
        // apply 层用 token 匹配放行（freeze 只丢 AI 的动作）。
        g_extTok.type = (k == 3) ? 3u : 2u;
        g_extTok.actor = actor;
        g_extTok.ability = abil;
        g_extTok.tx = (k == 3) ? 0 : tx;
        g_extTok.ty = (k == 3) ? 0 : ty;
        g_extTok.valid = true;
        g_extTokAt = GetTickCount();
        g_extSelfCall = true;
        __try { ((void(__fastcall*)(void*, void*))(base + 0x9017E0))(g_tc, ta); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("ai_action: submit fault"); }
        g_selfCall = false;
        if (id[0]) strcpy_s(g_lastAiId, id);   // 2026-12-13：提交成功后才记 id（被拒时允许重投）
        logf("ai_action: direct kind=%d target=%d,%d ability=%p id=%s auto_end=%d", k, tx, ty, abil, id, (int)g_extAutoEnd);
        } __except (EXCEPTION_EXECUTE_HANDLER) { logf("ai_action: outer fault"); }
        return true;
    }
    if (!strcmp(name, "__brain_watch__")) {   // 2026-12-11：自动暂停——命中动作后冻结
        g_watchKind = 0; g_watchVal[0] = 0; g_watchType = 0;
        const char* kind = lines[1];
        if (!strcmp(kind, "skill") && lines[2][0]) { g_watchKind = 1; strcpy_s(g_watchVal, lines[2]); }
        else if (!strcmp(kind, "type") && lines[2][0]) { g_watchKind = 2; sscanf_s(lines[2], "%d", &g_watchType); }
        else if (!strcmp(kind, "actor") && lines[2][0]) { g_watchKind = 3; strcpy_s(g_watchVal, lines[2]); }
        logf("brain_watch: kind=%d val='%s' type=%d", g_watchKind, g_watchVal, g_watchType);
        return true;
    }
    if (!strcmp(name, "__brain_resume__")) {   // 2026-12-11：解除暂停/监听
        g_aiMode = 0;
        g_aiModeActor = nullptr;
        g_watchKind = 0; g_watchVal[0] = 0; g_watchType = 0;
        logf("brain_resume: cleared mode/watch");
        return true;
    }
    return false;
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
        // 2026-12-06：di 结构初解码——+0x90 数值、+0x00 TacticsObject、+0x04/0x30/0x8c/0x9c 待核
        char srccls[96] = {0};
        const void* src = *(const void* const*)di;
        if (src) rtti_name(src, srccls, sizeof(srccls));
        // TacticsObject+0x98 = 来源角色（实测：黑猫普攻→黑猫，CBShoot→警用机器人，碰撞→对方）
        char srcname[64] = {0};
        const void* srcch = src ? *(const void* const*)((const char*)src + 0x98) : nullptr;
        if (srcch) read_wstring((const char*)srcch + 0x290, srcname, sizeof(srcname));
        int v04 = 0, v30 = 0, v8c = 0, v90 = 0, v9c = 0;
        {
            const char* p = (const char*)di;
            v04 = *(const int*)(p + 0x04);
            v30 = *(const int*)(p + 0x30);
            v8c = *(const int*)(p + 0x8c);
            v90 = *(const int*)(p + 0x90);
            v9c = *(const int*)(p + 0x9c);
        }
        _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                    "\"who\":\"%p\",\"tname\":\"%s\",\"team\":%d,\"kind\":%d,\"hp\":%d,\"sh\":%d,\"mhp\":%d,"
                    "\"src\":\"%s\",\"src_name\":\"%s\",\"src_ch\":\"%p\",\"v04\":%d,\"v30\":%d,\"v8c\":%d,\"v90\":%d,\"v9c\":%d,\"di\":\"%s\"",
                    self, nm, team, kind, hp, sh, mhp, srccls, srcname, srcch, v04, v30, v8c, v90, v9c, hex);
        dump_json("damage", extra);
    }
    if (g_dmgOrig) g_dmgOrig(self, di);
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

// 2026-12-07：游戏内 UI 点击（客户区像素坐标）——用于升级界面选卡、商店购买。
static void click_client(int x, int y) {
    HWND h = find_game_hwnd();
    if (!h) { logf("click: no game window"); return; }
    {
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        DWORD fgTid = fg ? GetWindowThreadProcessId(fg, &fgPid) : 0;
        DWORD myTid = GetCurrentThreadId();
        bool attached = (fgTid && fgTid != myTid && AttachThreadInput(myTid, fgTid, TRUE));
        SetForegroundWindow(h);
        Sleep(60);
        if (attached) AttachThreadInput(myTid, fgTid, FALSE);
    }
    POINT pt = { x, y };
    ClientToScreen(h, &pt);
    SetCursorPos(pt.x, pt.y);
    Sleep(40);
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE; in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].type = INPUT_MOUSE; in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof(INPUT));
    Sleep(60);
    logf("click: client=(%d,%d) screen=(%d,%d)", x, y, pt.x, pt.y);
}

// 客户区尺寸：外部用截图/比例定位点击目标。
static void report_client_size() {
    HWND h = find_game_hwnd();
    if (!h) { logf("click: no game window"); return; }
    RECT rc = {0};
    GetClientRect(h, &rc);
    logf("client: w=%ld h=%ld", rc.right - rc.left, rc.bottom - rc.top);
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

static bool g_cmdInFlight = false;

// 直接调 ExecuteCommand（不按键、不抢前台）：命令行以 '!' 开头走这里。
// 需要自己构造合法的 std::string：<=15 字节用 SSO，更长就挂堆缓冲（缓冲故意不释放，
// 避免游戏内部还持有引用时被 free）。
// 2026-12-15：`!` 前缀与 `__exec__` 统一走同一个机制化通道（g_debugConsole + ExecuteCommand 0xA37CF0）。
// 旧的 g_consoleObj/hook_console(0xA0F910) 路径早就捕不到对象（该 hook 因签名未验证被跳过），删掉。
static bool exec_direct(const char* s) {
    if (!s || !*s) return false;
    exec_console_line(s);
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
static bool scan_cats_ecs();   // 2026-12-09：ECS 表直读版（定义在 build_housecat_map_ecs 之后）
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
        if (!scan_cats_ecs()) scan_cats();   // 2026-12-09：先试 ECS 表直读（毫秒），失败回退全扫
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
    void* con = g_debugConsole;
    if (!con) { logf("console object not captured yet"); return; }
    const char* path = mp("run\\console_strings.txt");
    FILE* f = nullptr;
    int n = 0;
    __try {
        if (fopen_s(&f, path, "wb") == 0 && f) {
            const unsigned char* p = (const unsigned char*)con;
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
// 2026-12-13：按 1.2 实测签名修正——(cat, itemBuf*, defObj*, flag)，之前把 item 当第 2 参、defObj 传 0 会卡死。
typedef void(__fastcall* equip2_fn_t)(void* cat, void* itemBuf, void* defObj, int flag);

// 2026-12-13：改成按 key 找目标猫（走 catMap，不再依赖家园缓存/硬编码名字）。
static void equip_item_by_id(unsigned long long key, const char* itemId, int kind) {
    void* catp = nullptr;
    if (!catdata_lookup(key, &catp)) { logf("equip_item: key=%llu not found", key); return; }
    uintptr_t cat = (uintptr_t)catp;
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
                if ((uintptr_t)q >= cat && (uintptr_t)q < cat + 0xD00) insideCat = true;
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
    static unsigned char ibuf[0x200];
    memset(ibuf, 0, sizeof(ibuf));
    // 2026-12-13：改用 Equip2Wrap 0xCF1D0（1.3 manifest OK）——内部深拷贝到槽 + 删源，
    // 避免 0xCEDD0 直调的「槽+背包重复引用」。1.2 实测签名 (cat, item, destKind=0, flag=0)。
    logf("equip_item: calling 0xCF1D0 cat=%p item=%p id=%s kind=%d", (void*)cat,
         (void*)found, itemId, kind);
    __try {
        ((void(__fastcall*)(void*, void*, int, int))(base + 0xCF1A0))((void*)cat, (void*)found, 0, 0);
        logf("equip_item: 0xCF1D0 returned");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("equip_item: 0xCF1D0 fault");
    }
    logf("equip_item: call returned");
    static unsigned char b2[0xD10];
    if (mc::read_bytes((const void*)cat, b2, sizeof(b2))) {
        mc::CatInfo ci2;
        mc::read_cat(b2, ci2);
        logf("equip_item: slot now equip=[%s,%s,%s,%s,%s]", ci2.equip[0], ci2.equip[1],
             ci2.equip[2], ci2.equip[3], ci2.equip[4]);
    }
}

// 2026-12-13：整槽复制（0x60 字节）——绕开 Equip2（直调会卡死）。
// 风险：槽里的 item 定义/图标指针会被两只猫共享，引用计数不对；测试期用，长跑别依赖。
static void copy_equip_slot(unsigned long long srcKey, int srcKind, unsigned long long dstKey, int dstKind) {
    void* src = nullptr;
    void* dst = nullptr;
    if (!catdata_lookup(srcKey, &src)) { logf("copy_equip: src key=%llu not found", srcKey); return; }
    if (!catdata_lookup(dstKey, &dst)) { logf("copy_equip: dst key=%llu not found", dstKey); return; }
    if (srcKind < 0 || srcKind > 4 || dstKind < 0 || dstKind > 4) {
        logf("copy_equip: bad kind %d/%d", srcKind, dstKind);
        return;
    }
    unsigned char buf[0x60];
    __try {
        memcpy(buf, (char*)src + 0x9B0 + (uintptr_t)srcKind * 0x60, 0x60);
        memcpy((char*)dst + 0x9B0 + (uintptr_t)dstKind * 0x60, buf, 0x60);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("copy_equip: fault");
        return;
    }
    logf("copy_equip: %llu[%d] -> %llu[%d] ok", srcKey, srcKind, dstKey, dstKind);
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
const UINT_PTR RVA_EQUIP2_WRAP = 0xCF1A0;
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
const UINT_PTR RVA_EQUIP_DRAG = 0x3139B0;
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
        ((void (*)(void*))(base + RVA_INV_REPACK))(inv1);
        logf("refresh_box: 0x%llX repack done inv=%p", (unsigned long long)RVA_INV_REPACK, inv1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("refresh_box: 0x%llX fault", (unsigned long long)RVA_INV_REPACK); }
    return false;
}

// 2026-12-03 19:1x：ItemStore 全局解析（defobj 路结论；0x359930 用 [0x1403E6C0]，
// defobj 报告写 *(0x13FE6C0)，两者都打印对比，先信 0x13FE6C0）。
static void* g_gamePtr = nullptr;
static void* g_storePtr = nullptr;
static void resolve_store() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    g_gamePtr = nullptr; g_storePtr = nullptr;
    __try { g_gamePtr = *(void**)(base + SLOT_GAME_PTR); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { g_storePtr = *(void**)(base + 0x1402880); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    // 2026-12-08 1.2：旧 0x13FE6C0 → 0x1402880（+0x6000；25 处 +0x188 引用一致）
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
        ((void (*)(void*, ScanVec*, int, void*))(base + RVA_STORE_ENUM))(g_storePtr, &vec1, group, filter1);
        logf("store_scan: group=%d size=%d cap=%d data=%p", group, vec1.size, vec1.cap, vec1.data);
        for (int i = 0; i < vec1.size && i < 40; i++) {
            void* item1 = vec1.data[i];
            if (!item1) continue;
            unsigned long long k1 = *(unsigned long long*)((char*)item1);
            char nm1[48] = {0};
            mc::read_string((char*)item1 + 8, nm1, sizeof(nm1));
            logf("store_scan: g%d[%d] item=%p key=%llu name=%s", group, i, item1, k1, nm1);
        }
        if (vec1.data) ((void (*)(void*))(base + RVA_CRT_FREE))(vec1.data);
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
        ((void (*)(void*, ScanVec*, int, void*))(base + RVA_STORE_ENUM))(g_storePtr, &vec1, group, filter1);
        for (int i = 0; i < vec1.size && i < 4096; i++) {
            void* it1 = vec1.data[i];
            if (!it1) continue;
            if (*(unsigned long long*)((char*)it1) == key) { item1 = it1; break; }
        }
        logf("equip_key: group=%d size=%d found=%p", group, vec1.size, item1);
        if (vec1.data) ((void (*)(void*))(base + RVA_CRT_FREE))(vec1.data);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("equip_key: enum fault"); return; }
    if (!item1) { logf("equip_key: key=%llu not found", key); return; }
    char nm1[48] = {0};
    mc::read_string((char*)item1 + 8, nm1, sizeof(nm1));
    // 2026-12-03 19:39 实测：memset(0)+0x5EC60(local,item) 后 local+8 名字乱码、0xCEDD0 fault。
    // 0x5EC60 的 dst 需要合法默认 item 结构（非全 0）。改为直接传 store item：
    // 0xCEDD0 内部自己 0x5EC60(slot,defObj) 深拷贝到合法槽，0xCF1D0 之后 0x2EFC30 删源（预期）。
    logf("equip_key: cat=%p item=%p key=%llu name=%s -> 0xCF1D0 (direct)", g_lastCat, item1, key, nm1);
    __try {
        ((void (*)(void*, void*, int, int))(base + RVA_EQUIP2_WRAP))((void*)g_lastCat, item1, 0, 0);
        logf("equip_key: 0xCF1D0 returned");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("equip_key: 0xCF1D0 fault"); }
    refresh_box_by_key(key);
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
        void* game1 = ((void* (*)(void*))(base + 0x95310))(csel1);
        if (!game1) { logf("switch_cat: no game"); return; }
        unsigned int n1 = *(unsigned int*)((char*)game1 + 0x5BC);
        unsigned long long* keys1 = *(unsigned long long**)((char*)game1 + 0x5C0);
        if (n1 == 0 || !keys1) { logf("switch_cat: empty cat list"); return; }
        int idx1 = *(int*)((char*)csel1 + 0x78);
        int k1 = ((idx1 + delta) % (int)n1 + (int)n1) % (int)n1;
        unsigned long long key1 = keys1[k1];
        logf("switch_cat: sel=%p n=%u idx=%d delta=%d -> k=%d key=%llu", csel1, n1, idx1, delta, k1, key1);
        ((void (*)(void*, unsigned long long))(base + RVA_CATSEL_WRITE))(csel1, key1);
        logf("switch_cat: done [0x88]=%llu [0x78]=%d",
             *(unsigned long long*)((char*)csel1 + 0x88), *(int*)((char*)csel1 + 0x78));
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("switch_cat: fault"); }
}

static bool hc_valid(void* hc, int key);
static void* find_housecat(int key, bool rebuild);
static void* find_room_by_name(const char* name);
// 2026-12-03 21:4x：P3 批量移动（写 HouseCat+0xE8）+ 撤销快照 + 批量标记（写 CatData+0x38）。
static struct { unsigned long long key; void* hc; void* oldRoom; } g_moveUndo[256];
static int g_moveUndoN = 0;
static void move_cats(const char* keysCsv, int refKey, void* roomOverride = nullptr, const char* roomName = nullptr) {
    void* refHc = nullptr;
    void* room = roomOverride;
    if (!room && roomName && roomName[0]) room = find_room_by_name(roomName);
    if (roomOverride || (roomName && roomName[0])) {
        // 2026-12-13：按名字找房间；找不到就拒绝（不再缓存/直调游戏指针）。
        if (!room) { logf("move_cats: room '%s' not found", roomName ? roomName : ""); return; }
        // 2026-12-13：面板点房间拿到的指针可能已失效（跨帧缓存/场景切换）——写进 HouseCat
        // 会让游戏渲染/房间逻辑崩（社区反馈「批量移动闪退」）。vtable 校验不过就拒绝。
        unsigned long long base = (unsigned long long)hc_game_base();
        bool ok = false;
        __try { ok = base && *(unsigned long long*)room == base + 0xF2EB40; }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        if (!ok) { logf("move_cats: invalid room ptr %p, abort", room); return; }
        logf("move_cats: begin keys=%s room=%p", keysCsv, room);
    }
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
    unsigned long long base = (unsigned long long)hc_game_base();
    void* game1 = *(void**)(base + SLOT_GAME_PTR);
    if (!game1) { logf("mark_cats: no game"); return; }
    void* catMap = *(void**)((char*)game1 + 0x598);
    if (!catMap) catMap = g_catMapFromGame;   // 2026-12-08：game1 全局失效时用游戏调用缓存
    if (!catMap) { logf("mark_cats: no catmap"); return; }
    char buf[4096]; strcpy_s(buf, keysCsv);
    char* ctx = nullptr; char* tok = strtok_s(buf, ",", &ctx);
    int n = 0;
    while (tok) {
        int k = atoi(tok);
        void* cat = ((void* (*)(void*, unsigned long long))(base + 0xDC0E0))(catMap, (unsigned long long)k);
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

// 2026-12-13：CatData 字段写入（友方配置实验）。用法：__cat_set__ <key> <field> <value>
//   field: stat.str|dex|con|int|spd|cha|lck / growth.<s> / inj.<s> / injclear /
//          level / class(std::string ≤15) / passive1|passive2(std::string ≤15) / name(wstring ≤7) /
//          mut.<entry 0-13>（部件条目 +0x18 写变异 id）/ texture（条目 0 +0x00）/
//          move（默认移动技能名）/ skill1-4（主动技能槽 +0x810+0x20*n）/ equip.<kind 0-4>（装备名）
// 只走「按 key 找 CatData」（0xDC110，与 mark_cats 同路径）；装备/技能不在这里直写（走 equip/bind）。
// 写字段直接落 CatData，游戏进战斗装场时按注册表 key 取同一对象——这是「地图界面改内存」的前提。
static bool catdata_lookup(unsigned long long key, void** outCat) {
    *outCat = nullptr;
    unsigned long long base = (unsigned long long)hc_game_base();
    if (!base) return false;
    void* game1 = *(void**)(base + SLOT_GAME_PTR);
    void* catMap = game1 ? *(void**)((char*)game1 + 0x598) : nullptr;
    if (!catMap) catMap = g_catMapFromGame;   // game1 全局失效时用游戏调用缓存
    if (!catMap) return false;
    __try { *outCat = ((void* (*)(void*, unsigned long long))(base + 0xDC0E0))(catMap, key); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *outCat = nullptr; }
    return *outCat != nullptr;
}

static int cat_stat_index(const char* s) {
    static const char* names[7] = {"str", "dex", "con", "int", "spd", "cha", "lck"};
    for (int i = 0; i < 7; ++i) if (!strcmp(s, names[i])) return i;
    return -1;
}

static void write_sso_string(void* cat, uintptr_t off, const char* s) {
    size_t len = strlen(s);
    if (len > 15) len = 15;
    memcpy((char*)cat + off, s, len);
    *((char*)cat + off + len) = 0;
    *(unsigned long long*)((char*)cat + off + 0x10) = len;
    *(unsigned long long*)((char*)cat + off + 0x18) = 0xF;
}

static void write_sso_wstring(void* cat, uintptr_t off, const char* utf8) {
    wchar_t w[16] = {0};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 7);   // 最多 7 个 wchar，SSO 安全
    if (n <= 0) return;
    if (n > 7) n = 7;
    w[n] = 0;
    memcpy((char*)cat + off, w, (size_t)(n + 1) * sizeof(wchar_t));
    *(unsigned long long*)((char*)cat + off + 0x10) = (unsigned long long)n;
    *(unsigned long long*)((char*)cat + off + 0x18) = 7;
}

// 2026-12-13：写 std::string，长串（>15）走堆分配（malloc cap+1；游戏析构时同 CRT free）。
static void write_string_any(void* cat, uintptr_t off, const char* s) {
    char* p = (char*)cat + off;
    size_t len = strlen(s);
    if (len <= 15) {
        memcpy(p, s, len + 1);
        *(unsigned long long*)(p + 0x10) = len;
        *(unsigned long long*)(p + 0x18) = 0xF;
        return;
    }
    size_t cap = len;
    char* buf = (char*)malloc(cap + 1);
    if (!buf) return;
    memcpy(buf, s, len + 1);
    *(char**)p = buf;
    *(unsigned long long*)(p + 0x10) = len;
    *(unsigned long long*)(p + 0x18) = cap;
}

static void cat_set_field(const char* keyStr, const char* field, const char* value) {
    unsigned long long key = 0;
    void* cat = nullptr;
    if (keyStr && keyStr[0] == '0' && (keyStr[1] == 'x' || keyStr[1] == 'X')) {
        // "0x<hex>" = 直接给 CatData 地址（家园用 cats.json 的 obj 字段；不依赖冒险队伍注册表）
        unsigned long long addr = 0;
        sscanf_s(keyStr, "%llx", &addr);
        cat = (void*)addr;
        if (!cat) { logf("cat_set: bad addr '%s'", keyStr); return; }
    } else {
        if (keyStr && keyStr[0]) sscanf_s(keyStr, "%llu", &key);
        if (!catdata_lookup(key, &cat)) { logf("cat_set: key=%llu not found", key); return; }
    }
    int idx = -1;
    __try {
        if (!strcmp(field, "name")) {
            write_sso_wstring(cat, 0x18, value);
        } else if (!strncmp(field, "stat.", 5)) {
            idx = cat_stat_index(field + 5);
            if (idx >= 0) *(int*)((char*)cat + 0x6F0 + idx * 4) = atoi(value);
        } else if (!strncmp(field, "growth.", 7)) {
            idx = cat_stat_index(field + 7);
            if (idx >= 0) *(int*)((char*)cat + 0x70C + idx * 4) = atoi(value);
        } else if (!strncmp(field, "inj.", 4)) {
            idx = cat_stat_index(field + 4);
            if (idx >= 0) *(int*)((char*)cat + 0x728 + idx * 4) = atoi(value);
        } else if (!strcmp(field, "injclear")) {
            memset((char*)cat + 0x728, 0, 7 * sizeof(int));
        } else if (!strcmp(field, "level")) {
            *(unsigned int*)((char*)cat + 0xC30) = (unsigned int)atoi(value);
        } else if (!strcmp(field, "class")) {
            write_sso_string(cat, 0xC10, value);
        } else if (!strcmp(field, "passive1")) {
            write_sso_string(cat, 0x910, value);
        } else if (!strcmp(field, "passive2")) {
            write_sso_string(cat, 0x938, value);
        } else if (!strncmp(field, "mut.", 4)) {
            int e = atoi(field + 4);
            if (e < 0 || e >= 14) { logf("cat_set: bad mut entry '%s'", field); return; }
            *(int*)((char*)cat + 0x78 + (uintptr_t)e * 0x54 + 0x18) = atoi(value);
        } else if (!strcmp(field, "texture")) {
            *(int*)((char*)cat + 0x78) = atoi(value);
        } else if (!strcmp(field, "attack")) {
            write_string_any(cat, 0x7F0, value);   // 基础攻击（职业 attack_pool）
        } else if (!strcmp(field, "move")) {
            if (strlen(value) > 15) { logf("cat_set: move name >15 '%s'", value); return; }
            write_sso_string(cat, 0x7D0, value);
        } else if (!strncmp(field, "skill", 5)) {
            int n = atoi(field + 5);
            if (n < 1 || n > 4) { logf("cat_set: bad skill slot '%s'", field); return; }
            if (strlen(value) > 15) { logf("cat_set: skill name >15 '%s'", value); return; }
            write_sso_string(cat, 0x7F0 + (uintptr_t)n * 0x20, value);
        } else if (!strncmp(field, "equip.", 6)) {
            int kind = atoi(field + 6);
            if (kind < 0 || kind > 4) { logf("cat_set: bad equip kind '%s'", field); return; }
            if (strlen(value) > 15) { logf("cat_set: equip name >15 '%s'", value); return; }
            write_sso_string(cat, 0x9B0 + (uintptr_t)kind * 0x60 + 0x08, value);
        } else {
            logf("cat_set: unknown field '%s'", field);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("cat_set: write fault key=%llu field=%s", key, field);
        return;
    }
    logf("cat_set: key=%llu %s='%s' ok", key, field, value);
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
    ((void(__fastcall*)(void*, int, int, void*))(base + RVA_EQUIPWRAP))((void*)cat, kind, 0, nullptr);
    logf("unequip_cur: cleared (EquipWrap handles item return)");
    // 2026-12-03 19:1x：按 item key 刷新 box（照抄 0x35CE80 的 0x35D63B..0x35D667）。
    // 旧版按 owner==cat / kind 匹配已作废：Box+0x18 是 item 指针；Box+0x58 才是 item key。
    {
        unsigned long long itemKey1 = *(unsigned long long*)(backup + 0x00);
        logf("unequip_cur: refresh itemKey=%llu", itemKey1);
        refresh_box_by_key(itemKey1);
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
    ((void(__fastcall*)(void*, void*, void*, int))(base + 0xCEDA0))((void*)cat, buf, defObj, 1);
    logf("equip_test: returned");
}

// 2026-12-03 18:40：穿装备——0xCEDD0(cat, &outBuf, defObj=背包物品实例, flag=0)。
// 2026-12-06：仓库/垃圾桶探针——dump g_invPtr 前 0x200 字节（hex），找回物品链偏移。
// 控制台命令 __invdump__ 触发（console_cmd.txt 直接执行，不靠键盘注入）。
static void dump_inv_ptr() {
    if (!g_invPtr) { logf("invdump: g_invPtr null（先手动放/取一次物品让 hook_ins1 学到）"); return; }
    char hex[2048];
    int at = 0;
    for (int i = 0; i < 0x200; i++) {
        unsigned char b = 0;
        mc::read_bytes((const char*)g_invPtr + i, &b, 1);
        at += _snprintf_s(hex + at, sizeof(hex) - at, _TRUNCATE, "%02x", b);
    }
    char ex[2300];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE, "\"inv\":\"%p\",\"hex\":\"%s\"", g_invPtr, hex);
    dump_json("invdump", ex);
    logf("invdump inv=%p", g_invPtr);
}

// 2026-12-06 23:2x：家园仓库 + 垃圾桶读取（1.2）。静态槽 1.1 是 0x13C7560，1.2 = 0x13FE6C0。
// Inventory 有 5 个容器区（析构 0x3DFAB0 显示 5 组，各区间隔 0x40）：
//   +0x00 sentinel、+0x08 size、+0x10 table、+0x28 mask。
// 实测（2026-12-06 23:3x）：+0x80 = 仓库（107 件，含 4 件任务物品，UI 只显示 103）、
//   +0xC0 = 垃圾桶（2 件）；+0x40/+0x100/+0x140 空。
// 节点 +0x00 next、+0x10 slot、+0x20 name(std::string，cap@+0x18，SSO≤15)、+0x6C inst。
// 输出 run\storage.json；dump 事件记 warehouse/trash 两个 count。
const UINT_PTR SLOT_STORAGE = 0x1402880;   // 2026-12-21：27557204（27388741 0x1402880；-0x1DC0；字段分布逐项一致）
static int dump_container(FILE* f, void* g, int off, const char* name, bool first) {
    unsigned char hdr[0x30];
    if (!mc::read_bytes((char*)g + off, hdr, sizeof(hdr))) return -1;
    void* sentinel = *(void**)hdr;
    unsigned long long size = *(unsigned long long*)(hdr + 0x08);
    unsigned long long mask = *(unsigned long long*)(hdr + 0x28);
    if (!first) fprintf(f, ",");
    fprintf(f, "{\"name\":\"%s\",\"off\":%d,\"size\":%llu,\"mask\":%llu,\"items\":[",
            name, off, size, mask);
    int n = 0;
    if (sentinel) {
        void* cur = nullptr;
        mc::read_bytes(sentinel, &cur, 8);
        while (cur && cur != sentinel && n < 500) {
            unsigned char d[0x80];
            if (!mc::read_bytes(cur, d, sizeof(d))) break;
            unsigned int slot = *(unsigned int*)(d + 0x10);
            unsigned int inst = *(unsigned int*)(d + 0x6C);
            unsigned long long cap = *(unsigned long long*)(d + 0x38);
            char nm[64] = {0};
            if (cap > 15) {
                void* sp = *(void**)(d + 0x20);
                if (sp) mc::read_bytes(sp, nm, 48);
            } else {
                memcpy(nm, d + 0x20, 32);
                nm[32] = 0;
            }
            for (int i = 0; i < 63; i++) { if (nm[i] == 0) break; if ((unsigned char)nm[i] < 0x20) nm[i] = '?'; }
            fprintf(f, "%s{\"slot\":%u,\"name\":\"%s\",\"inst\":%u}", n ? "," : "", slot, nm, inst);
            mc::read_bytes(cur, &cur, 8);
            n++;
        }
    }
    fprintf(f, "]}");
    return n;
}

static void dump_storage() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    void* g = nullptr;
    if (!mc::read_bytes((const void*)(base + SLOT_STORAGE), &g, sizeof(g)) || !g) {
        logf("storage: G null (slot 0x%llX)", (unsigned long long)SLOT_STORAGE);
        return;
    }
    const char* path = mp("run\\storage.json");
    FILE* f = fopen(path, "w");
    if (!f) { logf("storage: fopen failed"); return; }
    fprintf(f, "{\"G\":\"%p\",\"containers\":[", g);
    int wh = dump_container(f, g, 0x80, "warehouse", true);
    int tr = dump_container(f, g, 0xC0, "trash", false);
    dump_container(f, g, 0x40, "slotA", false);
    dump_container(f, g, 0x100, "slotD", false);
    dump_container(f, g, 0x140, "slotE", false);
    fprintf(f, "]}\n");
    fclose(f);
    char ex[128];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                "\"warehouse\":%d,\"trash\":%d,\"file\":\"run/storage.json\"", wh, tr);
    dump_json("storage", ex);
    logf("storage: dumped warehouse=%d trash=%d", wh, tr);
}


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
    ((void(__fastcall*)(void*, void*, void*, int))(base + 0xCEDA0))((void*)cat, buf, g_lastInvItem, 0);
    logf("equip_apply: returned");
}

// 观测：物品「归属/入包」候选函数，看手动卸下时到底谁被调用。
// 背包容器对象（inv）：手动卸下时由游戏传进 0x2E13F0。
// 一旦观测到就缓存——之后程序化卸下直接用它，不用再猜。

static void* g_ins1Orig = nullptr;
static void __fastcall hook_ins1(void* inv, void* item, int container, long long key) {
    // 2026-12-06：删掉 _snprintf_s 栈回溯观测——它在卸下时崩（CRT 0xA7254，movdqa 栈对齐）。
    char nm[48] = {0};
    if (item) mc::read_string((char*)item + 0x08, nm, sizeof(nm));
    logf("ins1 inv=%p item=%p container=%d key=%lld name=%s", inv, item, container, key, nm);
    if (inv) g_invPtr = inv;
    if (item) g_lastInvItem = item;   // 2026-12-03：穿装备的 defObj（独立物品实例）
    __try {
        ((void(__fastcall*)(void*, void*, int, long long))g_ins1Orig)(inv, item, container, key);
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("ins1 orig fault"); }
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

// 2026-12-03 17:55：枚举装备界面的格子（count=+0xAC，array=+0xB0）。
// 2026-12-15：改用 g_inv（hook_af 每帧缓存 InventoryScreen2）；box 数组就在 Inv+0xAC/Inv+0xB0（实测 5 box）。
static void dump_screen_boxes(const char* tag) {
    void* host = g_inv;
    if (!host) { logf("%s: no screen (open backpack first)", tag); return; }
    // 2026-12-03 18:26：打印当前猫 5 个槽 item 的实例 key（item+0x54），用于和 box key 对比。
    if (g_lastCat) {
        for (int k = 0; k < 5; k++) {
            unsigned int ik = 0;
            mc::read_bytes((const void*)((uintptr_t)g_lastCat + 0x9B0 + (uintptr_t)k * 0x60 + 0x54), &ik, 4);
            logf("%s: cat_slot[%d] itemkey=%u", tag, k, ik);
        }
    }
    __try {
        int cnt = *(int*)((char*)host + 0xAC);
        void** arr = *(void***)((char*)host + 0xB0);
        logf("%s: screen=%p boxes=%d", tag, host, cnt);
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

// 场景探针：1.2 屏幕对象按需创建，改读 tick 信号（scene_now）+ HouseInventory 槽，写 scene_state.json。
static const char* scene_now();   // 定义在 scene_watch 前
static void probe_scene() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    auto qw = [](uintptr_t a) -> unsigned long long {
        unsigned long long v = 0;
        mc::read_bytes((const void*)a, &v, 8);
        return v;
    };
    unsigned long long house = qw(base + SLOT_HOUSE_INV_12);
    const char* scene = scene_now();
    char ex[512];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                "\"scene\":\"%s\",\"house\":\"0x%llX\",\"ticks\":{\"house\":%lu,\"equip\":%lu,\"map\":%lu,\"level\":%lu,\"class\":%lu}",
                scene, house, (unsigned long)g_tickHouse, (unsigned long)g_tickEquip,
                (unsigned long)g_tickMap, (unsigned long)g_tickLevel, (unsigned long)g_tickClass);
    dump_json("scene_probe", ex);
    write_scene_state(scene);
    logf("scene_probe %s", ex);
}

// 场景变化（2026-12-06）：1.2 屏幕对象按需创建、旧静态槽失效——改读「各屏幕 update 的最近 tick」。
// 家园 House::update(0x1EE5A0)、装备 InventoryScreen2 slot10(0x35AF00)、地图 MapScreen slot10(0x39E740)、
// 升级 LevelUpScreen slot9(0x392460) 各自在 hook 里刷新时间戳；2 秒内有 tick = 当前屏。
// 战斗另有 g_battleActive（NextTurn/Apply 维护），优先级最高。
static bool ev_alive();
static void* g_lastInv = nullptr;
static void* g_lastMap = nullptr;
static void* g_lastHouse = nullptr;
static const char* scene_now() {
    DWORD now = GetTickCount();
    if (g_battleActive) return "BATTLE";
    // 2026-12-09 21:2x：LEVELUP 判据提到 EVENT 之前——事件结算后 tick 窗口内弹升级界面时，
    // 原来 EVENT 压过 LEVELUP，event_auto 在事件态发 skip/next（21:21 崩溃的直接背景）。
    if (g_tickLevel && now - g_tickLevel <= 2000) return "LEVELUP";
    // 2026-12-15：EVENT 只认活着的 WorldEvent（vptr 有效且未置清理标志 0x4DB），不再用 10 秒 tick 窗口兜
    if (ev_alive()) return "EVENT";
    if (g_tickClass && now - g_tickClass <= 2000) return "CLASS_CHOOSER";
    if (g_tickShop && now - g_tickShop <= 10000) return "SHOP";
    // 2026-12-15：MAP 与 LOADOUT 都看 update tick，但按「谁的新」判 —— 旧写法固定 MAP 优先，
    // 打开背包后 MapScreen 停更、要等 2s 窗口过期才报 LOADOUT（背包已开 2s 后才被识别）；
    // 反过来修成 LOADOUT 优先会让关闭后迟 2s 才回 MAP。取更新更晚的那个（前景屏）。
    {
        bool mapFresh = g_tickMap && now - g_tickMap <= 2000;
        bool equipFresh = g_tickEquip && now - g_tickEquip <= 2000;
        if (equipFresh && (!mapFresh || (long)(g_tickEquip - g_tickMap) > 0)) return "LOADOUT";
        if (mapFresh) return "MAP";
    }
    if (g_tickHouse && now - g_tickHouse <= 2000) return "HOME";
    if (g_tickSavesel && now - g_tickSavesel <= 2000) return "SAVESEL";
    return "OTHER";
}
static void scene_watch() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    auto qw = [](uintptr_t a) -> void* {
        unsigned long long v = 0;
        mc::read_bytes((const void*)a, &v, 8);
        return (void*)v;
    };
    void* house = qw(base + SLOT_HOUSE_INV_12);
    void* invp = nullptr, *mapp = nullptr;
    // 2026-12-09 状态机：每 500ms 写一次 game_state.json（客户端直接读文件，不用发命令）
    static DWORD lastStateWrite = 0;
    DWORD nowMs = GetTickCount();
    if (nowMs - lastStateWrite >= 500) { lastStateWrite = nowMs; state_report(true); }
    // 1.2 旧槽（0x13F9450/0x13E2F70）已失效；先留空，靠 tick 判屏。
    const char* sc = scene_now();
    static char lastScene[16] = {0};
    if (house == g_lastHouse && !strcmp(sc, lastScene)) return;
    g_lastHouse = house;
    strcpy_s(lastScene, sc);
    g_tickSceneChange = GetTickCount();   // 2026-12-09 状态机：场景切换打点（transitioning）
    char ex[256];
    _snprintf_s(ex, sizeof(ex), _TRUNCATE,
                "\"scene\":\"%s\",\"inv\":\"%p\",\"map\":\"%p\",\"house\":\"%p\"", sc, invp, mapp, house);
    dump_json("sceneChange", ex);
    write_scene_state(sc);
    logf("sceneChange -> %s (house=%p ticks h=%lu e=%lu m=%lu l=%lu)", sc, house,
         (unsigned long)g_tickHouse, (unsigned long)g_tickEquip,
         (unsigned long)g_tickMap, (unsigned long)g_tickLevel);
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
    unsigned long long base = (unsigned long long)hc_game_base();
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
        if (*(unsigned long long*)hc != (unsigned long long)hc_game_base() + RVA_VT_HOUSECAT) return false;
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
    unsigned long long base = (unsigned long long)hc_game_base();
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
    unsigned long long base = (unsigned long long)hc_game_base();
    __try {
        void* world = nullptr;
        if (g_lastDrawerThis) {   // 0xF0140 的路径：drawer+0x18 → Entity → +8 → world
            void* entD = *(void**)((char*)g_lastDrawerThis + 0x18);
            if (entD) world = *(void**)((char*)entD + 8);
        }
        if (!world) {
            void* ctx = *(void**)(base + 0x1400D10);   // 2026-12-08 1.2：冒险管理器（旧 0x13FCB50）
            if (!ctx || *(unsigned char*)((char*)ctx + 0x38)) { logf("ecs: no ctx"); return false; }
            void* ent = *(void**)((char*)ctx + 0x18);
            if (!ent) { logf("ecs: ent null"); return false; }
            world = *(void**)((char*)ent + 8);
        }
        if (!world) { logf("ecs: world null"); return false; }
        if (*(unsigned char*)((char*)world + 0x4B0)) { logf("ecs: world busy 0x4B0=%d", (int)*(unsigned char*)((char*)world + 0x4B0)); return false; }
        // 2026-12-08：刷新函数 0x986F10 是 std::map 树操作（反汇编确认），旧值 0x987020 的落点猜测错了 → 调用必 fault。
        // 游戏进家园时自己已刷新组件 store，这里直接读表（去掉调用）；store 空再 fallback。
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

// 2026-12-09：ECS 表直读版猫快照（毫秒级）——替代 scan_cats 的全内存扫（3s）。
// 复用 build_housecat_map_ecs 的 0x44A HouseCat 表；失败/0 只返回 false，由调用方回退全扫。
static bool scan_cats_ecs() {
    static char out[CATS_JSON_CAP];
    static char extra[700];
    ULONGLONG t0 = GetTickCount64();
    if (!build_housecat_map_ecs()) return false;
    int olen = _snprintf_s(out, sizeof(out), _TRUNCATE, "{\"cats\":[");
    if (olen < 0) return false;
    int n = 0;
    for (int i = 0; i < g_hcCount && n < MAX_CATS; ++i) {
        if (!cat_check((uint64_t)g_hcAddrs[i], extra, sizeof(extra))) continue;
        emit_cat((uint64_t)g_hcAddrs[i], extra, out, sizeof(out), olen, n);
        g_catCache[n] = (uint64_t)g_hcAddrs[i];
        ++n;
    }
    if (n <= 0) { logf("cat scan ecs: 0 cats, fallback"); return false; }
    g_catCacheN = n;
    if (olen >= 0 && olen < (int)sizeof(out) - 200) {
        int m = _snprintf_s(out + olen, sizeof(out) - olen, _TRUNCATE,
                            "],\"elapsed_ms\":%llu,\"cache\":false,\"ecs\":true}\n",
                            (unsigned long long)(GetTickCount64() - t0));
        if (m > 0) { olen += m; write_text_file(CATS_JSON, out); strncpy_s(g_catsJson, out, _TRUNCATE); }
    }
    logf("cat scan via ecs, cats=%d, elapsed=%llums", n, (unsigned long long)(GetTickCount64() - t0));
    return true;
}

// ECS 枚举房间：type 0x1D2 = CatPlacementArea（含空房间）；+0x61 != 0 才是真房间。
static void* g_roomAddrs[32];
static int g_roomCount = 0;
static void* g_house = nullptr;
static void enum_rooms_ecs() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    __try {
        void* world = nullptr;
        if (g_lastDrawerThis) {
            void* entD = *(void**)((char*)g_lastDrawerThis + 0x18);
            if (entD) world = *(void**)((char*)entD + 8);
        }
        if (!world) {
            void* ctx = *(void**)(base + 0x1400D10);   // 2026-12-08 1.2：冒险管理器（旧 0x13FCB50）
            if (ctx) {
                void* ent = *(void**)((char*)ctx + 0x18);
                if (ent) world = *(void**)((char*)ent + 8);
            }
        }
        if (!world || *(unsigned char*)((char*)world + 0x4B0)) return;
        void* table = *(void**)((char*)world + 0x20);   // 2026-12-08：同 build_housecat_map_ecs，去掉 0x986F10 调用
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
            if (*(unsigned long long*)comp != base + 0xF2EB40) continue;   // FurnitureGrid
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
    return -1;   // -1 = 未知（0 是「今天生日」，不能混用）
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

// 2026-12-13：设置里「刷新数据」——用发布包自带 python 重跑 house_abilities.py（从最新存档重导），
// 文件 mtime 变化后 load_abilities 会在下一次 house_view 重建时自动重载。只读存档，不写存档。
void refresh_abilities_from_save() {
    char py[MAX_PATH] = {0}, script[MAX_PATH] = {0}, outPath[MAX_PATH] = {0}, cmd[2048] = {0};
    char devRoot[MAX_PATH] = {0};
    _snprintf_s(devRoot, sizeof(devRoot), _TRUNCATE, "%s\\AbyssCatSorter", g_modDir);
    const char* roots[2] = {g_modDir, devRoot};   // 安装版 dll 在 mewobs_mod\AbyssCatSorter；开发版在 mewobs_mod
    for (int i = 0; i < 2; i++) {
        _snprintf_s(py, sizeof(py), _TRUNCATE, "%s\\tools\\python\\python.exe", roots[i]);
        _snprintf_s(script, sizeof(script), _TRUNCATE, "%s\\tools\\house_abilities.py", roots[i]);
        if (GetFileAttributesA(py) != INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA(script) != INVALID_FILE_ATTRIBUTES) break;
        py[0] = 0;
    }
    if (!py[0]) { logf("refresh: python/script not found under %s", g_modDir); return; }
    _snprintf_s(outPath, sizeof(outPath), _TRUNCATE, "%s\\run\\house_abilities.json", g_modDir);
    _snprintf_s(cmd, sizeof(cmd), _TRUNCATE, "\"%s\" \"%s\" --out \"%s\"", py, script, outPath);
    STARTUPINFOA si = {0}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {0};
    if (CreateProcessA(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        logf("refresh: launched house_abilities.py -> %s", outPath);
    } else {
        logf("refresh: CreateProcess failed err=%lu", GetLastError());
    }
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
    unsigned long long base = (unsigned long long)(hc_game_base());
    void* game1 = base ? *(void**)(base + SLOT_GAME_PTR) : nullptr;
    void* catMap = game1 ? *(void**)((char*)game1 + 0x598) : nullptr;
    if (!catMap) catMap = g_catMapFromGame;   // 2026-12-08：game1 全局失效，用游戏调用缓存的 map 兜底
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
    static bool curDayDbg = false;
    if (!curDayDbg) { curDayDbg = true; logf("rebuild: game=%p curDay=%lld", game1, curDay); }
    __try {
        for (int i = 0; i < g_hcCount && n < HOUSE_VIEW_MAX; i++) {
            void* hc = g_hcAddrs[i];
            int key = g_hcKeys[i];
            if (!hc || key <= 0 || !hc_valid(hc, key)) continue;
            HouseViewRow& r = dst[n];
            memset(&r, 0, sizeof(r));
            r.key = key;
            // 2026-12-13：实时判定——本表只遍历 HouseCat（房子里的猫），表内即活；
            // 不再依赖 install 时导出的 house_dead_keys.txt（换档/玩过就会过期，曾误判 15 只）。
            (void)is_dead_key;
            r.alive = 1;
            r.age_days = -1;   // -1 = 未知；有 CatData 生日时填（游戏抽屉显示 = day - birthday）
            r.age_stage = -1;  // -1 = 未知
            void* cat = nullptr;
            if (catMap) cat = ((void* (*)(void*, unsigned long long))(base + 0xDC0E0))(catMap, (unsigned long long)key);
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
                // 2026-12-08：curDay 依赖的 game1 全局（0x1411D90）在 1.2 失效 → 优先用离线 age_keys
                // （run/house_age_keys.txt，存档导出 current_day-birthday，regen_run_data 每次重导）。
                int offAge = age_of_key(key);
                if (curDay > 0 && ci.birthday_day > 0 && ci.birthday_day <= curDay) {
                    int raw_days = (int)(curDay - ci.birthday_day);
                    r.age_days = raw_days;
                    r.age_stage = (raw_days <= 1) ? 0 : (ci.age_stage == 2 ? 2 : 1);   // 1 岁=幼；老=游戏随机状态
                } else if (offAge >= 0) {
                    r.age_days = offAge;
                    r.age_stage = (offAge <= 1) ? 0 : (ci.age_stage == 2 ? 2 : 1);
                } else {
                    r.age_stage = ci.age_stage;   // 无生日/离线数据：退回游戏状态字段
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
    // 2026-12-08：防抖用「上次重建表尝试」时间——不能用 g_hvLastBuild（它每 2 秒被 house_view 刷新，永远 <3s）。
    static DWORD g_hcRebuildAttempt = 0;
    for (;;) {
        // 检查点驱动：每 500ms 读「天数」(game+0x580) 和 game 实例指针；
        // 过夜（day+1）、换档/读档（game 变或任意突变）都触发后台重建。
        // 另保留 120 秒兜底（防漏事件）。全量重建是 sliced，不卡游戏主线程。
        bool force = false;
        for (int i = 0; i < 240; i++) {
            Sleep(500);
            // 2026-12-08：换档后旧 HouseCat 表失效 → house_view 重建 n=0（面板唤不起）。
            // 每 0.5s 检查：家园 UI 活跃、表非空、距上次重建 >3s → 立即重建
            //（checkpoint 的 paused 分支会 continue 重置 120s 计时，不能再等兜底）。
            if (g_hvCount == 0 && g_hcCount > 0 && g_lastDrawerSeen &&
                GetTickCount() - g_lastDrawerSeen < 10000 &&
                GetTickCount() - g_hcRebuildAttempt > 3000) {
                logf("select: house_view empty, rebuild");
                g_hcRebuildAttempt = GetTickCount();
                if (!build_housecat_map_ecs()) build_housecat_map(true);
                break;
            }
            __try {
                unsigned long long base = (unsigned long long)hc_game_base();
                void* game = *(void**)(base + SLOT_GAME_PTR);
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
                logf("select: rebuild (checkpoint) paused (crash 2026-12-06)");
                // 2026-12-06：崩溃排查——暂停 checkpoint 自动 rebuild（等定位后再恢复）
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

// 2026-12-06 23:3x：0x35AF00（InventoryScreen2 vtable slot10）每帧 update，rcx=Inv。
// 自动缓存 Inv 和 [Inv+0x50]+0x88 的当前猫 key（再 0xDC110 取 CatData），不依赖点击。
// 同时刷新 g_tickEquip，供 scene_watch 判「装备/仓库界面开着」。
static void* g_afOrig = nullptr;
static unsigned long long g_curCatKey = 0;
static LONG g_afN = 0;
static void __fastcall hook_af(void* inv) {
    g_tickEquip = GetTickCount();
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
                    void* game1 = *(void**)(base + SLOT_GAME_PTR);
                    void* cat1 = nullptr;
                    if (game1) {
                        __try {
                            cat1 = ((void* (*)(void*, unsigned long long))(base + 0xDC0E0))(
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
    // 2026-12-15：UI 交互命令在界面 update 的上下文里执行（见 poll_console_cmd 的 UI scope 门）。
    __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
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
    unsigned long long base = (unsigned long long)hc_game_base();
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
    // 2026-12-13：抽屉猫高亮——hCI(0xE68F0) 在 12-08 因家园崩溃被撤后 current_drawer_key 恒 0，
    // 面板「当前抽屉猫」蓝色高亮丢失；改由 select 路径自己记（这是当前打开抽屉的那只）。
    g_lastCatKey = key;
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
    logf("move_req: keys=%s ref=%d room=%p", keysCsv, refKey, roomPtr);
}

// House::update（0x1EE770）hook：读 this+0x88（游戏自己写的悬停房间）。
// 2026-12-13 精确方案：+0x88 的写入受「鼠标在动」输入门（0x1EED49）控制，游戏后台时不写；
// 另在命中循环 0x1EECBF 装一个裸 stub 直接拿「本帧命中的 CatPlacementArea*」。
static volatile void* g_hoverHit = nullptr;
static unsigned char  g_hitStub[32];
static void* g_hitTramp = nullptr;
static bool g_hitStubReady = false;
static void build_hit_stub() {
    if (g_hitStubReady) return;
    unsigned char* p = g_hitStub;
    p[0] = 0x4C; p[1] = 0x89; p[2] = 0x3D;                    // mov [rip+disp32], r15
    int32_t d1 = (int32_t)((intptr_t)&g_hoverHit - (intptr_t)(p + 7));
    memcpy(p + 3, &d1, 4);
    p[7] = 0x4D; p[8] = 0x8B; p[9] = 0x3E;                    // mov r15,[r14]
    p[10] = 0x49; p[11] = 0x83; p[12] = 0xC6; p[13] = 0x08;   // add r14,8
    p[14] = 0xE9;                                             // jmp rel32 -> 0x1EECC6（原指令 7 字节之后）
    uintptr_t tgt = hc_game_base() + 0x1EECC6;
    int32_t d2 = (int32_t)(tgt - ((uintptr_t)(p + 19)));
    memcpy(p + 15, &d2, 4);
    g_hitStubReady = true;
}
static void* g_hupOrig = nullptr;
static void* g_hoverRoom88 = nullptr;
static DWORD g_hoverRoom88Tick = 0;
static void __fastcall hook_house_update(void* self) {
    g_tickHouse = GetTickCount();
    ((void(__fastcall*)(void*))g_hupOrig)(self);
    __try {
        void* room = *(void**)((char*)self + 0x88);
        if (room) { g_hoverRoom88 = room; g_hoverRoom88Tick = GetTickCount(); }
        static DWORD lastLog = 0;
        if (GetTickCount() - lastLog > 2000) {   // 诊断节流
            lastLog = GetTickCount();
            char rn[64] = {0};
            if (room) read_string((const char*)room + 0x40, rn, sizeof(rn));
            logf("hv88: room=%p %s", room, rn);
            // 2026-12-13：0x88 在 1.2 里多数时候是 0——扫描 House 里所有 FurnitureGrid 指针，
            // 找真正存「悬停房间」的字段（诊断用，节流）
            unsigned long long base = (unsigned long long)hc_game_base();
            if (base) {
                for (int off = 0; off < 0x2000; off += 8) {
                    void* p = *(void**)((char*)self + off);
                    if (!p) continue;
                    if (*(unsigned long long*)p == base + 0xF2EB40) {
                        char rn2[64] = {0};
                        read_string((const char*)p + 0x40, rn2, sizeof(rn2));
                        logf("housefield +0x%X -> %p %s", off, p, rn2);
                    }
                }
                // 2026-12-13：悬停房间也可能存在 House+0x20 指向的相机/视图对象里
                void* sub = *(void**)((char*)self + 0x20);
                if (sub) {
                    for (int off = 0; off < 0x2000; off += 8) {
                        void* p = *(void**)((char*)sub + off);
                        if (!p) continue;
                        if (*(unsigned long long*)p == base + 0xF2EB40) {
                            char rn3[64] = {0};
                            read_string((const char*)p + 0x40, rn3, sizeof(rn3));
                            logf("subfield +0x%X -> %p %s", off, p, rn3);
                        }
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 2026-12-07：地图状态快照 → run/map_state.json（hook_map_update 里低频写，外部零扫描）
// 节点结构（1.2 已核）：+0x30 类型 std::string、+0x130 col、+0x158 row/type、+0x188 visited、
// +0x164 出边数 / +0x168 出边数组、+0x174 入边数 / +0x178 入边数组。
// 2026-12-08 22:4x 性能改造（带鱼提「更自动化、性能更好」）：
//   ① 每个节点**一次读 0x1B0 字节**再本地解析（原来十几次 mc::read_bytes）；边数组也批量读。
//   ② 内容指纹（map_fp）不变就不写文件——稳态不再每 2 秒重写一份相同 json。
//   ③ 触发点：进节点后（hook_enter_node）/ `__map__` 命令 / 每 240 帧兜底。
static unsigned long long g_mapFp = 0;
static LONG g_mapWrites = 0;

static unsigned long long map_fingerprint(void* screen) {
    if (!screen) return 0;
    unsigned char* s = (unsigned char*)screen;
    int cnt = 0; unsigned long long arr = 0; int inNode = 0; unsigned long long mapid = 0;
    mc::read_bytes(s + 0x7C, &cnt, 4);
    mc::read_bytes(s + 0x80, &arr, 8);
    mc::read_bytes(s + 0x1E8, &inNode, 4);
    mc::read_bytes(s + 0x1F0, &mapid, 8);
    unsigned long long marker = 0, markerNode = 0;
    mc::read_bytes(s + 0xA0, &marker, 8);
    if (marker) mc::read_bytes((void*)(marker + 0x50), &markerNode, 8);
    if (cnt <= 0 || cnt > 64 || !arr) return 0;
    unsigned long long fp = 1469598103934665603ull;   // FNV-1a 64
    auto mix = [&fp](unsigned long long v) { fp ^= v; fp *= 1099511628211ull; };
    mix((unsigned long long)cnt); mix(arr); mix((unsigned long long)inNode); mix(mapid); mix(markerNode);
    for (int i = 0; i < cnt; ++i) {
        unsigned long long np = 0;
        mc::read_bytes((void*)(arr + i * 8), &np, 8);
        mix(np);
        if (!np) continue;
        unsigned char nb[0x1B0];
        if (!mc::read_bytes((void*)np, nb, sizeof(nb))) continue;
        unsigned int v = 0, sel = 0, t = 0, col = 0;
        memcpy(&v, nb + 0x188, 4); memcpy(&sel, nb + 0x18C, 4);
        memcpy(&t, nb + 0x158, 4); memcpy(&col, nb + 0x130, 4);
        mix(((unsigned long long)v << 32) | sel); mix(((unsigned long long)t << 32) | col);
    }
    return fp;
}

static void dump_map_state(void* screen, bool force = false) {
    if (!screen) return;
    unsigned char* s = (unsigned char*)screen;
    int cnt = 0; mc::read_bytes(s + 0x7C, &cnt, 4);
    unsigned long long arr = 0; mc::read_bytes(s + 0x80, &arr, 8);
    unsigned long long mapid = 0; mc::read_bytes(s + 0x1F0, &mapid, 8);
    int inNode = 0; mc::read_bytes(s + 0x1E8, &inNode, 4);
    // 2026-12-20：当前节点 = 玩家位置 marker 的 [ms+0xA0]+0x50（0x3A7C70 结算/EnterNode 都用它）；
    // 导成节点索引 cur（在 nodes[] 里找指针），-1=没读到/不在表里。
    unsigned long long marker = 0, markerNode = 0;
    mc::read_bytes(s + 0xA0, &marker, 8);
    if (marker) mc::read_bytes((void*)(marker + 0x50), &markerNode, 8);
    if (cnt < 0 || cnt > 64 || !arr) return;
    unsigned long long fp = map_fingerprint(screen);
    if (!force && fp && fp == g_mapFp) return;     // 没变化：不写
    g_mapFp = fp;
    unsigned long long nodes[64] = {0};
    for (int i = 0; i < cnt; ++i) mc::read_bytes((void*)(arr + i * 8), &nodes[i], 8);
    int curIdx = -1;
    for (int i = 0; i < cnt; ++i) if (nodes[i] == markerNode) { curIdx = i; break; }

    char buf[16384];
    int used = 0;
    used += _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE,
                        "{\"map_id\":%llu,\"in_node\":%d,\"cur\":%d,\"count\":%d,\"nodes\":[",
                        mapid, inNode, curIdx, cnt);
    for (int i = 0; i < cnt && used > 0; ++i) {
        unsigned char* n = (unsigned char*)nodes[i];
        if (!n) continue;
        unsigned char nb[0x1B0];
        if (!mc::read_bytes((void*)n, nb, sizeof(nb))) continue;
        char type[48] = {0};
        {
            uint32_t sz = 0, cap = 0;
            memcpy(&sz, nb + 0x30 + 0x10, 4);
            memcpy(&cap, nb + 0x30 + 0x18, 4);
            if (sz > 0 && sz < 40 && cap >= sz) {
                if (cap <= 15) memcpy(type, nb + 0x30, sz < 47 ? sz : 47);
                else {
                    unsigned long long dp = 0; memcpy(&dp, nb + 0x30, 8);
                    if (dp) mc::read_string((const char*)dp, type, sizeof(type));
                }
            }
        }
        int col = 0, typeEnum = 0;
        memcpy(&col, nb + 0x130, 4);
        // 2026-12-08：+0x158 是**节点类型枚举**（2=start 3=exit 4=home 5=battle 6=hard 7=miniboss 8=boss
        // 9=event 10=optional_event 11=altar 12=shop 13=treasure）；旧字段名 row 是误读。
        memcpy(&typeEnum, nb + 0x158, 4);
        uint32_t visited = 0, selByte = 0;
        memcpy(&visited, nb + 0x188, 4);
        memcpy(&selByte, nb + 0x18C, 4);
        uint32_t outN = 0, inN = 0;
        memcpy(&outN, nb + 0x164, 4);
        memcpy(&inN, nb + 0x174, 4);
        unsigned long long outArr = 0, inArr = 0;
        memcpy(&outArr, nb + 0x168, 8);
        memcpy(&inArr, nb + 0x178, 8);
        unsigned long long ob[16] = {0}, ib[16] = {0};
        if (outArr && outN) mc::read_bytes((void*)outArr, ob, (size_t)(outN > 16 ? 16 : outN) * 8);
        if (inArr && inN) mc::read_bytes((void*)inArr, ib, (size_t)(inN > 16 ? 16 : inN) * 8);
        int w = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE,
                            "{\"i\":%d,\"type\":\"%s\",\"col\":%d,\"t\":%d,\"sel\":%d,\"v\":%d,\"out\":[",
                            i, type, col, typeEnum,
                            (int)((selByte & 0xFF) == 1 && (visited & 0xFF) == 0), (int)(visited == 1));
        if (w < 0) break; used += w;
        for (uint32_t k = 0; k < outN && k < 16; ++k) {
            int idx = -1;
            for (int j = 0; j < cnt; ++j) if (nodes[j] == ob[k]) { idx = j; break; }
            w = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE, "%s%d", k ? "," : "", idx);
            if (w < 0) break; used += w;
        }
        w = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE, "],\"in\":[");
        if (w < 0) break; used += w;
        for (uint32_t k = 0; k < inN && k < 16; ++k) {
            int idx = -1;
            for (int j = 0; j < cnt; ++j) if (nodes[j] == ib[k]) { idx = j; break; }
            w = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE, "%s%d", k ? "," : "", idx);
            if (w < 0) break; used += w;
        }
        w = _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE, "]}%s", (i + 1 < cnt) ? "," : "");
        if (w < 0) break; used += w;
    }
    if (used > 0) {
        _snprintf_s(buf + used, sizeof(buf) - used, _TRUNCATE, "]}\n");
        write_text_file(mp("run\\map_state.json"), buf);
        InterlockedIncrement(&g_mapWrites);
    }
}

// 2026-12-07：升级界面结构 dump（分析 4 个候选用）→ run/lvlup.json（hex）
static void dump_lvlup(void* self) {
    if (!self) return;
    unsigned char d[0x400];
    if (!mc::read_bytes((const void*)self, d, sizeof(d))) return;
    char hex[0x801];
    for (int i = 0; i < (int)sizeof(d); ++i) sprintf_s(hex + i * 2, 3, "%02x", d[i]);
    write_text_file(mp("run\\lvlup.json"), hex);
}

// 2026-12-07：升级界面「选择」入口（子智能体逆向：0x396630 等价于点击第 N 张卡）
// screen+0x360 = 选项 vector（元素 0xF0，+0xC8 = 技能名 std::string）。
static void* g_lvlupSelf = nullptr;
// 2026-12-09 21:0x：lvlup_finish 异步化——pick 后不在游戏主线程 Sleep 等替换面板（重发时累计卡 18s），
// 改成置等待标志、由 hook_frame 每 15 帧扫 poll_lvlup_wait() 处理。
static volatile LONG g_lvlupWait = 0;   // 1 = 正在等替换面板
static DWORD g_lvlupWaitStart = 0;
static int g_lvlupWaitSlot = 0;

static void read_game_stdstring(unsigned char* base, int off, char* out, int cap) {
    out[0] = 0;
    unsigned long long sz = 0, db = 0;
    mc::read_bytes(base + off + 0x10, &sz, 8);
    mc::read_bytes(base + off, &db, 8);
    if (sz == 0 || sz >= (unsigned long long)cap) return;
    const char* data = (sz <= 15) ? (const char*)(base + off) : (const char*)db;
    mc::read_string(data, out, cap);
}

static void dump_lvlup_choices() {
    void* s = g_lvlupSelf;
    if (!s) { logf("lvlup: no self"); return; }
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((unsigned char*)s + 0x360, &begin, 8);
    mc::read_bytes((unsigned char*)s + 0x368, &end, 8);
    long long n = (long long)((long long)end - (long long)begin) / 0xF0;
    logf("lvlup: self=%p begin=%llx end=%llx n=%lld", s, begin, end, n);
    for (long long i = 0; i < n && i < 8; ++i) {
        unsigned char* item = (unsigned char*)(begin + i * 0xF0);
        char name[64] = {0};
        read_game_stdstring(item, 0xC8, name, sizeof(name));
        int type = 0;
        mc::read_bytes(item, &type, 4);
        int value = 0;
        mc::read_bytes(item + 0xE8, &value, 4);
        logf("lvlup: choice[%lld] type=%d value=%d name=%s", i, type, value, name);
    }
}

static void pick_lvlup(int index) {
    void* s = g_lvlupSelf;
    if (!s) { logf("lvlup: no self"); return; }
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("lvlup: no base"); return; }
    struct { unsigned long long pad; void* screen; long long index; } ctx = {0, s, index};
    unsigned char r318 = 0;
    mc::read_bytes((char*)s + 0x318, &r318, 1);
    // 2026-12-08 21:2x：apply 0x3982A0 开头 `cmp byte [rcx+0x318],0 / jne 返回`（防重入）。
    // 能力替换界面（候选 type=4）下第一次调用没走完、后续都被 0x318=1 挡住 → 界面不关。
    logf("lvlup: pick v2 %d via 0x39BF40 (screen=%p 0x318=%d)", index, s, (int)r318);
    __try { ((void(__fastcall*)(void*))(base + 0x3996E0))(&ctx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("lvlup: pick v2 fault"); }
    mc::read_bytes((char*)s + 0x318, &r318, 1);
    logf("lvlup: pick v2 returned (0x318=%d)", (int)r318);
}

// 2026-12-08 21:2x：能力替换两步封装——pick 候选（type=4 会进「选替换槽」界面）→ 等 → 点 spellN。
// 21:26 实测：pick 0 → spell0 → sceneChange MAP。
// 2026-12-09 21:0x（卡顿修复）：原来在游戏主线程 Sleep(200)×15 等面板——重发时累计阻塞 18s。
// 现在 pick 后立即返回，置 g_lvlupWait，由 poll_lvlup_wait()（hook_frame 每 15 帧）逐帧扫；
// 入口读 0x318==1 直接返回（重发/关闭动画窗口不再 pick，也不傻等）。
static void call_button(void* btn, const char* label, unsigned long long base);   // 前向（定义在后面）
static void lvlup_finish(int index, int slot) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("lvlup_finish: no base"); return; }
    if (!g_lvlupSelf) { logf("lvlup_finish: no screen"); return; }
    // 2026-12-09 21:2x：场景过渡中不 pick——DoTransition 后立刻 pick 会碰到正在换/销毁的屏，
    // SWF 回调访问残留 WorldEvent 读 [ev-8] 崩溃（21:21 实测）。上层 4s 冷却后会重试。
    if (g_tickSceneChange && GetTickCount() - g_tickSceneChange <= 500) {
        logf("lvlup_finish: 场景过渡中，跳过本次（防 pick 到换屏中的对象）");
        return;
    }
    unsigned char applied = 0;
    if (!mc::read_bytes((char*)g_lvlupSelf + 0x318, &applied, 1)) {
        logf("lvlup_finish: screen 已失效，跳过（重发/旧指针）");
        return;
    }
    if (applied == 1) {
        logf("lvlup_finish: 已应用过(0x318=1)，跳过（重发/关闭动画窗口）");
        return;
    }
    pick_lvlup(index);
    g_lvlupWaitSlot = slot;
    g_lvlupWaitStart = GetTickCount();
    InterlockedExchange(&g_lvlupWait, 1);
    logf("lvlup_finish: pick %d 已发，等替换面板（帧回调 3s 超时，不阻塞）", index);
}

// 2026-12-11：替换面板帧回调——面板按钮（passiveN/spellN）是 pick 之后才创建的（born > g_lvlupWaitStart），
// 用它区分选卡界面的同名按钮（猫属性面板，pick 前就在）。找 born 最新的那个点掉；
// 3s 没出现就清等待（属性候选/界面已关）。在主线程（hook_frame）执行，call_button 安全。
static void poll_lvlup_wait() {
    if (InterlockedCompareExchange(&g_lvlupWait, 1, 1) != 1) return;
    if (!g_lvlupSelf) { InterlockedExchange(&g_lvlupWait, 0); return; }
    if (GetTickCount() - g_lvlupWaitStart > 3000) {
        InterlockedExchange(&g_lvlupWait, 0);
        logf("lvlup_finish: 3s 无替换面板（属性候选/界面已关），结束等待");
        return;
    }
    void* b = nullptr; DWORD best = 0;
    for (int i = 0; i < g_btnN && i < 48; i++) {
        if (!g_btnCache[i].ptr) continue;
        const char* nm = g_btnCache[i].name;
        if (strncmp(nm, "passive", 7) && strncmp(nm, "spell", 5)) continue;
        if (g_btnCache[i].born <= g_lvlupWaitStart) continue;   // pick 前建的 = 选卡界面按钮，不点
        if (g_btnCache[i].born >= best) { best = g_btnCache[i].born; b = g_btnCache[i].ptr; }
    }
    if (!b) return;
    InterlockedExchange(&g_lvlupWait, 0);
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return;
    logf("lvlup_finish: 替换面板按钮 %p（born=%lu）→ 点（帧回调）", b, best);
    call_button(b, "replace", base);
}

// 2026-12-11：状态机 LEVELUP/replace 的消费者入口——点替换面板的槽按钮。
// 面板按钮的可靠特征：+0xF0 impl 非空（选卡界面的同名按钮 impl 常为 0，点了无效）。
// 顺序：指定 passive{slot} → spell{slot} → 任意 impl 非空的 passive/spell。
static void lvlup_replace_click(int slot) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("lvlup_replace: no base"); return; }
    char want_p[16], want_s[16];
    _snprintf_s(want_p, sizeof want_p, _TRUNCATE, "passive%d", slot);
    _snprintf_s(want_s, sizeof want_s, _TRUNCATE, "spell%d", slot);
    for (int pass = 0; pass < 3; pass++) {
        for (int i = 0; i < g_btnN && i < 48; i++) {
            if (!g_btnCache[i].ptr) continue;
            const char* n = g_btnCache[i].name;
            bool match;
            if (pass == 0) match = !strcmp(n, want_p);
            else if (pass == 1) match = !strcmp(n, want_s);
            else match = !strncmp(n, "passive", 7) || !strncmp(n, "spell", 5);
            if (!match) continue;
            void* impl = nullptr;
            mc::read_bytes((char*)g_btnCache[i].ptr + 0xF0, &impl, 8);
            if (!impl) continue;
            logf("lvlup_replace: click %s=%p (pass=%d slot=%d)", n, g_btnCache[i].ptr, pass, slot);
            call_button(g_btnCache[i].ptr, n, base);
            return;
        }
    }
    logf("lvlup_replace: no panel btn (impl empty)");
}
static void* g_lvlApplyOrig = nullptr;   // 2026-12-08 21:2x：apply 0x3982A0 观测
static void __fastcall hook_lvl_apply(void* screen, void* choice) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    logf("obs: lvlApply screen=%p choice=%p caller_rva=%llx", screen, choice,
         (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*, void*))g_lvlApplyOrig)(screen, choice); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: lvlApply fault"); }
}

// 2026-12-07：商店（子智能体逆向）
// 2026-12-08 1.2：Shop vtable 0xF31968 → **0xF35AD0**（RTTI）；TryBuy 0x7B2800（内点）→ 函数起点 **0x7B8370**。
// 商品 vector Shop+0x60/0x68，stride 0xC0；冒险金币 [[base+0x1402880]+0x188]（旧 0x13FE6C0/0x13FE6C0）。
static void* scan_vtable_first(unsigned long long vt_rva) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return nullptr;
    unsigned long long vt = base + vt_rva;
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    while (p < endp) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        DWORD prot = mbi.Protect & 0xFF;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && size < (256u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                while (q + 8 <= qend) {
                    unsigned char* hitp = (unsigned char*)memchr(q, pat[0], (size_t)(qend - q));
                    if (!hitp) break;
                    if (hitp + 8 <= qend && memcmp(hitp, pat, 8) == 0) {
                        // 校验：商品 vector 合理（+0x60/+0x68，stride 0xC0，≤64 项）
                        unsigned long long b0 = 0, e0 = 0;
                        mc::read_bytes(hitp + 0x60, &b0, 8);
                        mc::read_bytes(hitp + 0x68, &e0, 8);
                        if (e0 > b0 && (e0 - b0) <= (64ULL * 0xC0) && ((e0 - b0) % 0xC0) == 0)
                            return hitp;
                    }
                    q = hitp + 1;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        p += size;
    }
    return nullptr;
}

static int read_adv_gold() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    unsigned long long gg = 0;
    int gold = 0;
    if (base && mc::read_bytes((void*)(base + 0x1402880), &gg, 8) && gg)
        mc::read_bytes((void*)(gg + 0x188), &gold, 4);   // 2026-12-08 1.2：冒险金币 [[0x1402880]+0x188]（旧 0x1417940/+0xB4）
    return gold;
}

// 2026-12-08 19:2x：`__shop__` / `__shop_buy__` 每次全内存扫 vtable 太慢（2GB 私有区，购买时卡顿）。
// 缓存实例 + 每次校验 vptr 仍是 Shop vtable；校验失败（换商店/对象释放）才重扫。
// 2026-12-08 19:52：重扫 3.9s 仍会卡游戏帧——改成**后台线程扫**：find_shop 只置标志立即返回，
// 第二次调用（约 1-4s 后）就能命中缓存。
static void* g_shopCache = nullptr;
static volatile LONG g_shopWant = 0;
static void* find_shop() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (g_shopCache && base) {
        unsigned long long vp = 0;
        if (mc::read_bytes(g_shopCache, &vp, 8) && vp == base + 0xF35AD0) return g_shopCache;
    }
    InterlockedExchange(&g_shopWant, 1);   // 后台扫，不在游戏线程阻塞
    return nullptr;
}
static void dump_shop();   // 2026-12-11：worker 扫完自动打印（否则一次 __shop__ 只显示 scanning，要发第二次）
static DWORD WINAPI shop_worker(LPVOID) {
    while (true) {
        if (InterlockedExchange(&g_shopWant, 0)) {
            void* s = scan_vtable_first(0xF35AD0);   // 2026-12-08 1.2：Shop vtable（旧 0xF31968）
            if (s) g_shopCache = s;
            logf("shop: worker scan done=%p", s);
            if (s) dump_shop();   // 扫完立刻把商品列表打出来
        }
        Sleep(30);
    }
    return 0;
}

static void dump_shop() {
    DWORD t0 = GetTickCount();
    void* shop = find_shop();
    logf("shop: find shop=%p took %ums", shop, (unsigned)(GetTickCount() - t0));
    if (!shop) { logf("shop: scanning in background, retry in ~2s"); return; }
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((unsigned char*)shop + 0x60, &begin, 8);
    mc::read_bytes((unsigned char*)shop + 0x68, &end, 8);
    long long n = (long long)((long long)end - (long long)begin) / 0xC0;
    logf("shop: shop=%p n=%lld gold=%d", shop, n, read_adv_gold());
    for (long long i = 0; i < n && i < 16; ++i) {
        unsigned char* it = (unsigned char*)(begin + i * 0xC0);
        int typ = 0, id = 0, price = 0, stock = 0;
        mc::read_bytes(it, &typ, 4);
        mc::read_bytes(it + 4, &id, 4);
        mc::read_bytes(it + 8, &price, 4);
        mc::read_bytes(it + 0xC, &stock, 4);
        char name[64] = {0};
        read_game_stdstring(it, 0x10, name, sizeof(name));
        logf("shop: [%lld] type=%d id=%d price=%d stock=%d name=%s", i, typ, id, price, stock, name);
    }
}

static void shop_buy(int k) {
    DWORD tScan = GetTickCount();
    void* shop = find_shop();
    logf("shopbuy_v2: find shop took %ums", (unsigned)(GetTickCount() - tScan));
    if (!shop) { logf("shop: scanning in background, retry in ~2s"); return; }
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((unsigned char*)shop + 0x60, &begin, 8);
    mc::read_bytes((unsigned char*)shop + 0x68, &end, 8);
    long long n = (long long)((long long)end - (long long)begin) / 0xC0;
    if (!begin || n <= 0) { logf("shop: bad vector shop=%p begin=%llx n=%lld", shop, begin, n); return; }
    if (k < 0 || k >= n) { logf("shop: k=%d out of range n=%lld", k, n); return; }
    unsigned long long item = begin + (unsigned long long)k * 0xC0;
    int price = 0, stock = 0;
    mc::read_bytes((void*)(item + 8), &price, 4);
    mc::read_bytes((void*)(item + 0xC), &stock, 4);
    logf("shop: buy k=%d item=%p price=%d stock=%d gold=%d", k, (void*)item, price, stock, read_adv_gold());
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("shop: no base"); return; }
    // 2026-12-11 12:4x：改调完整购买入口 0x7B82C0(shop, item)——反汇编：
    // 0x7B82C0 检查金币（不够显示提示）→ 栈上构造 ctx{cb,shop,item} → 调 0x7B8970(shop, item, &ctx)。
    // 0x7B8970 按 item.type 分派：type=1 → 虚槽 [rax+0x10] = 0x7B8370 TryBuy；
    // type=12（糖）→ 先 0x7BA280 触发「给猫升级」流程再 TryBuy。旧直调 0x7B8370 只做交易，
    // 糖的升级效果因此被跳过（2026-12-11 12:25 真机：扣钱扣库存、升级没发生）。
    // 旧 0x7B8370 路径保留为 fallback（0x7B82C0 fault 时）。
    struct { void* shop; void* item; } ctx = { shop, (void*)(unsigned long long)item };
    DWORD t0 = GetTickCount();
    int typ = 0; mc::read_bytes((void*)(unsigned long long)item, &typ, 4);
    logf("shopbuy_v3: k=%d shop=%p item=%p type=%d price=%d stock=%d gold=%d", k, shop, (void*)(unsigned long long)item, typ, price, stock, read_adv_gold());
    __try {
        ((void(__fastcall*)(void*, void*))(base + 0x7B5850))(shop, (void*)(unsigned long long)item);
        logf("shopbuy_v3: ok via 0x7B82C0");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logf("shopbuy_v3: 0x7B82C0 fault -> fallback 0x7B8370");
        __try { ((void(__fastcall*)(void*))(base + 0x7B5900))(&ctx); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("shopbuy_v3: fallback fault"); }
    }
    logf("shopbuy_v3: returned k=%d gold=%d took=%ums", k, read_adv_gold(), (unsigned)(GetTickCount() - t0));
}

// 2026-12-08：关闭暂停（0x299140；恢复）。已暂停时清 [this+0xB0]/[this+0xC0]。
static void resume_call(unsigned long long base) {
    if (!g_inputMgr) { logf("resume: no input mgr"); return; }
    __try {
        logf("resume: dir=%p paused=%d", g_inputMgr, (int)*(unsigned char*)((char*)g_inputMgr + 0xC0));
        ((void(__fastcall*)(void*))(base + 0x296680))(g_inputMgr);
        logf("resume: after paused=%d pm=%p",
             (int)*(unsigned char*)((char*)g_inputMgr + 0xC0), *(void**)((char*)g_inputMgr + 0xB0));
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("resume: fault"); }
}

// 2026-12-07：通用场景对象扫描/dump（事件/宝箱等）。
static void* scan_vtable_raw(unsigned long long vt_rva) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return nullptr;
    unsigned long long vt = base + vt_rva;
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    // 2026-12-07：排除主线程栈（对象构造临时/回调栈帧里也有 vptr 值）
    unsigned long long teb = (unsigned long long)__readgsqword(0x30);
    unsigned long long sBase = teb ? *(unsigned long long*)(teb + 0x08) : 0;
    unsigned long long sLimit = teb ? *(unsigned long long*)(teb + 0x10) : 0;
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    while (p < endp) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        DWORD prot = mbi.Protect & 0xFF;
        if (sBase && sLimit && (unsigned long long)p < sBase && (unsigned long long)p + size > sLimit) { p += size; continue; }
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && size < (256u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                while (q + 8 <= qend) {
                    unsigned char* hitp = (unsigned char*)memchr(q, pat[0], (size_t)(qend - q));
                    if (!hitp) break;
                    if (hitp + 8 <= qend && memcmp(hitp, pat, 8) == 0) return hitp;
                    q = hitp + 1;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        p += size;
    }
    return nullptr;
}

static void dump_scene_object(unsigned long long vt_rva, int size) {
    if (size <= 0 || size > 0x2000) size = 0x2000;
    void* obj = scan_vtable_raw(vt_rva);
    if (!obj) { logf("scene: no instance vt=0x%llX", vt_rva); return; }
    unsigned char* o = (unsigned char*)obj;
    unsigned char buf[0x2000];
    if (!mc::read_bytes(o, buf, size)) { logf("scene: read fail obj=%p", obj); return; }
    char hex[0x4001];
    for (int i = 0; i < size; ++i) sprintf_s(hex + i * 2, 3, "%02x", buf[i]);
    write_text_file(mp("run\\scene_obj.json"), hex);
    logf("scene: obj=%p vt=0x%llX size=0x%X", obj, vt_rva, size);
    for (int off = 0; off + 0x20 <= size; off += 8) {
        unsigned long long sz = 0, cap = 0;
        mc::read_bytes(o + off + 0x10, &sz, 8);
        mc::read_bytes(o + off + 0x18, &cap, 8);
        if (sz > 0 && sz < 64 && cap >= sz && cap <= 64) {
            char s[64] = {0};
            const char* data = (sz <= 15) ? (const char*)(o + off) : (const char*)*(unsigned long long*)(o + off);
            mc::read_string(data, s, sizeof(s));
            if (s[0]) logf("scene str +0x%X = %s", off, s);
        }
    }
}

// 2026-12-08：程序化暂停——0x298EE0(MewDirector*) 打开 PauseMenu（ctor 0x2AE690，vtable 0xF390D0）。
// 依据：PauseMenu vtable 唯一 lea 引用 0x2AE748；ctor 调用点 0x298F2F 在 0x298EE0 内；
// 0x298EE0 的调用者：0x1C6050（Esc 回调，经 0x1C4850 找活跃场景）与 0x298DD0（每帧输入检查）。
static void pause_call(unsigned long long base) {
    void* dir = g_inputMgr ? g_inputMgr : scan_vtable_raw(0xF1B1F8);
    if (!dir) { logf("pause: no input mgr"); return; }
    unsigned char paused = 0;
    __try { paused = *(unsigned char*)((char*)dir + 0xC0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("pause: dir=%p paused=%d -> call 0x298EE0", dir, (int)paused);
    __try {
        ((void(__fastcall*)(void*))(base + 0x296420))(dir);
        logf("pause: after call paused=%d pm=%p",
             (int)*(unsigned char*)((char*)dir + 0xC0), *(void**)((char*)dir + 0xB0));
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("pause: fault"); }
}

// 2026-12-08：关闭猫抽屉——0xF1C80(drawer, NULL, 1)：rdx=null 分支清 [drawer+0x78]/[+0x80]（当前选中猫）。
static void drop_drawer_call(unsigned long long base) {
    if (!g_lastDrawerThis) { logf("drop: no drawer (open one first)"); return; }
    logf("drop: drawer=%p -> 0xF1C80(null,1)", g_lastDrawerThis);
    __try {
        ((void(__fastcall*)(void*, void*, char))(base + 0xF1C50))(g_lastDrawerThis, nullptr, 1);
        logf("drop: ok, [0x78]=%p [0x80]=%p",
             *(void**)((char*)g_lastDrawerThis + 0x78), *(void**)((char*)g_lastDrawerThis + 0x80));
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("drop: fault"); }
}

// 2026-12-08：直接隐藏抽屉——清选中 + 把 SWF 面板的显示标志 [drawer+0x40]+0x51 置 0（update 里 0x51 是显示标志）。
static void hide_drawer_call(unsigned long long base) {
    if (!g_lastDrawerThis) { logf("hide: no drawer (open one first)"); return; }
    void* swf = nullptr;
    __try { swf = *(void**)((char*)g_lastDrawerThis + 0x40); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("hide: drawer=%p swf=%p", g_lastDrawerThis, swf);
    if (swf) {
        __try { *(unsigned char*)((char*)swf + 0x51) = 0; logf("hide: [swf+0x51]=0"); }
        __except (EXCEPTION_EXECUTE_HANDLER) { logf("hide: fault"); }
    }
    drop_drawer_call(base);
}

// 2026-12-08：抽屉状态——[drawer+0x78] 非空 = 有猫在抽屉里（开），空 = 关；paused 从输入管理器读。
static void drawer_state_call() {
    int paused = g_inputMgr ? (int)*(unsigned char*)((char*)g_inputMgr + 0xC0) : -1;
    void* sel = nullptr; void* sel2 = nullptr;
    void* d = g_lastDrawerThis;
    if (d) {
        __try { sel = *(void**)((char*)d + 0x78); sel2 = *(void**)((char*)d + 0x80); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    logf("drawer_state: drawer=%p sel=%p sel2=%p paused=%d", d, sel, sel2, paused);
}

// 2026-12-07：扫场景所有 Character（随从/召唤物/猫/敌人）→ run dump 到日志。
static void dump_units() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("units: no base"); return; }
    unsigned long long vt = base + 0xF44E40;   // Character vptr（RTTI .?AVCharacter@glaiel@@，27557204；旧的 0xF40CD8 在 27388741 已是字符串数据）
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    int n = 0;
    while (p < endp && n < 100) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        DWORD prot = mbi.Protect & 0xFF;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && size < (256u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                while (q + 8 <= qend && n < 100) {
                    unsigned char* hitp = (unsigned char*)memchr(q, pat[0], (size_t)(qend - q));
                    if (!hitp) break;
                    if (hitp + 8 <= qend && memcmp(hitp, pat, 8) == 0) {
                        char name[64] = {0};
                        read_wstring((const char*)hitp + off::Ch_DisplayName, name, sizeof(name));
                        if (!name[0]) read_string((const char*)hitp + off::Ch_NameKey, name, sizeof(name));
                        int hp = rdv<int>(hitp, off::Ch_HP, -1);
                        short team = rdv<short>(hitp, off::Ch_Team, -1);
                        int kind = rdv<int>(hitp, off::Ch_Kind, -1);
                        logf("unit: %p name=%s team=%d kind=%d hp=%d", hitp, name, (int)team, kind, hp);
                        ++n;
                    }
                    q = hitp + 1;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        p += size;
    }
    logf("units: done n=%d", n);
}

// 2026-12-07：扫 WorldEvent（校验选项向量：begin 堆指针、end>=begin、元素 0xF0 合理）
// 2026-12-08 20:0x：WorldEvent 实例缓存——hook_ev_roll/apply 的 evt 参数就是它，
// 替代每次事件操作都全内存扫 2GB（scan_world_event）。
static void* g_worldEvent = nullptr;
// 2026-12-15：事件已结束 = 清理标志 [ev+0x20]+0x4DB == 1（逆向：过渡完成回调 0x95A1F0 / next handler 末尾置位）。
static bool ev_finished() {
    if (!g_worldEvent) return false;
    void* s = nullptr;
    if (!mc::read_bytes((char*)g_worldEvent + 0x20, &s, 8) || !s) return false;
    unsigned char f = 0;
    mc::read_bytes((char*)s + 0x4DB, &f, 1);
    return f != 0;
}
// 2026-12-09 状态机：WorldEvent 缓存仍有效（vptr 校验）。事件回收后 vptr 不匹配 / 清理标志置位 → 不再判 EVENT。
static bool ev_alive() {
    if (!g_worldEvent) return false;
    unsigned long long base = (unsigned long long)(hc_game_base());
    unsigned long long vp = 0;
    return base && mc::read_bytes(g_worldEvent, &vp, 8) && vp == base + 0xF3BA18 && !ev_finished();
}
static void* scan_world_event(int wantStage) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return nullptr;
    unsigned long long vt = base + 0xF3BA18;   // 2026-12-08 1.2：WorldEvent vptr（旧 0xF37898，RTTI 实测）
    unsigned char pat[8]; memcpy(pat, &vt, 8);
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned long long teb = (unsigned long long)__readgsqword(0x30);
    unsigned long long sBase = teb ? *(unsigned long long*)(teb + 0x08) : 0;
    unsigned long long sLimit = teb ? *(unsigned long long*)(teb + 0x10) : 0;
    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char* best = nullptr;
    while (p < endp) {
        if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
        SIZE_T size = mbi.RegionSize;
        if (size == 0) break;
        DWORD prot = mbi.Protect & 0xFF;
        if (sBase && sLimit && (unsigned long long)p < sBase && (unsigned long long)p + size > sLimit) { p += size; continue; }
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && size < (256u << 20) && !(mbi.Protect & PAGE_GUARD) &&
            (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE)) {
            __try {
                unsigned char* q = p;
                unsigned char* qend = p + size;
                while (q + 8 <= qend) {
                    unsigned char* hitp = (unsigned char*)memchr(q, pat[0], (size_t)(qend - q));
                    if (!hitp) break;
                    if (hitp + 8 <= qend && memcmp(hitp, pat, 8) == 0) {
                        unsigned long long b0 = 0, e0 = 0;
                        mc::read_bytes(hitp + 0xE0, &b0, 8);
                        mc::read_bytes(hitp + 0xE8, &e0, 8);
                        int st = 0;
                        mc::read_bytes(hitp + 0xF8, &st, 4);
                        if (b0 >= 0x100000000ULL && b0 < 0x800000000000ULL && e0 >= b0 &&
                            (e0 - b0) <= (8ULL * 0xF0) && ((e0 - b0) % 0xF0) == 0 &&
                            (wantStage < 0 || st == wantStage)) {
                            if (!best || hitp > best) best = hitp;   // 取地址最大 = 最新分配
                        }
                    }
                    q = hitp + 1;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        p += size;
    }
    return best;
}

// 2026-12-09：判活扫描（dll 版，替代 python 全内存扫）——找「8 字节指针 = 候选地址 且 前 8 字节 == 1」
// 的持有对象（字符串对象 {refcount,ptr,0,size,cap}）。输入第二行 = 逗号分隔候选地址（hex）。
static void scan_ptr_holders(const char* list) {
    unsigned long long addrs[32] = {0};
    int n = 0;
    const char* p = list;
    while (*p && n < 32) {
        char* end = nullptr;
        unsigned long long v = _strtoui64(p, &end, 16);
        if (end == p) break;
        if (v) addrs[n++] = v;
        p = end;
        while (*p == ',' || *p == ' ') ++p;
    }
    if (!n) { logf("scanptr: no addrs"); return; }
    bool alive[32] = {false};
    HANDLE h = GetCurrentProcess();
    SYSTEM_INFO si; GetSystemInfo(&si);
    unsigned char* p2 = (unsigned char*)si.lpMinimumApplicationAddress;
    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    const size_t CHUNK = 4u << 20;
    const SIZE_T SMALL = 0x100000;
    unsigned char* buf = (unsigned char*)malloc(CHUNK);
    if (!buf) { logf("scanptr: no mem"); return; }
    // 两阶段：先只扫 ≤1MB 的私有 RW 区（字符串对象/文本缓存在小块），未命中再扫大区（fallback）
    for (int stage = 0; stage < 2; ++stage) {
        bool all = true;
        for (int i = 0; i < n; ++i) if (!alive[i]) { all = false; break; }
        if (all) break;
        p2 = (unsigned char*)si.lpMinimumApplicationAddress;
        while (p2 < endp) {
            if (!VirtualQueryEx(h, p2, &mbi, sizeof(mbi))) { p2 += 0x1000; continue; }
            SIZE_T size = mbi.RegionSize;
            if (!size) break;
            DWORD prot = mbi.Protect & 0xFF;
            bool isSmall = size <= SMALL;
            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && !(mbi.Protect & PAGE_GUARD) &&
                (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE) &&
                ((stage == 0 && isSmall) || (stage == 1 && !isSmall))) {
                for (SIZE_T off = 0; off < size; off += CHUNK) {
                    size_t rd = (size - off) < CHUNK ? (size - off) : CHUNK;
                    unsigned char* blk = p2 + off;
                    if (!mc::read_bytes(blk, buf, rd)) continue;
                    for (int i = 0; i < n; ++i) {
                        if (alive[i]) continue;
                        unsigned char pat[8]; memcpy(pat, &addrs[i], 8);
                        size_t q = 0;
                        while (q + 8 <= rd) {
                            unsigned char* hit = (unsigned char*)memchr(buf + q, pat[0], rd - q);
                            if (!hit) break;
                            size_t pos = hit - buf;
                            if (pos >= 8 && memcmp(hit, pat, 8) == 0) {
                                unsigned long long r = 0; memcpy(&r, hit - 8, 8);
                                if (r == 1) { alive[i] = true; break; }
                            }
                            q = pos + 1;
                        }
                    }
                    bool all2 = true;
                    for (int i = 0; i < n; ++i) if (!alive[i]) { all2 = false; break; }
                    if (all2) break;
                }
            }
            p2 += size;
        }
    }
    free(buf);
    char out[512] = {0};
    int o = 0;
    for (int i = 0; i < n; ++i) {
        o += _snprintf_s(out + o, sizeof(out) - o, _TRUNCATE, "%s0x%llx:%d", i ? "," : "", addrs[i], alive[i] ? 1 : 0);
    }
    logf("scanptr: n=%d %s", n, out);
}

// 2026-12-09 21:4x：判活扫描挪 worker 线程——原来在游戏主线程全扫 2GB（两次 ~6s），带鱼 21:42 报卡住。
static volatile LONG g_scanPtrBusy = 0;
static char g_scanPtrList[2048] = {0};
static DWORD WINAPI scan_ptr_thread(LPVOID) {
    __try { scan_ptr_holders(g_scanPtrList); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("scanptr: thread fault"); }
    InterlockedExchange(&g_scanPtrBusy, 0);
    return 0;
}

// 2026-12-09 21:4x：eventdesc 提速——dll 侧扫「跳过 U+200B 的模板锚点」候选。
// 输入：`__ev_find__` 第二行 = anchor 的 UTF-16LE hex（无 ZWSP，字符间 0x200B 由匹配时跳过）。
// 输出：run/ev_cands.json {ts,n,ms,addrs}。worker 线程扫，不阻塞游戏帧。
static volatile LONG g_evFindBusy = 0;
static volatile LONG g_evFindFull = 0;   // 0 = 只扫 ≤1MB 小块（快）；1 = 全扫（判活全 0 时回退用）
static char g_evFindHex[4096] = {0};

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// 从 buf 的 q（字节偏移）起按 2 字节字符比较 anch，跳过 0x200B；整段匹配返回 true。
static bool ev_match_at(const unsigned char* buf, size_t rd, size_t q, const WCHAR* anch, int nch) {
    size_t i = q;
    int ai = 0;
    while (ai < nch) {
        if (i + 1 >= rd) return false;
        WCHAR c = (WCHAR)(buf[i] | (buf[i + 1] << 8));
        if (c == 0x200B) { i += 2; continue; }
        if (c != anch[ai]) return false;
        i += 2; ++ai;
    }
    return true;
}

static DWORD WINAPI ev_find_thread(LPVOID) {
    DWORD t0 = GetTickCount();
    __try {
        int hl = (int)strlen(g_evFindHex);
        if (hl < 4 || (hl & 3)) { logf("evfind: bad hex len %d", hl); }
        else {
            int nch = hl / 4;
            if (nch > 900) nch = 900;
            WCHAR* anch = (WCHAR*)malloc(sizeof(WCHAR) * (size_t)nch);
            if (!anch) { logf("evfind: no mem"); }
            else {
                bool bad = false;
                for (int i = 0; i < nch && !bad; ++i) {
                    int h0 = hexval(g_evFindHex[i * 4]), h1 = hexval(g_evFindHex[i * 4 + 1]);
                    int h2 = hexval(g_evFindHex[i * 4 + 2]), h3 = hexval(g_evFindHex[i * 4 + 3]);
                    if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) { bad = true; break; }
                    anch[i] = (WCHAR)((h0 * 16 + h1) | ((h2 * 16 + h3) << 8));
                }
                if (bad) { logf("evfind: bad hex chars"); }
                else {
                    unsigned char lo = (unsigned char)(anch[0] & 0xFF);
                    unsigned char hi = (unsigned char)((anch[0] >> 8) & 0xFF);
                    unsigned long long addrs[200];
                    int n = 0;
                    HANDLE h = GetCurrentProcess();
                    SYSTEM_INFO si; GetSystemInfo(&si);
                    unsigned char* p = (unsigned char*)si.lpMinimumApplicationAddress;
                    unsigned char* endp = (unsigned char*)si.lpMaximumApplicationAddress;
                    MEMORY_BASIC_INFORMATION mbi;
                    const size_t CHUNK = 4u << 20;
                    unsigned char* buf = (unsigned char*)malloc(CHUNK);
                    if (buf) {
                        while (p < endp && n < 200) {
                            if (!VirtualQueryEx(h, p, &mbi, sizeof(mbi))) { p += 0x1000; continue; }
                            SIZE_T size = mbi.RegionSize;
                            if (!size) break;
                            DWORD prot = mbi.Protect & 0xFF;
                            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && !(mbi.Protect & PAGE_GUARD) &&
                                (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE) &&
                                (g_evFindFull || size <= 0x100000)) {
                                for (SIZE_T off = 0; off < size && n < 200; off += CHUNK) {
                                    size_t rd = (size - off) < CHUNK ? (size - off) : CHUNK;
                                    unsigned char* blk = p + off;
                                    if (!mc::read_bytes(blk, buf, rd)) continue;
                                    size_t q = 0;
                                    while (q + 2 <= rd && n < 200) {
                                        unsigned char* hit = (unsigned char*)memchr(buf + q, lo, rd - q);
                                        if (!hit) break;
                                        size_t pos = (size_t)(hit - buf);
                                        if (pos + 1 < rd && hi == buf[pos + 1] && ev_match_at(buf, rd, pos, anch, nch))
                                            addrs[n++] = (unsigned long long)(blk + pos);
                                        q = pos + 2;
                                    }
                                }
                            }
                            p += size;
                        }
                        free(buf);
                    }
                    char ts[32] = {0};
                    SYSTEMTIME st; GetLocalTime(&st);
                    _snprintf_s(ts, sizeof(ts), _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d",
                                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
                    char out[8192];
                    int o = _snprintf_s(out, sizeof(out), _TRUNCATE,
                                        "{\"ts\":\"%s\",\"n\":%d,\"ms\":%lu,\"addrs\":[",
                                        ts, n, (unsigned long)(GetTickCount() - t0));
                    for (int i = 0; i < n && o < (int)sizeof(out) - 32; ++i)
                        o += _snprintf_s(out + o, sizeof(out) - o, _TRUNCATE, "%s\"0x%llx\"", i ? "," : "", addrs[i]);
                    _snprintf_s(out + o, sizeof(out) - o, _TRUNCATE, "]}");
                    write_text_file(mp("run\\ev_cands.json"), out);
                    logf("evfind: n=%d ms=%lu nch=%d", n, (unsigned long)(GetTickCount() - t0), nch);
                    free(anch);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("evfind: fault"); }
    InterlockedExchange(&g_evFindBusy, 0);
    return 0;
}

// 2026-12-08 20:0x：优先用 hook 缓存的 WorldEvent（vptr 校验 + stage 校验），失效才全内存扫。
static void* get_world_event(int wantStage) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (g_worldEvent && base) {
        unsigned long long vp = 0;
        mc::read_bytes(g_worldEvent, &vp, 8);
        if (vp == base + 0xF3BA18) {
            int st = -1;
            mc::read_bytes((char*)g_worldEvent + 0xF8, &st, 4);
            if (wantStage < 0 || st == wantStage) return g_worldEvent;
        }
    }
    g_worldEvent = scan_world_event(wantStage);
    return g_worldEvent;
}

// 2026-12-08 20:1x：事件 init 时后台预扫 WorldEvent（不阻塞游戏帧）。
// 之前 __event_pick__ 遇到缓存失效会同步扫 2GB（约 7 秒卡顿，带鱼 20:09 报）。
static volatile LONG g_evScanBusy = 0;
static DWORD WINAPI ev_scan_thread(LPVOID) {
    __try {
        void* s = scan_world_event(0);
        if (s) { g_worldEvent = s; logf("event: worker scan found %p", s); }
        else logf("event: worker scan found nothing");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("event: worker scan fault"); }
    InterlockedExchange(&g_evScanBusy, 0);
    return 0;
}

// 2026-12-07：事件选项选择（agent-3 逆向：0x936950 掷骰 → 0x937180 结算）
// WorldEvent vptr 0xF37898；选项向量 +0xE0/+0xE8（元素 0xF0）；+0x100 当前选项；+0xF8 档位；+0x108 结果文本。
// 2026-12-08：改为分帧——先 roll（本帧），下一帧再 apply（poll_pending_event），避免一帧内 UI 重建两次的卡顿。


// 2026-12-08 22:5x：事件选项**原生态**路径 `__event_choose_native__ <k>`。
// 依据（真机 + VEH）：SWF 点按钮后自己调 roll，崩在 0x93C4D1 = `mov r13,[rdi+0x100]` → `[r13+0x40+0x10]`，
// AV 地址 0x50 —— 就是 `ev+0x100`（选中选项）为空。先把它写好，再点按钮让 SWF 自己走 roll→setupResult→apply，
// 全程只走一遍（不再「我们 roll + SWF apply」两拨）。
static bool ev_btn_clickable(void* b);   // 定义在状态判定区（ev_result_ready 附近）
// 2026-12-15 重构：唯一选项路径 —— 写 ev+0x100（选中项），再点当前事件可点的 choice/bounds 按钮，
// 让引擎/SWF 自己 roll→apply 一次（逆向：点击流程读 [ev+0x100]；自己直调 roll 会与 SWF 的 roll 叠加成双 roll）。
// 找不到可点按钮就报错返回，不再兜底直调 roll。
static void event_choose_native(int k) {
    void* ev = g_worldEvent;
    if (!ev || !ev_alive()) { logf("eventnat: no live event"); return; }
    int curStage = 0;
    mc::read_bytes((char*)ev + 0xF8, &curStage, 4);
    if (curStage != 0) { logf("eventnat: stage=%d (not on choice page)", curStage); return; }
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((char*)ev + 0xE0, &begin, 8);
    mc::read_bytes((char*)ev + 0xE8, &end, 8);
    long long n = (begin && end > begin) ? (long long)(end - begin) / 0xF0 : 0;
    if (!begin || k < 0 || k >= n) { logf("eventnat: k=%d invalid (n=%lld)", k, n); return; }
    unsigned long long opt = begin + (unsigned long long)k * 0xF0;
    unsigned long long cur = 0;
    mc::read_bytes((char*)ev + 0x100, &cur, 8);
    if (cur) { logf("eventnat: already picked (ev+100=%llx) -> skip duplicate", cur); return; }
    char oname[64] = {0};
    read_string((const char*)opt, oname, sizeof(oname));
    // 找选项按钮：优先本事件生命周期内（born>=g_evLifeTick）且此刻可点的；其次任意可点的
    // choice<k>/bounds<k> → 任意 choice*/bounds*。逐个候选跳过不可点的，不让同名旧按钮挡住后面的活按钮。
    char wants[2][16] = {0};
    _snprintf_s(wants[0], 16, _TRUNCATE, "choice%d", k);
    _snprintf_s(wants[1], 16, _TRUNCATE, "bounds%d", k);
    const char* pf[2] = { "choice", "bounds" };
    void* b = nullptr;
    for (int tries = 0; tries < 25 && !b; ++tries) {
        for (int pass = 0; pass < 2 && !b; ++pass) {
            for (int wi = 0; wi < 2 && !b; ++wi) {
                for (int i = 0; i < g_btnN; ++i) {
                    if (!g_btnCache[i].ptr) continue;
                    if (pass == 0 && (long long)g_btnCache[i].born - (long long)g_evLifeTick < 0) continue;
                    if (!strcmp(g_btnCache[i].name, wants[wi]) && ev_btn_clickable(g_btnCache[i].ptr)) { b = g_btnCache[i].ptr; break; }
                }
            }
            for (int pi = 0; pi < 2 && !b; ++pi) {
                for (int i = 0; i < g_btnN; ++i) {
                    if (!g_btnCache[i].ptr) continue;
                    if (pass == 0 && (long long)g_btnCache[i].born - (long long)g_evLifeTick < 0) continue;
                    if (!strncmp(g_btnCache[i].name, pf[pi], strlen(pf[pi])) && ev_btn_clickable(g_btnCache[i].ptr)) { b = g_btnCache[i].ptr; break; }
                }
            }
        }
        if (!b) Sleep(20);
    }
    if (!b) { logf("eventnat: no clickable choice button (k=%d) -> abort", k); return; }
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("eventnat: no base"); return; }
    *(unsigned long long*)((char*)ev + 0x100) = opt;   // SWF roll 读 ev+0x100 → 必须先写再点
    logf("eventnat: k=%d opt=%p name=%s btn=%p", k, (void*)opt, oname, b);
    call_button(b, "eventnat", base);
}

// 2026-12-09 00:2x：dump 事件选项结构（找「选项对应哪项属性/阈值」）。
// 选项数组 ev+0xE0..+0xE8，stride 0xF0，+0 是名字；其余字段未知，先打 hex 找模式。
static void event_dump_options() {
    void* ev = get_world_event(-1);
    if (!ev) { logf("edump: no event"); return; }
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((char*)ev + 0xE0, &begin, 8);
    mc::read_bytes((char*)ev + 0xE8, &end, 8);
    long long n = (begin && end > begin) ? (long long)((long long)end - (long long)begin) / 0xF0 : 0;
    logf("edump: ev=%p begin=%llx end=%llx stride=0xF0 n=%lld", ev, begin, end, n);
    for (long long i = 0; i < n && i < 8; ++i) {
        unsigned char buf[0xF0];
        unsigned long long item = begin + (unsigned long long)i * 0xF0;
        if (!mc::read_bytes((void*)item, buf, sizeof(buf))) { logf("edump: [%lld] read fail", i); continue; }
        char nm[48] = {0};
        __try { read_string((const char*)item, nm, sizeof(nm)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        char hex[0xF0 * 3 + 8];
        int hu = 0;
        for (int b = 0; b < 0xF0 && hu < (int)sizeof(hex) - 4; ++b) hu += _snprintf_s(hex + hu, sizeof(hex) - hu, _TRUNCATE, "%02x ", buf[b]);
        logf("edump: [%lld] '%s' @%llx: %s", i, nm, item, hex);
        // 同时把 4 字节小整数扫一遍（找 0..7 的枚举 + 1..20 的阈值）
        char ints[512];
        int iu = 0;
        for (int off = 0; off + 4 <= 0xF0; off += 4) {
            unsigned int v = 0;
            memcpy(&v, buf + off, 4);
            if (v <= 0x20) iu += _snprintf_s(ints + iu, sizeof(ints) - iu, _TRUNCATE, "+%02X=%u ", off, v);
            if (iu < 0) break;
        }
        logf("edump: [%lld] small ints: %s", i, ints);
    }
}
// ---- 事件状态判定（2026-12-15 重构）----
// 唯一事实来源：当前 WorldEvent 对象 + 本事件生命周期内（born>=g_evLifeTick）创建的按钮。
// 逆向依据：选项向量 ev+0xE0/E8；选中项 ev+0x100（点选项按钮后由引擎写入）；
// 结果页按钮由 0x938DC0 构造（内部名 skip，普通/链/技能奖励共用）；技能替换面板按钮 spellN/passiveN。
// 不用 stage 数值：实测随事件而异（roll 中 1/2、有的 apply 后仍 2、二段 roll 时已 3）。
static bool ev_result_ready() {
    for (int i = 0; i < g_btnN; ++i) {
        if (!g_btnCache[i].ptr) continue;
        long long age = (long long)g_btnCache[i].born - (long long)g_evLifeTick;
        if (age >= 0 && !strcmp(g_btnCache[i].name, "skip")) return true;
    }
    return false;
}
static bool ev_panel_ready() {
    for (int i = 0; i < g_btnN; ++i) {
        if (!g_btnCache[i].ptr) continue;
        long long age = (long long)g_btnCache[i].born - (long long)g_evLifeTick;
        const char* nm = g_btnCache[i].name;
        // born 只记「本事件里出现过」，面板关闭后缓存条目还在 → 必须同时看按钮此刻还能不能点（impl/闭包非空）
        if (age >= 0 && (!strncmp(nm, "spell", 5) || !strncmp(nm, "passive", 7)) && ev_btn_clickable(g_btnCache[i].ptr)) return true;
    }
    return false;
}
static bool ev_btn_clickable(void* b) {
    if (!b) return false;
    void* impl = nullptr; void* clo = nullptr;
    mc::read_bytes((char*)b + 0xF0, &impl, 8);
    mc::read_bytes((char*)b + 0x98, &clo, 8);
    return impl != nullptr || clo != nullptr;
}
// 事件子状态：panel > settled > rolling > choose（选过 = ev+0x100 非空）
static const char* ev_sub_kind(void* ev) {
    if (ev_panel_ready()) return "panel";
    if (ev_result_ready()) return "settled";
    unsigned long long chosen = 0;
    if (ev) mc::read_bytes((char*)ev + 0x100, &chosen, 8);
    return chosen ? "rolling" : "choose";
}
// 选项（名字+属性）→ JSON 数组串，供 game_state.json 直接给出（属性在选项 +0x40）
static int ev_options_json(void* ev, char* out, int cap) {
    if (out && cap > 0) out[0] = 0;
    if (!ev || !out || cap <= 0) return 0;
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((char*)ev + 0xE0, &begin, 8);
    mc::read_bytes((char*)ev + 0xE8, &end, 8);
    long long n = (begin && end > begin) ? (long long)((long long)end - (long long)begin) / 0xF0 : 0;
    if (n < 0) n = 0; if (n > 8) n = 8;
    int used = 0;
    for (long long i = 0; i < n; ++i) {
        char nm[40] = {0}; char attr[16] = {0};
        __try {
            read_string((const char*)(begin + (unsigned long long)i * 0xF0), nm, sizeof(nm));
            read_string((const char*)(begin + (unsigned long long)i * 0xF0 + 0x40), attr, sizeof(attr));
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        int w = _snprintf_s(out + used, cap - used, _TRUNCATE, "%s{\"name\":\"%s\",\"attr\":\"%s\"}",
                            used ? "," : "", nm, attr);
        if (w < 0) break;
        used += w;
    }
    return (int)n;
}
//   state = rolling（roll 动画中）/ choose（有选项可选）/ settled（结果页已就绪）/ panel（技能替换面板）
//   options = ev+0xE0..+0xE8 的选项数组（stride 0xF0，名字在项首）
//   btns = 本事件生命周期内（born>=g_evLifeTick）创建、且名字是 choice*/bounds*/skip 的按钮
static void event_state_report() {
    void* ev = get_world_event(-1);
    if (!ev) { logf("estate: state=no-event"); return; }
    int stage = 0;
    mc::read_bytes((char*)ev + 0xF8, &stage, 4);
    unsigned long long begin = 0, end = 0;
    mc::read_bytes((char*)ev + 0xE0, &begin, 8);
    mc::read_bytes((char*)ev + 0xE8, &end, 8);
    long long nopt = (begin && end > begin) ? (long long)((long long)end - (long long)begin) / 0xF0 : 0;
    char names[512] = {0};
    int used = 0;
    for (long long i = 0; i < nopt && i < 8; ++i) {
        char nm[48] = {0};
        char attr[16] = {0};
        char ans[48] = {0};
        __try {
            read_string((const char*)(begin + (unsigned long long)i * 0xF0), nm, sizeof(nm));
            // 2026-12-09 00:2x：选项 +0x40 = 属性名（"cha"/"spd"/.../"none"），+0x45 = 结果答案键（"_CHARM_ANSW"；
            // 注意 +0x43/+0x44 是两个空字节，字符串从 +0x45 起）
            read_string((const char*)(begin + (unsigned long long)i * 0xF0 + 0x40), attr, sizeof(attr));
            read_string((const char*)(begin + (unsigned long long)i * 0xF0 + 0x45), ans, sizeof(ans));
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        int w = _snprintf_s(names + used, sizeof(names) - used, _TRUNCATE,
                            "%s%s(attr=%s,ans=%s)", used ? "," : "", nm, attr, ans);
        if (w < 0) break; used += w;
    }
    char btns[512] = {0};
    int bu = 0;
    for (int i = 0; i < g_btnN; ++i) {
        if (!g_btnCache[i].ptr) continue;
        long long age = (long long)g_btnCache[i].born - (long long)g_evLifeTick;
        int w = _snprintf_s(btns + bu, sizeof(btns) - bu, _TRUNCATE, "%s%s%+lld",
                            bu ? "," : "", g_btnCache[i].name, age);
        if (w < 0) break; bu += w;
    }
    // 2026-12-15：与状态机同一判据（panel/settled/rolling/choose；无选项且未选过 = playing）
    const char* state = ev_sub_kind(ev);
    if (!strcmp(state, "choose") && nopt == 0) state = "playing";
    logf("estate: state=%s ev=%p stage=%d options=%lld gold=%d [%s] btns(名+相对事件tick)=[%s]",
         state, ev, stage, nopt, read_adv_gold(), names, btns);
}

// 2026-12-09 00:3x：dump ev 里的字符串字段（找事件描述文本——描述第一句通常含猫名，用于匹配当前小队）。
// 扫 ev 前 0x400，每 8 字节位置尝试按 std::string（SSO 或堆指针 + size@+0x10）读出可打印内容。
static void event_dump_text() {
    void* ev = get_world_event(-1);
    if (!ev) { logf("evtext: no event"); return; }
    logf("evtext: ev=%p", ev);
    for (int off = 0; off < 0x400; off += 8) {
        char s[200] = {0};
        unsigned long long sz = 0;
        if (!mc::read_bytes((char*)ev + off + 0x10, &sz, 8)) continue;
        if (sz < 2 || sz > 190) continue;
        const char* data = nullptr;
        unsigned long long cap = 0;
        mc::read_bytes((char*)ev + off + 0x18, &cap, 8);
        if (cap <= 0x0F) data = (const char*)ev + off;              // SSO
        else if (!mc::read_bytes((char*)ev + off, &data, 8) || !data) continue;
        if ((uintptr_t)data < 0x10000) continue;
        __try { mc::read_string(data, s, sizeof(s)); } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        // 要求大部分是可打印 ASCII/UTF-8 高字节（中文）
        int printable = 0;
        for (const char* q = s; *q; ++q) { unsigned char c = (unsigned char)*q; if (c >= 0x20 || c >= 0x80) printable++; }
        if (printable >= 2 && (size_t)printable >= (strlen(s) / 2))
            logf("evtext: +0x%03X len=%llu cap=%llu '%s'", off, sz, cap, s);
    }
}
// 只打有 RTTI 名（glaiel::*）的，过滤噪音。
static void adv_dump() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    void* adv = nullptr;
    if (!base || !mc::read_bytes((void*)(base + 0x1402880), &adv, 8) || !adv) { logf("advdump: no adv"); return; }
    logf("advdump: adv=%p gold=%d", adv, read_adv_gold());
    for (int off = 0; off < 0x800; off += 8) {
        void* p = nullptr;
        if (!mc::read_bytes((char*)adv + off, &p, 8) || !p) continue;
        if ((uintptr_t)p < 0x10000) continue;
        char cls[96] = {0};
        __try { rtti_name(p, cls, sizeof(cls)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (cls[0] && cls[0] != '?') logf("advdump: +0x%03X -> %p %s", off, p, cls);
    }
}
// 对每个候选打印前 16 字节 + 尝试按 CatInfo 名字读（CatInfo 有 name 字段，见 read_cat）。
static void event_dump_ev() {
    void* ev = get_world_event(-1);
    if (!ev) { logf("evdump: no event"); return; }
    logf("evdump: ev=%p", ev);
    unsigned long long base = (unsigned long long)(hc_game_base());
    for (int off = 0; off < 0x300; off += 8) {
        void* p = nullptr;
        if (!mc::read_bytes((char*)ev + off, &p, 8) || !p) continue;
        if ((uintptr_t)p < 0x10000) continue;
        unsigned long long vp = 0;
        if (!mc::read_bytes(p, &vp, 8)) continue;
        char cls[96] = {0};
        __try { rtti_name(p, cls, sizeof(cls)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        logf("evdump: +0x%03X -> %p vp=%llx %s", off, p, vp - base, cls);
    }
}

// 2026-12-09 22:0x：事件猫/肉鸽队伍定位——在 Entity（ev+0x18 / adv+0x18）里找 CatData 指针。
// 只做「直接指针 + is_catdata」浅层扫描（cat_of 的 discover 在游戏线程太慢，需要再开）。
static void scan_entity_cats(void* ent, const char* tag) {
    if (!ent) { logf("%s: no entity", tag); return; }
    for (int off = 0; off < 0x800; off += 8) {
        void* p = nullptr;
        if (!mc::read_bytes((char*)ent + off, &p, 8) || !p) continue;
        if ((uintptr_t)p < 0x10000) continue;
        if (!mc::is_catdata(p)) continue;
        mc::CatInfo ci;
        mc::read_cat(p, ci);
        logf("%s: +0x%03X -> %p name=%s lv=%d stats=[%d,%d,%d,%d,%d,%d,%d]",
             tag, off, p, ci.name, ci.level,
             ci.stats[0], ci.stats[1], ci.stats[2], ci.stats[3], ci.stats[4], ci.stats[5], ci.stats[6]);
    }
}
static void event_cat_scan() {
    void* ev = get_world_event(-1);
    if (ev) {
        void* ent = nullptr;
        mc::read_bytes((char*)ev + 0x18, &ent, 8);
        logf("evcat: ev=%p entity=%p", ev, ent);
        scan_entity_cats(ent, "evcat");
    }
    unsigned long long base = (unsigned long long)(hc_game_base());
    void* adv = nullptr;
    if (base && mc::read_bytes((void*)(base + 0x1402880), &adv, 8) && adv) {
        void* ent = nullptr;
        mc::read_bytes((char*)adv + 0x18, &ent, 8);
        logf("advcat: adv=%p entity=%p", adv, ent);
        scan_entity_cats(ent, "advcat");
    }
}

// 2026-12-08 20:1x：实验——只写选中选项（ev+0x100），不调 roll，看 SWF 状态机是否自己推进
// （目标是消掉「我们调 roll + SWF 又调一次 roll」的重复动作）。
// 闭包 {vptr 0x1159590, WorldEvent*}；0x957800 只读 [+8]。
// 游戏自己播 "EventInTransition" 退场过渡 → 0x95A1F0 切场景 → 把旧事件 owner 组件 +0x4DB 置 1
// （引擎随后回收旧 EventScene/WorldEvent）。带防重入（[0x13FCB50+0x38] / [owner+0x4B0]）。
// 2026-12-08：观测「然后呢」按钮点击处理 0x9C8A70（调 0x9C8BD0）——记录 this 与调用者。
static void* g_9c8a70Orig = nullptr;
static void __fastcall hook_9c8a70(void* self) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    unsigned long long clo = 0;
    if (self) mc::read_bytes((char*)self + 0x98, &clo, 8);
    logf("obs: btn9c8a70 this=%p clo98=%p caller_rva=%llx", self, (void*)clo, (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*))g_9c8a70Orig)(self); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: btn9c8a70 fault"); }
}

// 2026-12-08：0x938DC0 = 结算时构造「然后呢」按钮（nativeflow：`[evt+0x1A60]+=0x60`，闭包拷进 evt+0x1A58）。
// 观测 a1/a2/a3（疑 evt / 文字key / 闭包），用于从 evt 反查按钮对象。

// 2026-12-08：0x9B9FF0 = callnative handler 派发（system, key, args）——点选项时 SWF 走这里到 0x936950。
// 记录参数，找「选项按钮对象」的 +0xA2 防重入位。限前 200 次避免刷屏。
static void* g_9b9ff0Orig = nullptr;
static volatile LONG g_9b9ff0N = 0;
static void __fastcall hook_9b9ff0(void* system, void* key, void* args, void* r9) {
    if (InterlockedIncrement(&g_9b9ff0N) <= 200) {
        void* ret = _ReturnAddress();
        unsigned long long base = (unsigned long long)(hc_game_base());
        logf("obs: handler9b9ff0 sys=%p key=%p args=%p caller_rva=%llx", system, key, args, (ret && base) ? (unsigned long long)ret - base : 0);
    }
    __try { ((void(__fastcall*)(void*, void*, void*, void*))g_9b9ff0Orig)(system, key, args, r9); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: handler9b9ff0 fault"); }
}

// 0x9B6BD0 SWF(AVM2) → native 分发桥接：ctx, 函数名(std::string*), 参数数组, r9, 第 5 参（栈上 [入口 rsp+0x28]）。
// 2026-12-15（buildid 27388741）：函数体逻辑未变（整体 +0x260 → 0x9BC860），但回退路径读第 5 参；
// 游戏调用者 0xBAE586 按 5 参调用且第 5 参 = ctx。hook 声明/转发补第 5 参，直接调用点也补 ctx。
// 2026-12-21（buildid 27557204）：整体 -0x2290 → 0x9BA5D0；逐条归一化对比 385 条指令等价，仅 6 个跳转表地址随平移（表内目标同 -0x2290），ABI 不变，5 参保持。
// 2026-12-21（buildid 27561992）：+0xE0 → 0x9BA6B0；归一化对比仍等价（仅 6 个跳转表基址 +0xE0），ABI 不变，5 参保持。
// 手动点选项时 SWF 脚本调它（lifecycle 报告），观测真实函数名+参数，用于回放。
static void* g_9b6bd0Orig = nullptr;
static void* g_lastAvm2Ctx = nullptr;   // 最近一次 callnative 的 ctx（事件 UI 系统对象）
static void* g_pickCtx = nullptr;       // 「点选项」链的 ctx（name=="setupResult" 那次）
static void* g_doTransCtx = nullptr;    // DoTransition 的 ctx（事件结束回地图）
static void* g_doTransArgs = nullptr;   // DoTransition 的 args
static void __fastcall hook_9b6bd0(void* ctx, void* nameStr, void* args, void* r9, void* a5) {
    g_lastAvm2Ctx = ctx;
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    char nm[128] = {0};
    if (nameStr) {
        unsigned long long sz = 0;
        mc::read_bytes((char*)nameStr + 0x10, &sz, 8);
        if (sz > 0 && sz < 128) {
            const char* data = (sz <= 15) ? (const char*)nameStr : (const char*)*(unsigned long long*)nameStr;
            mc::read_string(data, nm, sizeof(nm));
        }
    }
    if (!strcmp(nm, "setupResult")) g_pickCtx = ctx;
    if (!strcmp(nm, "DoTransition")) { g_doTransCtx = ctx; g_doTransArgs = args; }
    // 2026-12-09：事件描述文本由 InitDialogText 设置——dump args 结构，准备解文本（禁 OCR/GUI，只能读内存）
    if (!strcmp(nm, "InitDialogText") && args) {
        static int dlgDumpN = 0;
        if (dlgDumpN < 2) {
            ++dlgDumpN;
            logf("dlgtext: args=%p", args);
            for (int off = 0; off < 0x200; off += 0x10) {
                unsigned long long w0 = 0, w1 = 0;
                if (!mc::read_bytes((char*)args + off, &w0, 8)) break;
                mc::read_bytes((char*)args + off + 8, &w1, 8);
                logf("dlgtext +%03X: %016llx %016llx", off, w0, w1);
            }
        }
    }
    // 空名 callnative 是「点选项」的关键（roll 触发）；记录调用者看 SWF 二次触发从哪来
    logf("obs: avm2 callnative name=%s ctx=%p args=%p caller_rva=%llx", nm, ctx, args,
         (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*, void*, void*, void*, void*))g_9b6bd0Orig)(ctx, nameStr, args, r9, a5); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: avm2 fault"); }
}

// 2026-12-07：pick_v2——走 SWF 分发层（0x9B6BD0），不直接调状态回调。
// 手动点击实测序列：callnative(空名)→roll；callnative("setupResult")→apply；PlayVoice 是 SWF 侧音效（可缺）。

// 2026-12-08：0x3AA740 = MapScreen::init 注册的节点点击 lambda（手动点节点入口）。
// rcx=MapScreen 或捕获对象、rdx=&node。hook 记录 MapScreen，供 enter_node2 使用。
static void* g_3aa740Orig = nullptr;
static void* g_mapScreen = nullptr;
// 2026-12-13：地图节点列表（idx/type/visited/sel/name）——给「读地图节点」和状态机诊断用
static void map_nodes_dump() {
    unsigned long long base = (unsigned long long)hc_game_base();
    void* adv = nullptr;
    if (base) mc::read_bytes((char*)(base + 0x1400D10), &adv, 8);
    void* ms = g_mapScreen;
    if (!ms && adv) {
        void* run = nullptr;
        mc::read_bytes((char*)adv + 0x18, &run, 8);
        if (run) mc::read_bytes((char*)run + 8, &ms, 8);
    }
    if (!ms) { logf("map_nodes: no mapScreen"); return; }
    int cnt = 0;
    void* arr = nullptr;
    mc::read_bytes((char*)ms + 0x7C, &cnt, 4);
    mc::read_bytes((char*)ms + 0x80, &arr, 8);
    logf("map_nodes: ms=%p cnt=%d arr=%p", ms, cnt, arr);
    if (arr && cnt > 0 && cnt < 200) {
        for (int i = 0; i < cnt; i++) {
            void* n = nullptr;
            mc::read_bytes((char*)arr + i * 8, &n, 8);
            if (!n) continue;
            int type = 0;
            unsigned char vis = 0;
            unsigned int sel = 0;
            mc::read_bytes((char*)n + 0x158, &type, 4);
            mc::read_bytes((char*)n + 0x188, &vis, 1);
            mc::read_bytes((char*)n + 0x18C, &sel, 4);
            char nm[64] = {0};
            read_game_stdstring((unsigned char*)n + 0x50, 0, nm, sizeof(nm));
            logf("map_node: idx=%d type=%d visited=%d sel=%d name=%s", i, type, vis, sel & 0xFF, nm);
        }
    }
}
static void* g_lastMapNode = nullptr;
static void __fastcall hook_3aa740(void* self, void** nodePtr) {
    // this 是捕获对象；[this+8] 才是 MapScreen（实测：this+8 对象 +0x7C=22 节点、+0x80 数组）
    if (self) mc::read_bytes((char*)self + 8, &g_mapScreen, 8);
    if (nodePtr) mc::read_bytes((char*)nodePtr, &g_lastMapNode, 8);
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    logf("obs: nodeclick this=%p node=%p caller_rva=%llx", self, g_lastMapNode, (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*, void**))g_3aa740Orig)(self, nodePtr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: nodeclick fault"); }
}

// 2026-12-08：进节点 v2——调 MapScreen::EnterNode **函数起点 0x3A68D0**（旧 0x3A0EB0）。
// 更正：旧文档的 0x3A0FC0 / 0x3A69E0 都落在一条 7 字节指令中间（+0x110），不是有效入口；直调必崩（16:36 崩 0x3B2960 同因）。
// 原生全链路：过渡/音效/清理/防重入。
// 前置（agent-enternode-report §推荐方案A）：ms+0x1E8==0、ms+0x4B0==0、adv+0x38==0、ms+0xA8==null、node+0x188==0。
static void* g_lastExitNode = nullptr;   // enter_node2 进 t=3 节点时缓存（hook_3a7800 补地图名用）
static char  g_lastExitName[64] = {0};   // 进入前读到的出口名（EnterNode 会把它清空）
static void enter_node2(int wantIdx = -1, bool force = false) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("enter2: no base"); return; }
    void* adv = nullptr;
    mc::read_bytes((char*)(base + 0x1400D10), &adv, 8);
    if (!adv) { logf("enter2: no adv"); return; }
    void* ms = g_mapScreen;   // 2026-12-08：hook_map_update 每帧缓存（MapScreen 运行时定位）
    if (!ms) {
        void* run = nullptr;
        mc::read_bytes((char*)adv + 0x18, &run, 8);
        if (run) mc::read_bytes((char*)run + 8, &ms, 8);
    }
    if (!ms) { logf("enter2: no ms"); return; }
    // 2026-12-08：复现手动 lambda（真实地址 0x3B0050，hook EnterNode 抓到 caller=0x3B0081）：
    //   前置 = 0x3A7B80(ms)——读 ms+0xA8 交互对象、ms+0xA0 选中节点，返回 al；al!=0 = 拒绝/已处理。
    //   然后 node+0x188==0 → 调 EnterNode(ms,node)。
    char pre = 0;
    __try { pre = ((char(__fastcall*)(void*))(base + 0x3A5320))(ms); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("enter2: precheck fault"); return; }
    if (pre != 0) { logf("enter2: precheck rejected al=%d", (int)pre); return; }
    unsigned char b1 = 0, b2 = 0, b3 = 0;
    void* inter = nullptr;
    mc::read_bytes((char*)ms + 0x1E8, &b1, 1);    // 已进入节点
    mc::read_bytes((char*)ms + 0x4B0, &b2, 1);    // 节点过渡中
    mc::read_bytes((char*)adv + 0x38, &b3, 1);    // 冒险管理器空闲
    mc::read_bytes((char*)ms + 0xA8, &inter, 8);  // 进行中的交互对象
    if (b1 || b2 || b3 || inter) {
        logf("enter2: busy 1E8=%d 4B0=%d adv38=%d A8=%p", b1, b2, b3, inter); return;
    }
    int cnt = 0;
    mc::read_bytes((char*)ms + 0x7C, &cnt, 4);
    void* arr = nullptr;
    mc::read_bytes((char*)ms + 0x80, &arr, 8);
    if (!arr || cnt <= 0 || cnt > 200) { logf("enter2: bad arr cnt=%d", cnt); return; }
    void* node = nullptr;
    int nodeIdx = -1;
    // 2026-12-08：可进节点 = +0x18C 低字节==1 且未访问（只读实测；已访问的也保持 1，故排除）。
    for (int i = 0; i < cnt && i < 200; i++) {
        void* n2 = nullptr;
        mc::read_bytes((char*)arr + i * 8, &n2, 8);
        if (!n2) continue;
        if (wantIdx >= 0 && i != wantIdx) continue;
        unsigned char marked = 0;
        uint32_t sel = 0;
        mc::read_bytes((char*)n2 + 0x188, &marked, 1);
        mc::read_bytes((char*)n2 + 0x18C, &sel, 4);
        if (force ? (wantIdx == i) : (!marked && (sel & 0xFF) == 1)) { node = n2; nodeIdx = i; break; }
    }
    if (!node) { logf("enter2: no selectable node (cnt=%d)", cnt); return; }
    char nodeNamePre[64] = {0};
    {
        read_game_stdstring((unsigned char*)node + 0x50, 0, nodeNamePre, sizeof(nodeNamePre));
        logf("enter2: pre EnterNode node=%p node_50='%s'", node, nodeNamePre);
        if (nodeNamePre[0]) { strncpy_s(g_lastExitName, sizeof(g_lastExitName), nodeNamePre, _TRUNCATE); g_lastExitNode = node; }
    }
    // 2026-12-08 22:1x：exit 节点（+0x158==3）实验路径 P2——进节点前补一次结算 0x3A7C70(ms)。
    // 依据 exit-deep 候选 A：t=3 分支不调 0x3A7C70，地图可能处于「未结算」状态。只在 run\exit_p2.flag 存在时启用。
    {
        int nodeType = 0;
        mc::read_bytes((char*)node + 0x158, &nodeType, 4);
        if (nodeType == 3) {
            g_lastExitNode = node;   // hook_3a7800 补地图名用（见该处注释）
            WIN32_FILE_ATTRIBUTE_DATA pfad;
            bool p2 = GetFileAttributesExA(mp("run\\exit_p2.flag"), GetFileExInfoStandard, &pfad) != 0;
            if (p2) {
                __try {
                    ((void(__fastcall*)(void*))(base + 0x3A5410))(ms);
                    logf("enter2: P2 settle 0x3A7C70 done ms=%p", ms);
                } __except (EXCEPTION_EXECUTE_HANDLER) { logf("enter2: P2 settle fault"); }
            } else {
                logf("enter2: exit node, P2 off (no run\\exit_p2.flag)");
            }
        }
    }
    // 2026-12-08 19:4x（子智能体静态 + 真机对照）：0x3A7C70 结算时按 [ms+0xA0]+0x50（玩家位置 marker 的
    // 当前节点）标记 visited，EnterNode 本身不写 visited。程序化缺的正是「玩家已站在目标节点」这一步。
    // 写 marker+0x50（+0x58 下一跳 / +0x60 终点 / +0x68 进度 清零），**不写 ms+0xA0**（那是 marker 对象指针）。
    void* tok = nullptr;
    mc::read_bytes((char*)ms + 0xA0, &tok, 8);
    if (!tok) { logf("enter2: no pos marker (ms+A0=0)"); return; }
    // 2026-12-08 20:0x：诊断「小队位置显示」——marker 的 transform(+0x48) 与节点坐标(node+0x180→+0x70)。
    {
        void* tr = nullptr; unsigned long long n180 = 0;
        double mx = 0, my = 0, nx = 0, ny = 0;
        mc::read_bytes((char*)tok + 0x48, &tr, 8);
        mc::read_bytes((char*)node + 0x180, &n180, 8);
        if (tr) { mc::read_bytes((char*)tr + 0x80, &mx, 8); mc::read_bytes((char*)tr + 0x88, &my, 8); }
        if (n180) { mc::read_bytes((char*)(uintptr_t)n180 + 0x70, &nx, 8); mc::read_bytes((char*)(uintptr_t)n180 + 0x78, &ny, 8); }
        logf("enter2: tr=%p marker_pos=(%.1f,%.1f) n180=%p node_pos=(%.1f,%.1f)", tr, mx, my, (void*)n180, nx, ny);
    }
    __try {
        *(void**)((char*)tok + 0x50) = node;
        *(void**)((char*)tok + 0x58) = nullptr;
        *(void**)((char*)tok + 0x60) = nullptr;
        *(double*)((char*)tok + 0x68) = 0.0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("enter2: marker write fault"); return; }
    logf("enter2: pos marker=%p set node=%p", tok, node);
    // 2026-12-08 20:0x：视觉吸附（修「小队位置显示」）——调 0x230030(marker, &node+0x50, node)：
    // marker 工厂（0x3B1B90）绑节点时也走它（写 transform 坐标 [obj+0x48]→+0x80/+0x88）。
    __try {
        ((void(__fastcall*)(void*, void*, void*))(base + 0x22D3B0))(tok, (char*)node + 0x50, node);
        logf("enter2: rebound via 0x230030");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("enter2: 0x230030 fault"); }
    // 2026-12-08：**不写 ms+0xA0**——手动 lambda（0x3B0050）不写它，只调 EnterNode(ms,node)。
    // 之前照 12-07 文档写 ms+0xA0=node，疑为 2 秒后崩 0x3A3EB7 的差异来源。
    logf("enter2: ms=%p node=%p idx=%d -> EnterNode 0x3A68D0", ms, node, nodeIdx);
    __try { ((void(__fastcall*)(void*, void*))(base + 0x3A4070))(ms, node); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("enter2: fault"); }
    // 2026-12-08 22:2x：exit 的换图失败在「node+0x50 地图名为空」。这里看 EnterNode 之后有没有被填、
    // marker+0x50 有没有被改（判断名字/位置该由谁写）。
    __try {
        char nn[64] = {0};
        read_game_stdstring((unsigned char*)node + 0x50, 0, nn, sizeof(nn));
        void* afterMarker = nullptr;
        if (tok) mc::read_bytes((char*)tok + 0x50, &afterMarker, 8);
        logf("enter2: after EnterNode node_50='%s' marker_50=%p node=%p", nn, afterMarker, node);
        // 2026-12-08 23:4x：EnterNode 清空节点名，而事件切换 0x3B2850（+0x6D8=0xB 后读 [node]+0x50）
        // 与换图 0x3A7800 都要它 —— 空名 → 事件加载失败/黑屏（StacyMutant1 实测）。这里写回（命令线程读名可靠）。
        if (!nn[0] && nodeNamePre[0]) {
            size_t len = strlen(nodeNamePre);
            unsigned long long cap = 0;
            mc::read_bytes((char*)node + 0x50 + 0x18, &cap, 8);
            if (len > 0 && len < 0x10 && cap >= 0x0F) {
                memcpy((char*)node + 0x50, nodeNamePre, len + 1);
                *(unsigned long long*)((char*)node + 0x50 + 0x10) = (unsigned long long)len;
                logf("enter2: restored node_50='%s' (cap=%llu)", nodeNamePre, cap);
            } else {
                logf("enter2: restore skipped len=%zu cap=%llu", len, cap);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    logf("enter2: returned");
}



// 旧路径：直接 0x3CA870 切场景（跳过过渡；无防重入；旧事件不立即清——仅调试对照用）

// 2026-12-07：v2——构造「然后呢」原生闭包，调 0x95A360（手动点击的真实 handler）。
// 闭包（hook 实测）：{vtable base+0x1158B08, +8 flag=0, +0x10 WorldEvent*, +0x18 内嵌 GON Value 0xB0}
// Value：type(string)=1 @+0xA8；string 对象在 +0x68 与 +0x88 各一份（hook 实测 +0x68 有名字，0x95C6A0 读 +0x88）。
// 0x95A360 内部：0x95340 取 adv → 0x95C6A0 读名字 → 0x3CA870 切场景 → 旧 owner +0x4DB=1。

// 2026-12-15 16:0x：WorldEvent 构造函数（0x2F3EF0，lea rax,[rip+..]; mov [rcx],rax = vptr 0xF3BA18）。
// 事件刚建就缓存实例：首个事件原来靠 init 里 spawn 的 ev_scan_thread 全内存扫（实测 4.2s 才找到），
// 期间 det_event 的 g_worldEvent 为空 → game_state.json 停在 EVENT/? 4 秒多。
static void* g_evCtorOrig = nullptr;
static void* __fastcall hook_ev_ctor(void* self, void* a2, void* a3, void* a4) {
    // 构造函数返回 this（caller: mov rsi, rax；hook 写 void 会丢 rax → 崩 0x2F3DEC）
    void* ret = self;
    if (g_evCtorOrig)
        ret = ((void*(__fastcall*)(void*, void*, void*, void*))g_evCtorOrig)(self, a2, a3, a4);
    if (self) {
        unsigned long long base = (unsigned long long)(hc_game_base());
        unsigned long long vp = 0;
        mc::read_bytes(self, &vp, 8);
        if (base && vp == base + 0xF3BA18) {
            g_worldEvent = self;
            logf("evctor: ev=%p", self);
        } else {
            logf("evctor: self=%p vp=%llx (not WorldEvent)", self, vp);
        }
    }
    return ret;
}
// 2026-12-07：抓「进事件」的动作——EventScene::init 的事件名参数 + 切场景名
static void* g_evInitOrig = nullptr;
static void __fastcall hook_ev_init(void* self, const void* nameStr, bool arg) {
    __try {
        char nm[128] = {0};
        if (nameStr) {
            unsigned long long sz = 0;
            mc::read_bytes((const char*)nameStr + 0x10, &sz, 8);
            if (sz > 0 && sz < 128) {
                const char* data = (sz <= 15) ? (const char*)nameStr : (const char*)*(unsigned long long*)nameStr;
                mc::read_string(data, nm, sizeof(nm));
            }
        }
        logf("event: init name=%s", nm);
        g_evLifeTick = GetTickCount();   // 2026-12-09：事件生命周期打点（取选项按钮只认这之后创建的）
        g_tickEvent = GetTickCount();    // 2026-12-09 状态机：事件场景 tick（scene_now 用）
        // 2026-12-08 20:1x：事件出现就后台预扫 WorldEvent（不阻塞帧），pick 时直接命中。
        if (InterlockedCompareExchange(&g_evScanBusy, 1, 0) == 0) {
            HANDLE th = CreateThread(nullptr, 0, ev_scan_thread, nullptr, 0, nullptr);
            if (th) CloseHandle(th); else InterlockedExchange(&g_evScanBusy, 0);
        }
        // 2026-12-08 20:1x：从 EventScene(self) 的字段里找 WorldEvent*（vptr 0xF3BA18）并缓存——
        // 替代 __event_pick__ 时全内存扫 2GB（上次就是缓存失效后扫了 7 秒，带鱼报卡顿）。
        if (self) {
            unsigned long long base = (unsigned long long)(hc_game_base());
            for (int off = 0; off < 0x800; off += 8) {
                void* p = nullptr;
                if (!mc::read_bytes((char*)self + off, &p, 8) || !p) continue;
                unsigned long long vp = 0;
                if (mc::read_bytes(p, &vp, 8) && base && vp == base + 0xF3BA18) {
                    g_worldEvent = p;
                    logf("event: worldEvent cached self+0x%x = %p", off, p);
                    break;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ((void(__fastcall*)(void*, const void*, bool))g_evInitOrig)(self, nameStr, arg);
}

static void* g_evSwOrig = nullptr;
static void __fastcall hook_ev_switch(void* adv, const void* nameStr) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    __try {
        char nm[128] = {0};
        if (nameStr) {
            unsigned long long sz = 0;
            mc::read_bytes((const char*)nameStr + 0x10, &sz, 8);
            if (sz > 0 && sz < 128) {
                const char* data = (sz <= 15) ? (const char*)nameStr : (const char*)*(unsigned long long*)nameStr;
                mc::read_string(data, nm, sizeof(nm));
            }
        }
        logf("event: switch name=%s caller_rva=%llx", nm, (ret && base) ? (unsigned long long)ret - base : 0);
        // 2026-12-08 20:1x：从冒险管理器(adv)的字段里找 WorldEvent*（vptr 0xF3BA18），缓存无扫描。
        if (adv) {
            unsigned long long b2 = (unsigned long long)(hc_game_base());
            for (int off = 0; off < 0x800; off += 8) {
                void* p = nullptr;
                if (!mc::read_bytes((char*)adv + off, &p, 8) || !p) continue;
                unsigned long long vp = 0;
                if (mc::read_bytes(p, &vp, 8) && b2 && vp == b2 + 0xF3BA18) {
                    g_worldEvent = p;
                    logf("event: worldEvent from adv+0x%x = %p", off, p);
                    break;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ((void(__fastcall*)(void*, const void*))g_evSwOrig)(adv, nameStr);
}

// 2026-12-08 20:4x（event-deep 静态）：结算页「然后呢」按钮由工厂 0x95EA60 创建（返回 rax=按钮对象，
// 闭包在 btn+0x98，闭包 vtable 0x115EAB0、+8=WorldEvent*）。hook 工厂缓存 btn，再调
// 0x9CE600(btn) = 完整点击（防重入 + 闭包 + 音效/动画 0x97cba0）。旧文档的 0x9C8BD0/0x9C8A70 在 1.2 上是别的函数。

// 2026-12-07：观测手动 UI 路径（装备线经验：先 hook 观测真实 UI 的完整序列与参数，再程序化复刻；
// 直接调底层 = 半残）。以下只是观测，不改变行为。
// 0x936950 RollOutcome(evt) / 0x937180 ApplyOutcome(evt)：选项点击链路。
static void* g_evRollOrig = nullptr;
static void __fastcall hook_ev_roll(void* evt) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (evt) g_worldEvent = evt;   // 2026-12-08 20:0x：缓存 WorldEvent，替代全内存扫
    logf("obs: roll evt=%p caller_rva=%llx", evt, (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*))g_evRollOrig)(evt); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: roll fault"); }
}
static void* g_evApplyOrig = nullptr;
static void __fastcall hook_ev_apply(void* evt) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (evt) g_worldEvent = evt;   // 2026-12-08 20:0x：缓存 WorldEvent，替代全内存扫
    logf("obs: apply evt=%p caller_rva=%llx", evt, (ret && base) ? (unsigned long long)ret - base : 0);
    __try { ((void(__fastcall*)(void*))g_evApplyOrig)(evt); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: apply fault"); }
    // 2026-12-08：结算落盘（jsonl）——apply 之后读事件名/结果文本，比在 pick 里写更可靠
    // （roll-only 模式下 apply 由 SWF 层稍后触发，pick 时结果还没出来）。
    if (evt) {
        __try {
            char ename[64] = {0}; char txt[256] = {0}; int stage = 0;
            read_game_stdstring((unsigned char*)evt, 0x1A10, ename, sizeof(ename));
            read_wstring((const char*)evt + 0x108, txt, sizeof(txt));
            mc::read_bytes((char*)evt + 0xF8, &stage, 4);
            // 2026-12-08：text 里的裸换行会破坏 jsonl，换成空格
            for (char* q = txt; *q; ++q) { if (*q == '\r' || *q == '\n') *q = ' '; }
            const char* p = mp("run\\event_results.jsonl");
            FILE* f = nullptr;
            if (fopen_s(&f, p, "a") == 0 && f) {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "{\"t\":\"%04d-%02d-%02dT%02d:%02d:%02d\",\"event\":\"%s\",\"stage\":%d,\"text\":\"%s\"}\n",
                        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ename, stage, txt);
                fclose(f);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}
// 0x957800 「然后呢」_Do_call(closure{vptr, evt})。
// 0x95A360「然后呢」真实 handler（手动点击实测入口，caller_rva=0x95A3B6）：
// 闭包 {+8=flag(byte), +0x10=WorldEvent*, +0x18=内嵌 GON Value（event_now 名字）}。
// 0x3A5F30(adv, out, mode, node) → out：解析下一场景名（node+0x50 优先，空则事件池）。
static void* g_evNameOrig = nullptr;
static void* __fastcall hook_ev_name(void* adv, void* out, void* mode, void* node) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    char nm[64] = {0};
    if (node) read_game_stdstring((unsigned char*)node, 0x50, nm, sizeof(nm));
    logf("obs: name adv=%p node=%p node_name=%s caller_rva=%llx", adv, node, nm, (ret && base) ? (unsigned long long)ret - base : 0);
    void* r = nullptr;
    __try { r = ((void*(__fastcall*)(void*, void*, void*, void*))g_evNameOrig)(adv, out, mode, node); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: name fault"); return nullptr; }
    char res[64] = {0};
    if (out) read_game_stdstring((unsigned char*)out, 0, res, sizeof(res));
    logf("obs: name -> %s", res);
    return r;
}


// 2026-12-08：进节点诊断——hook EnterNode 函数起点 0x3A68D0，记录真实调用者（12-07 文档的
// 0x3AA740/0x3A2270 链经字节核对不可信：两点都落在函数中间，见 tmp/20261208-enternode/report.md）。
static void* g_enterNodeOrig = nullptr;
static void __fastcall hook_enter_node(void* ms, void* node) {
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    int b1 = 0, b2 = 0;
    mc::read_bytes((char*)ms + 0x1E8, &b1, 1);
    mc::read_bytes((char*)ms + 0x4B0, &b2, 1);
    char extra[256];
    _snprintf_s(extra, sizeof(extra), _TRUNCATE,
                "{\"caller_rva\":\"%llx\",\"ms\":\"%llx\",\"node\":\"%llx\",\"1E8_before\":%d,\"4B0_before\":%d}",
                (ret && base) ? (unsigned long long)ret - base : 0,
                (unsigned long long)ms, (unsigned long long)node, b1, b2);
    write_text_file(mp("run\\enter_node_diag.json"), extra);
    logf("obs: enterNode ms=%p node=%p caller_rva=%llx 1E8=%d 4B0=%d",
         ms, node, (ret && base) ? (unsigned long long)ret - base : 0, b1, b2);
    if (node) {
        int ntype = 0;
        mc::read_bytes((char*)node + 0x158, &ntype, 4);
        if (ntype == 12) g_tickShop = GetTickCount();   // 2026-12-09 状态机：进商店节点（类型 12）
    }
    // 2026-12-08 23:4x：EnterNode 会清空 node+0x50（节点名），而事件切换 0x3B2850（写 +0x6D8=0xB 后读
    // [closure.node]+0x50）与换图 0x3A7800 都读它——名字空 → 事件名空 → 黑屏（StacyMutant1 实测）。
    // 先缓存、返回后写回（SSO，长度 <16）。
    char nodeName[64] = {0};
    if (node) __try { read_game_stdstring((unsigned char*)node + 0x50, 0, nodeName, sizeof(nodeName)); }
              __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { ((void(__fastcall*)(void*, void*))g_enterNodeOrig)(ms, node); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: enterNode fault"); }
    if (node && nodeName[0]) {
        char after[64] = {0};
        __try { read_game_stdstring((unsigned char*)node + 0x50, 0, after, sizeof(after)); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (!after[0]) {
            size_t len = strlen(nodeName);
            unsigned long long cap = 0;
            __try {
                mc::read_bytes((char*)node + 0x50 + 0x18, &cap, 8);
                if (len > 0 && len < 0x10 && cap >= 0x0F) {
                    memcpy((char*)node + 0x50, nodeName, len + 1);
                    *(unsigned long long*)((char*)node + 0x50 + 0x10) = (unsigned long long)len;
                    logf("obs: enterNode restored node_50='%s'", nodeName);
                } else {
                    logf("obs: enterNode node_50 cleared, restore skipped (len=%zu cap=%llu)", len, cap);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) { logf("obs: enterNode restore fault"); }
        }
    }
    __try { dump_map_state(ms); } __except (EXCEPTION_EXECUTE_HANDLER) {}   // 2026-12-08 22:4x：进节点后立刻刷新地图状态
    __try {
        int a1 = 0, a2 = 0;
        mc::read_bytes((char*)ms + 0x1E8, &a1, 1);
        mc::read_bytes((char*)ms + 0x4B0, &a2, 1);
        logf("obs: enterNode returned 1E8=%d 4B0=%d", a1, a2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ===== 2026-12-08 22:0x：出口 exit0 崩溃诊断（只读观测，不改游戏行为）=====
// 程序化进 exit0 后游戏直接退出：事件日志 0xc0000005 @ RVA 0x9641B4（cmp [rsi+0xA8],3，rsi 无效）。
// 静态链见 dst/notes/mewgenics/analysis/2026-12-08-exit-deep.md：EnterNode(0x3A68D0) 的 t=3 分支
// → 0x3B17C0 注册 FadeToBlack → 回调 0x3B2590 设冒险组件 +0x6D8=0xC → 换图链；该分支不调 0x3A7C70 结算。
// 这一组只回答四件事：链路走到哪一步、结算有没有发生、A0/A8 是不是空、崩时线程/调用栈。
static void* g_exitRegOrig = nullptr;     // 0x3B17C0 exit 注册
static void* g_exitFadeOrig = nullptr;    // 0x3B2590 淡出回调
static void* g_exitSettleOrig = nullptr;  // 0x3A7C70 结算/回地图

static void __fastcall hook_exit_reg(void* sceneObj, void* comp, void* a3, void* a4) {
    int busy = 0;
    if (sceneObj) mc::read_bytes((char*)sceneObj + 0x4B0, &busy, 4);
    logf("exit_diag: reg rcx=%p rdx=%p r8=%p r9=%p 4B0=%d tid=%lu",
         sceneObj, comp, a3, a4, busy, (unsigned long)GetCurrentThreadId());
    // 2026-12-08 22:0x：区分「游戏在 0x3B17C0 内部真的抛了异常」还是「trampoline 调用坏了」——
    // 记异常码 + 异常地址（相对模块）。地址在 0x9641B4 附近 = 游戏内部；在 dll 里 = trampoline 问题。
    EXCEPTION_POINTERS* xp = nullptr;
    __try {
        if (g_exitRegOrig) ((void(__fastcall*)(void*, void*, void*, void*))g_exitRegOrig)(sceneObj, comp, a3, a4);
        xp = nullptr;
    }
    __except (xp = GetExceptionInformation(), EXCEPTION_EXECUTE_HANDLER) {
        unsigned long long base = (unsigned long long)(hc_game_base());
        unsigned long long ea = 0, code = 0;
        if (xp && xp->ExceptionRecord) {
            code = xp->ExceptionRecord->ExceptionCode;
            unsigned long long a = (unsigned long long)xp->ExceptionRecord->ExceptionAddress;
            ea = (base && a > base) ? a - base : a;
        }
        logf("exit_diag: reg fault code=0x%llX addr_rva=0x%llX (0x9641B4 附近=游戏内部；dll 内=trampoline)",
             code, ea);
    }
}

// closure 布局（exit-deep §1.5）：{ +8 = 冒险组件, +0x10 = node }
static void __fastcall hook_exit_fade(void* closure) {
    void* comp = nullptr; void* node = nullptr;
    int nodeType = -1, trans = -999, stageBefore = -1, stageAfter = -1;
    if (closure) {
        mc::read_bytes((char*)closure + 8, &comp, 8);
        mc::read_bytes((char*)closure + 0x10, &node, 8);
        if (node) {
            mc::read_bytes((char*)node + 0x158, &nodeType, 4);
            mc::read_bytes((char*)node + 0x134, &trans, 4);
        }
        if (comp) mc::read_bytes((char*)comp + 0x6D8, &stageBefore, 4);
    }
    logf("exit_diag: fade closure=%p comp=%p node=%p node_type=%d trans_id=%d stage_before=%d tid=%lu",
         closure, comp, node, nodeType, trans, stageBefore, (unsigned long)GetCurrentThreadId());
    __try { if (g_exitFadeOrig) ((void(__fastcall*)(void*))g_exitFadeOrig)(closure); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("exit_diag: fade fault"); }
    if (comp && mc::read_bytes((char*)comp + 0x6D8, &stageAfter, 4))
        logf("exit_diag: fade returned stage_after=%d", stageAfter);
}

static void __fastcall hook_exit_settle(void* ms) {
    void* marker = nullptr; void* markerNode = nullptr; void* pending = nullptr; void* pendingNode = nullptr;
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)hc_game_base();
    if (ms) {
        mc::read_bytes((char*)ms + 0xA0, &marker, 8);
        mc::read_bytes((char*)ms + 0xA8, &pending, 8);
        if (marker) mc::read_bytes((char*)marker + 0x50, &markerNode, 8);
        if (pending) mc::read_bytes((char*)pending + 0x50, &pendingNode, 8);
    }
    logf("exit_diag: settle ms=%p A0=%p A0_50=%p A8=%p A8_50=%p caller_rva=%llx",
         ms, marker, markerNode, pending, pendingNode,
         (ret && base) ? (unsigned long long)((uintptr_t)ret - base) : 0ull);
    __try { if (g_exitSettleOrig) ((void(__fastcall*)(void*))g_exitSettleOrig)(ms); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("exit_diag: settle fault"); }
    // 2026-12-08 22:4x：结算会改 visited / 重算 +0x18C（可进），结算后立刻刷新地图状态（常装，见安装处）。
    __try { dump_map_state(ms); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 进程级兜底：游戏静默退进程、无弹窗 = 顶层 SEH/std::terminate 吃货，静态看不到。
// UEF 只在不被人处理时触发，正好是「静默退出」那一刻。只记第一次（崩溃后进程必退）。
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    static LONG once = 0;
    if (InterlockedExchange(&once, 1) != 0) return EXCEPTION_CONTINUE_SEARCH;
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    CONTEXT* c = ep->ContextRecord;
    uintptr_t rip = (uintptr_t)c->Rip;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    ULONG_PTR avWhat = 0, avAddr = 0;
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
        avWhat = ep->ExceptionRecord->ExceptionInformation[0];
        avAddr = ep->ExceptionRecord->ExceptionInformation[1];
    }
    char stk[1200] = {0};
    int sl = 0;
    uint64_t* sp = (uint64_t*)c->Rsp;
    for (int i = 0; i < 64 && sl < (int)sizeof(stk) - 24; ++i) {
        uint64_t v = 0;
        __try { v = sp[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (v > base && v < base + 0x2000000ull)
            sl += _snprintf_s(stk + sl, (size_t)(sizeof(stk) - sl), _TRUNCATE, "0x%llX ",
                              (unsigned long long)(v - base));
    }
    char body[2200] = {0};
    _snprintf_s(body, sizeof(body), _TRUNCATE,
                "code=0x%lX rva=0x%llX rip=%p tid=%lu\n"
                "rcx=%p rdx=%p rsi=%p rdi=%p r8=%p r9=%p rsp=%p\n"
                "av_what=%llu av_addr=0x%p\n"
                "stack: %s\n",
                (unsigned long)code, (unsigned long long)(rip > base ? rip - base : rip),
                (void*)rip, (unsigned long)GetCurrentThreadId(),
                (void*)c->Rcx, (void*)c->Rdx, (void*)c->Rsi, (void*)c->Rdi,
                (void*)c->R8, (void*)c->R9, (void*)c->Rsp,
                (unsigned long long)avWhat, (void*)avAddr, stk);
    logf("exit_diag: CRASH %s", body);
    write_text_file(mp("run\\exit_crash.txt"), body);
    return EXCEPTION_CONTINUE_SEARCH;
}

// first-chance VEH：在 __try/__except 接住之前看现场（UEF 只在不被任何人处理时才响）。
// 2026-12-08 22:0x 实测（带鱼纠正）：21:07 无 hook 时进 exit0 → 0xc0000005 @ 0x9641B4 → 游戏静默退进程；
// 22:0x 装了 hook 0x3B17C0 时同一崩溃被 hook 的 __except 接住 → 变成「卡住」（日志 reg fault）。
// ⇒ 崩溃点在 0x3B17C0 及其调用链内，不是 hook 把流程弄坏的。所以这里不装会吞异常的 hook，
// 只在 first-chance 记下 rsi/栈，然后放行（EXCEPTION_CONTINUE_SEARCH），让游戏按原样崩。
static LONG g_vehHits = 0;
static uintptr_t g_vehSeen[64] = {0};
static int g_vehSeenN = 0;
static LONG CALLBACK crash_veh(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    CONTEXT* c = ep->ContextRecord;
    uintptr_t rip = (uintptr_t)c->Rip;
    if (rip < base || rip > base + 0x2000000ull) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t rva = rip - base;
    for (int i = 0; i < g_vehSeenN; ++i)                  // 同一 RVA 只记一次（去重防刷屏）
        if (g_vehSeen[i] == rva) return EXCEPTION_CONTINUE_SEARCH;
    if (g_vehSeenN < 64) g_vehSeen[g_vehSeenN++] = rva;
    if (InterlockedIncrement(&g_vehHits) > 300) return EXCEPTION_CONTINUE_SEARCH;
    ULONG_PTR avWhat = 0, avAddr = 0;
    if (ep->ExceptionRecord->NumberParameters >= 2) {
        avWhat = ep->ExceptionRecord->ExceptionInformation[0];
        avAddr = ep->ExceptionRecord->ExceptionInformation[1];
    }
    char stk[1000] = {0};
    int sl = 0;
    uint64_t* sp = (uint64_t*)c->Rsp;
    for (int i = 0; i < 48 && sl < (int)sizeof(stk) - 24; ++i) {
        uint64_t v = 0;
        __try { v = sp[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
        if (v > base && v < base + 0x2000000ull)
            sl += _snprintf_s(stk + sl, (size_t)(sizeof(stk) - sl), _TRUNCATE, "0x%llX ",
                              (unsigned long long)(v - base));
    }
    // 直接写独立文件（不经 logf：崩溃线程若正持日志锁会死锁）
    FILE* f = fopen(mp("run\\exit_veh.txt"), "a");
    if (f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d.%03d] rva=0x%llX av_what=%llu av_addr=0x%p tid=%lu "
                   "rcx=%p rdx=%p rsi=%p rdi=%p r8=%p r9=%p rsp=%p\n  stack: %s\n",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, (unsigned long long)rva,
                (unsigned long long)avWhat, (void*)avAddr, (unsigned long)GetCurrentThreadId(),
                (void*)c->Rcx, (void*)c->Rdx, (void*)c->Rsi, (void*)c->Rdi,
                (void*)c->R8, (void*)c->R9, (void*)c->Rsp, stk);
        fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// ===== 2026-12-08 22:1x：转场/资源查找诊断 =====
// 崩点链：0x3C6C40（转场函数）里 `0x62F30(全局 0x14033350, "music", 0, 1)` 返回 0 → `lea rcx,[r12+0x28]`
// → 0x964180 读 [rsi+0xA8] 崩。手动点 exit 不崩、程序化进 exit 必崩（22:14 已用 __enter_force__ 复现）。
// 这两个 hook 只记录、不改逻辑，用来对比「手动 / 程序化」「普通节点 / exit 节点」。
static void* g_c6c40Orig = nullptr;
static void __fastcall hook_3c6c40(void* a1, void* a2, void* a3, void* a4) {
    logf("trans: 3C6C40 rcx=%p rdx=%p r8=%p r9=%p tid=%lu",
         a1, a2, a3, a4, (unsigned long)GetCurrentThreadId());
    __try { if (g_c6c40Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_c6c40Orig)(a1, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("trans: 3C6C40 fault"); }
}

static void* g_dbf30Orig = nullptr;
static LONG g_dbf30N = 0;
static void* __fastcall hook_62f30(void* tbl, void* name, void* a3, void* a4) {
    void* r = nullptr;
    char nm[40] = {0};
    if (name) mc::read_bytes(name, nm, 32);
    __try { if (g_dbf30Orig) r = ((void*(__fastcall*)(void*, void*, void*, void*))g_dbf30Orig)(tbl, name, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("trans: 62F30 fault name='%s'", nm); return nullptr; }
    LONG n = InterlockedIncrement(&g_dbf30N);
    // 限流：只在查失败 / 查 "music" / 每 50 次记一条（该函数可能很热）
    if (!r || !strncmp(nm, "musi", 4) || (n % 50) == 0)
        logf("trans: 62F30 name='%s' -> %p (n=%ld)", nm, r, (long)n);
    return r;
}

// 2026-12-08 22:2x：子智能体静态结论的验证点——exit 的换图走 0x93D720（adjustor thunk 0x95D1F0 → +8），
// 它用 `[scene+0x1BA8]`（MSVC std::string：data@+0 / size@+0x10 / cap@+0x18）当地图名，
// 该字段全 exe 只有这里读、零处写 → 主假设是空串 → "data/maps/" + "" → 加载失败 → 返回 0 → AV。
static void* g_93d720Orig = nullptr;
static void __fastcall hook_93d720(void* scene, void* a2, void* a3, void* a4) {
    unsigned long long sz = 0, cap = 0;
    char nm[64] = {0};
    if (scene) {
        mc::read_bytes((char*)scene + 0x1BB8, &sz, 8);
        mc::read_bytes((char*)scene + 0x1BC0, &cap, 8);
        if (cap >= 0x10) {
            void* dp = nullptr;
            mc::read_bytes((char*)scene + 0x1BA8, &dp, 8);
            if (dp && sz > 0 && sz < 60) mc::read_bytes(dp, nm, (int)sz);
        } else if (sz > 0 && sz < 60) {
            mc::read_bytes((char*)scene + 0x1BA8, nm, (int)sz);
        }
    }
    logf("trans: 93D720 this=%p 1BA8_size=%llu cap=%llu map='%s' tid=%lu",
         scene, sz, cap, nm, (unsigned long)GetCurrentThreadId());
    __try { if (g_93d720Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_93d720Orig)(scene, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("trans: 93D720 fault"); }
}

// 0x3A7800：换图路径——它内部 0x3A796F 读 `[closure+0x10]+0x50` 当 std::string 地图名，再调 0x3C6C40。
// 2026-12-08 22:18 实测：程序化进 exit 后这里的 node+0x50 是**空串** → 62F30 收到 "data/maps/" → 返回 0 → 崩。
// 手动点 exit 不崩，所以差异就在这个字段。这里做「补名字」实验（run\fix_mapname.flag 开）。
static void* g_3a7800Orig = nullptr;
static LONG g_3a7800N = 0;

// 把 srcObj+0x50 的 std::string 复制到 dstObj+0x50（只处理 SSO，源 <16 字节；地图名如 "caves.gon"）
static bool copy_sso_string(void* dstObj, void* srcObj) {
    unsigned long long ssz = 0, scap = 0, dcap = 0;
    void* sdp = nullptr;
    mc::read_bytes((char*)srcObj, &sdp, 8);
    mc::read_bytes((char*)srcObj + 0x10, &ssz, 8);
    mc::read_bytes((char*)srcObj + 0x18, &scap, 8);
    mc::read_bytes((char*)dstObj + 0x18, &dcap, 8);
    if (ssz == 0 || ssz >= 0x10 || scap < 0x10 || dcap > 0x0F) return false;
    const char* sdata = (ssz < 0x10) ? (const char*)srcObj : (const char*)sdp;
    memcpy(dstObj, sdata, (size_t)ssz + 1);
    *(unsigned long long*)((char*)dstObj + 0x10) = ssz;
    return true;
}

static void __fastcall hook_3a7800(void* closure, void* a2, void* a3, void* a4) {
    void* p0 = nullptr; void* p1 = nullptr; void* node = nullptr;
    char nm[64] = {0};
    if (closure) {
        mc::read_bytes((char*)closure, &p0, 8);
        mc::read_bytes((char*)closure + 8, &p1, 8);
        mc::read_bytes((char*)closure + 0x10, &node, 8);
        if (node) __try { read_game_stdstring((unsigned char*)node + 0x50, 0, nm, sizeof(nm)); }
                   __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    logf("trans: 3A7800 closure=%p [0]=%p [8]=%p node=%p name='%s' rdx=%p r8=%p r9=%p (n=%ld)",
         closure, p0, p1, node, nm, a2, a3, a4, (long)InterlockedIncrement(&g_3a7800N));
    if (!nm[0] && node && g_lastExitName[0]) {
        // 2026-12-08 22:29：转正式（默认开）。关掉：run\no_fix_mapname.flag 存在。
        WIN32_FILE_ATTRIBUTE_DATA nfad;
        bool fixOff = GetFileAttributesExA(mp("run\\no_fix_mapname.flag"), GetFileExInfoStandard, &nfad) != 0;
        if (!fixOff) {
            __try {
                size_t len = strlen(g_lastExitName);
                unsigned long long cap = 0;
                mc::read_bytes((char*)node + 0x50 + 0x18, &cap, 8);
                bool ok = false;
                if (len > 0 && len < 0x10 && cap >= 0x0F) {
                    memcpy((char*)node + 0x50, g_lastExitName, len + 1);
                    *(unsigned long long*)((char*)node + 0x50 + 0x10) = (unsigned long long)len;
                    ok = true;
                }
                char nm2[64] = {0};
                read_game_stdstring((unsigned char*)node + 0x50, 0, nm2, sizeof(nm2));
                logf("trans: 3A7800 FIX ok=%d '%s' -> '%s' cap=%llu", (int)ok, g_lastExitName, nm2, cap);
            } __except (EXCEPTION_EXECUTE_HANDLER) { logf("trans: 3A7800 FIX fault"); }
        }
    }
    __try { if (g_3a7800Orig) ((void(__fastcall*)(void*, void*, void*, void*))g_3a7800Orig)(closure, a2, a3, a4); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("trans: 3A7800 fault"); }
}

// 2026-12-07：进入地图节点（agent-3：0x3ACF40 ctx{组件,MapNode*} → 读 node+0x50 → 0x3CA870 切场景）
// 2026-12-08 1.2：MapScreen vtable 0xF49380（RTTI 实测）；ctx 函数新点 0x3B2960（旧 0x3ACF40，函数 0x3B2900 +0x60）。
// 注意：这条是旧路径，enter_node2（EnterNode 0x3A69E0）是当前主路径。
static void enter_node(int idx) {
    // 2026-12-08 20:0x：旧路径已停用（0x3B2960 字节不一致、16:36 崩过）；不再全内存扫 MapScreen（2GB）。
    (void)idx;
    logf("map: enter_node 旧路径已停用 -> 用 __enter_node2__ [idx]");
}

static void* g_mapUpOrig = nullptr;
static LONG g_mapUpN = 0;
static void __fastcall hook_map_update(void* self) {
    g_tickMap = GetTickCount();
    // 2026-12-08：MapScreen 运行时定位——update 的 this 就是 MapScreen（替代 scan_vtable_raw(0xF43350)
    // 与 hook 0x3AA740 旧 lambda；换图后地址会变，这里每帧覆盖，永远最新）。
    if (self) g_mapScreen = self;
    LONG n = InterlockedIncrement(&g_mapUpN);
    if ((n & 0xFF) == 0) logf("mapup n=%ld self=%p", n, self);
    // 2026-12-08 22:4x：兜底从每 120 帧改成每 240 帧，且指纹不变不写（dump_map_state 内部判断）。
    if ((n % 240) == 0) { __try { dump_map_state(self); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    __try { if (g_mapUpOrig) ((void (*)(void*))g_mapUpOrig)(self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("mapup: trampoline fault"); }
    // 2026-12-15：UI 交互命令在这里执行（MapScreen::update 在 UI scope 内，打开背包界面需要它）。
    __try { poll_console_cmd(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 2026-12-06 23:3x：LevelUpScreen vtable slot9（0x392460，候选）—— 升级界面活跃信号。
static void* g_lvlUpOrig = nullptr;
static LONG g_lvlUpN = 0;
static void __fastcall hook_level_update(void* self) {
    g_tickLevel = GetTickCount();
    g_lvlupSelf = self;
    LONG n = InterlockedIncrement(&g_lvlUpN);
    if ((n & 0x3F) == 0) logf("lvlup n=%ld self=%p", n, self);
    if ((n % 60) == 0) { __try { dump_lvlup(self); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    __try { if (g_lvlUpOrig) ((void (*)(void*))g_lvlUpOrig)(self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("lvlup: trampoline fault"); }
}

// 2026-12-08 19:2x：抓真实调用参数——0x7B8370（购买；体内 `sub [glob+0xB4],r8d` 扣钱）与 0x39BFF0
// （选卡候选；写 [obj+0x4D8] 再调 0x9CC1E0）都按「捕获对象」形状读实参：[rcx]=p1、[rcx+8]=p2。
// 手动操作一次 → 从日志拿 caller RVA + 真实指针，再反汇编复原（hook-debugging.md §2.5②），不猜参数。
static void* g_shopTryOrig = nullptr;
static LONG g_shopTryN = 0;
static void __fastcall hook_shop_try(void* a1, void* a2) {
    if (a1) {
        void* p1 = nullptr; void* p2 = nullptr; int amt = -1;
        mc::read_bytes(a1, &p1, 8);
        mc::read_bytes((char*)a1 + 8, &p2, 8);
        if (p2) mc::read_bytes((char*)p2 + 8, &amt, 4);
        void* ret = _ReturnAddress();
        unsigned long long base = (unsigned long long)(hc_game_base());
        LONG n = InterlockedIncrement(&g_shopTryN);
        if (n <= 40)
            logf("shopbuy_hook: n=%ld caller_rva=%llx a1=%p a2=%p p1=%p p2=%p amt=%d", n,
                 (ret && base) ? (unsigned long long)ret - base : 0, a1, a2, p1, p2, amt);
    }
    __try { if (g_shopTryOrig) ((void(__fastcall*)(void*, void*))g_shopTryOrig)(a1, a2); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("shopbuy_hook: orig fault"); }
}

static void* g_lvlupPickOrig = nullptr;
static LONG g_lvlupPickN = 0;
static void __fastcall hook_lvlup_pick(void* a1, void* a2) {
    if (a1) {
        void* p1 = nullptr; void* p2 = nullptr; void* q20 = nullptr; void* q28 = nullptr;
        mc::read_bytes(a1, &p1, 8);
        mc::read_bytes((char*)a1 + 8, &p2, 8);
        if (p2) { mc::read_bytes((char*)p2 + 0x20, &q20, 8); mc::read_bytes((char*)p2 + 0x28, &q28, 8); }
        void* ret = _ReturnAddress();
        unsigned long long base = (unsigned long long)(hc_game_base());
        LONG n = InterlockedIncrement(&g_lvlupPickN);
        if (n <= 40)
            logf("lvluppick_hook: n=%ld caller_rva=%llx a1=%p a2=%p p1=%p p2=%p q20=%p q28=%p", n,
                 (ret && base) ? (unsigned long long)ret - base : 0, a1, a2, p1, p2, q20, q28);
    }
    __try { if (g_lvlupPickOrig) ((void(__fastcall*)(void*, void*))g_lvlupPickOrig)(a1, a2); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("lvluppick_hook: orig fault"); }
}

// 2026-12-08 19:3x：观察 0x3A7B80（EnterNode 前置）——手动点节点时它读 ms+0xA0/ms+0xA8，
// 只有 [ms+0xA0]+0x50 == [ms+0xA8]+0x50 才走正分支（疑似「玩家走到节点」），否则返回 0。
// 目的：对比手动点击时这两个字段的真实值，找出程序化进节点缺的预置。
static char* g_pre780Orig = nullptr;
static LONG g_pre780N = 0;
static char __fastcall hook_pre780(void* ms) {
    unsigned long long a0 = 0, a8 = 0, s50 = 0, sA58 = 0;
    if (ms) {
        mc::read_bytes((char*)ms + 0xA0, &a0, 8);
        mc::read_bytes((char*)ms + 0xA8, &a8, 8);
        if (a0) mc::read_bytes((char*)a0 + 0x50, &s50, 8);
        if (a8) mc::read_bytes((char*)a8 + 0x50, &sA58, 8);
    }
    void* ret = _ReturnAddress();
    unsigned long long base = (unsigned long long)(hc_game_base());
    LONG n = InterlockedIncrement(&g_pre780N);
    char al = 0;
    __try { if (g_pre780Orig) al = ((char(__fastcall*)(void*))g_pre780Orig)(ms); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("pre780: orig fault"); }
    if (n <= 40)
        logf("pre780: n=%ld ms=%p A0=%p A8=%p [A0+50]=%llx [A8+50]=%llx caller_rva=%llx -> al=%d", n, ms, (void*)a0, (void*)a8, s50, sA58,
             (ret && base) ? (unsigned long long)ret - base : 0, (int)al);
    return al;
}

// 2026-12-06 23:4x：ClassChooser vtable slot10（0x144E70）—— 职业选择屏活跃信号。
// 反汇编同构：[rcx+0x48] 当前对象、[rax+0x88] key、写 [rcx+0xD0]。
static void* g_classUpOrig = nullptr;
static LONG g_classUpN = 0;
static void __fastcall hook_class_update(void* self) {
    g_tickClass = GetTickCount();
    LONG n = InterlockedIncrement(&g_classUpN);
    if ((n & 0x3F) == 0) logf("classup n=%ld self=%p", n, self);
    __try { if (g_classUpOrig) ((void (*)(void*))g_classUpOrig)(self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("classup: trampoline fault"); }
}

// 0x1ECBE0 入口：rcx=House, rdx = 本帧面板要显示的房间（House::update 尾部唯一调用）。
static void* g_panelOrig = nullptr;
static void* g_hoverRoomPanel = nullptr;
static DWORD g_hoverRoomPanelTick = 0;
static void __fastcall hook_room_panel(void* house, void* room) {
    __try {
        unsigned long long base = (unsigned long long)(hc_game_base());
        unsigned long long vt = room ? *(unsigned long long*)room : 0ULL;
        static DWORD lastLogD = 0;
        if (GetTickCount() - lastLogD > 2000) {
            lastLogD = GetTickCount();
            logf("panelroom: rdx=%p vt=%p want=%p", room, (void*)vt, (void*)(base + 0xF2EB40));
        }
        if (room && base && vt == base + 0xF2EB40 &&
            *(unsigned char*)((char*)room + 0x61) != 0) {
             g_hoverRoomPanel = room;
             g_hoverRoomPanelTick = GetTickCount();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ((void(__fastcall*)(void*, void*))g_panelOrig)(house, room);
}
static volatile double g_mouseWorldX = 0.0, g_mouseWorldY = 0.0;
static void* g_stwOrig = nullptr;
static void __fastcall hook_stw(void* self, void* out) {
    ((void(__fastcall*)(void*, void*))g_stwOrig)(self, out);
    __try {
        unsigned long long base = (unsigned long long)(hc_game_base());
        if ((uintptr_t)_ReturnAddress() == base + 0x1EE627) {   // 只认 House::update 里那次调用
            g_mouseWorldX = *(double*)out;
            g_mouseWorldY = *((double*)out + 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// 鼠标悬停的房间：鼠标世界坐标 + 房间 AABB（Transform+0x80/+0x88, grid+0xF0/+0xF4）。
void* house_hover_room() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) return nullptr;
    // 2026-12-13：命中循环 hook（0x1EECBF）拿到的「本帧命中」（CatPlacementArea vtable 0xF2EB40），
    // 不受 +0x88 的鼠标输入门控制，优先用。
    {
        void* h = (void*)g_hoverHit;
        if (h) {
            __try {
                if (*(unsigned long long*)h == base + 0xF2EB40 &&
                    *(unsigned char*)((char*)h + 0x61) != 0) return h;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    // 优先用 0x1ECBE0 抓到的「面板显示的房间」（在所有门之后，最可靠）。
    // 2026-12-13：这两个指针由游戏线程写、UI/渲染线程读，跨帧/跨场景可能已失效；
    // 社区反馈「批量移动闪退」——解引用必须包 SEH，且超过 1 秒的缓存作废。
    __try {
        if (g_hoverRoomPanel && GetTickCount() - g_hoverRoomPanelTick < 1000) {
            void* r = g_hoverRoomPanel;
            if (*(unsigned long long*)r == base + 0xF2EB40) return r;
        }
        g_hoverRoomPanel = nullptr;
        // 其次 House::update hook 抓到的 this+0x88。
        if (g_hoverRoom88 && GetTickCount() - g_hoverRoom88Tick < 1000) {
            void* r = g_hoverRoom88;
            if (*(unsigned long long*)r == base + 0xF2EB40) return r;
        }
        g_hoverRoom88 = nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hoverRoomPanel = nullptr;
        g_hoverRoom88 = nullptr;
        return nullptr;
    }
    // 2026-12-13：不再直调 0x995290（build 27215874 已漂移，直调会破坏栈 → 闪退）。
    // 移动模式改为「屏幕矩形 → 房间名 → find_room_by_name」；这里不再吃鼠标世界坐标。
    (void)base;
    return nullptr;
}

// 2026-12-13：按房间名找当前房间对象（enum_rooms_ecs 表 + FurnitureGrid+0x40 名字）。
static void* find_room_by_name(const char* name) {
    if (!name || !name[0]) return nullptr;
    unsigned long long base = (unsigned long long)hc_game_base();
    if (!base) return nullptr;
    __try {
        static DWORD lastEnum = 0;
        if (g_roomCount == 0 || GetTickCount() - lastEnum > 2000) { lastEnum = GetTickCount(); enum_rooms_ecs(); }
        for (int i = 0; i < g_roomCount; i++) {
            void* room = g_roomAddrs[i];
            if (!room) continue;
            if (*(unsigned long long*)room != base + 0xF2EB40) continue;
            char rn[64] = {0};
            read_string((const char*)room + 0x40, rn, sizeof(rn));
            if (rn[0] && strcmp(rn, name) == 0) return room;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

// 2026-12-08：__menu_init__ 的调用体单独成函数（poll_console_cmd 里有 C++ 对象展开，不能直接放 __try）
static void menu_init_call(unsigned long long base) {
    __try { ((void(__fastcall*)(void*, void*))(base + 0x1C4930))(g_menuInitRcx, g_menuInitRdx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_init: fault"); }
}
static void menu_factory_call(unsigned long long base) {
    __try { ((void(__fastcall*)(void*, void*, void*, void*))(base + 0x1C7360))(g_menuFacRcx, 0, g_menuFacR8, (void*)g_menuFacR9); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_factory: fault"); }
}
// 2026-12-08：主菜单程序化点击「开始」= 0x99DAD0(ui, "btn_play", 1) → 0x9A0080(btn)
// 依据：子智能体报告（research/menu-button-20261208.md）；0x99DAD0 是 GetOrCreate，0x9A0080 是点击执行器。
struct StackString { char buf[16]; unsigned long long size; unsigned long long cap; };
static void menu_goto_call(unsigned long long base) {    if (!g_gotoRcx) { logf("menu_goto: no cached"); return; }
    logf("menu_goto: call 0x1C6980 rcx=%p rdx=%p r8=%p", g_gotoRcx, g_gotoRdx, g_gotoR8);
    __try { ((void(__fastcall*)(void*, void*, void*))(base + 0x1C69A0))(g_gotoRcx, g_gotoRdx, g_gotoR8); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_goto: fault"); }
}
static void menu_cb_call(unsigned long long base) {
    void* btn = g_menuPlayBtn;
    if (!btn) {
        // 2026-12-09：注入晚于主菜单创建时 g_menuPlayBtn 为空——从按钮缓存兜底找 btn_play
        for (int i = 0; i < g_btnN; ++i) {
            if (g_btnCache[i].ptr && !strcmp(g_btnCache[i].name, "btn_play")) { btn = g_btnCache[i].ptr; break; }
        }
        if (btn) logf("menu_cb: fallback btn_play=%p", btn);
        else { logf("menu_cb: no btn (click 开始 once)"); return; }
    }
    void* impl = *(void**)((char*)btn + 0xF0);   // 按钮 +0xF0 = std::function 的 _Myimpl
    if (!impl) { logf("menu_cb: impl null"); return; }
    void** vt = *(void***)impl;
    logf("menu_cb: btn=%p impl=%p vt=%p vt2=%p vt3=%p", btn, impl, vt, vt ? vt[2] : nullptr, vt ? vt[3] : nullptr);
    if (!vt) return;
    __try { ((void(__fastcall*)(void*))(vt[2]))(impl); }   // _Do_call（0x1C6100，lambda_1）
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_cb: fault"); }
}
// 2026-12-08：存档选择页点槽 3（bounds2）——同样调它的 functor _Do_call
static void menu_slot_call(unsigned long long base) {
    if (!g_slotBtn) { logf("menu_slot: no bounds2 btn"); return; }
    void* impl = *(void**)((char*)g_slotBtn + 0xF0);
    logf("menu_slot: btn=%p impl=%p", g_slotBtn, impl);
    if (!impl) { logf("menu_slot: impl null"); return; }
    void** vt = *(void***)impl;
    logf("menu_slot: vt=%p vt2=%p", vt, vt ? vt[2] : nullptr);
    if (!vt || !vt[2]) return;
    __try { ((void(__fastcall*)(void*))(vt[2]))(impl); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_slot: fault"); }
}
// 2026-12-08：点槽参数探针——打印 saveSel、槽数据指针、缓存的 p/idx。
static void slot_probe_call() {
    logf("slot_probe: saveSel=%p pCache=%p idxCache=%d", g_slotSaveSel, (void*)g_slotPCache, g_slotIdxCache);
    if (!g_slotSaveSel) return;
    __try {
        unsigned long long f38 = *(unsigned long long*)((char*)g_slotSaveSel + 0x38);
        unsigned long long f50 = *(unsigned long long*)((char*)g_slotSaveSel + 0x50);
        logf("slot_probe: [saveSel+0x38]=%llX [saveSel+0x50]=%llX", f38, f50);
        if (f50) {
            unsigned long long a = *(unsigned long long*)f50;
            unsigned long long b = *(unsigned long long*)((char*)f50 + 8);
            logf("slot_probe: *[+0x50]=%llX +8=%llX", a, b);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("slot_probe: fault"); }
}
// 2026-12-08 15:04：程序化点槽——0x1C2ED0(&{SaveSelection*, idx})。
// 实测（15:03:58 手动点槽 3）：rcx=栈临时 {p=0x172CC5E0008(=slot_update 的 this), idx=2}。
static void menu_slot2_call(unsigned long long base, int idx) {
    if (!g_slotSaveSel) { logf("menu_slot2: no saveSel (open save selection first)"); return; }
    struct SlotCtx { void* p; int idx; } ctx;
    ctx.p = g_slotSaveSel; ctx.idx = idx;
    logf("menu_slot2: saveSel=%p idx=%d -> call 0x1C2ED0", g_slotSaveSel, idx);
    __try { ((void(__fastcall*)(void*))(base + 0x1C2EF0))(&ctx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("menu_slot2: fault"); }
}
// 2026-12-08：Button::Click(0x9A0080) 单独入口（关抽屉时对 openclose 按钮先试它）。
static void click8_call(void* btn, int idx) {
    if (!btn) return;
    unsigned long long base = (unsigned long long)hc_game_base();
    __try { ((void(__fastcall*)(void*))(base + 0x99E130))(btn); logf("click8[%d]: ok", idx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { logf("click8[%d]: fault", idx); }
}

// 2026-12-08：程序化按 UI 按钮——0x9A0080 内部点击回调是 [btn+0x130]→vt[2]（2026-12-08 点击 ≪ 抓到），
// 主菜单/暂停菜单按钮则是 [btn+0xF0]→vt[2]；两个都试。
static void call_button(void* btn, const char* tag, unsigned long long base) {
    if (!btn) { logf("btn %s: null (not captured; open the menu first)", tag); return; }
    void* cb = *(void**)((char*)btn + 0x130);
    void* impl = *(void**)((char*)btn + 0xF0);
    logf("btn %s: btn=%p cb130=%p impl=%p", tag, btn, cb, impl);
    if (cb) {
        void** vt = *(void***)cb;
        if (vt && vt[2]) {
            __try {
                ((void(__fastcall*)(void*))(vt[2]))(cb);
                logf("btn %s: clicked via +0x130", tag);
                return;
            } __except (EXCEPTION_EXECUTE_HANDLER) { logf("btn %s: +0x130 fault", tag); }
        }
    }
    if (impl) {
        void** vt = *(void***)impl;
        if (vt && vt[2]) {
            __try {
                ((void(__fastcall*)(void*))(vt[2]))(impl);
                logf("btn %s: clicked via vt[2]", tag);
                return;
            } __except (EXCEPTION_EXECUTE_HANDLER) { logf("btn %s: vt[2] fault", tag); }
        }
    }
    __try {
        ((void(__fastcall*)(void*))(base + 0x99E130))(btn);
        logf("btn %s: clicked via 0x9A0080", tag);
        return;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("btn %s: 0x9A0080 fault", tag); }
}

// 2026-12-15：先走游戏真实的 Button 点击入口 0x9A0120(btn, dl=1)：
//   0x9A0330 状态检查 → 0x4ACE0/0x97CE00 音效动画 → [btn+0xF0] 的 vt[2]。
// 依据：手动点 backpack 后 48ms 才出现界面构造日志（0x9A02E0 轻点击立即返回，它只在 [btn+0x59]!=0 时转 0x9A0120；
// backpack 的 [btn+0x59]=0）；而直接调 impl vt[2] 会跳过 0x9A0330 前置 → InventoryScreen2 半初始化（[Inv+0x50]=0，update 在 +0x1c 崩）。
// 返回 false 才让调用方退老路。
static bool call_button_native(void* btn, const char* tag, unsigned long long base) {
    if (!btn) return false;
    __try {
        ((void(__fastcall*)(void*, int))(base + RVA_BTN_CLICK))(btn, 1);
        logf("btn %s: clicked via native click %llX", tag, (unsigned long long)RVA_BTN_CLICK);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("btn %s: native click fault, fallback", tag); }
    return false;
}

// 2026-12-08 22:3x：完整按钮点击 0x9CE600(btn)。独立成函数——命令处理区用了 C++ 对象，不能混 __try（C2712）。
static void call_click_full(void* btn, unsigned long long base) {
    __try {
        ((void(__fastcall*)(void*))(base + 0x9CC6B0))(btn);
        logf("btnfull: called 0x9CE600");
    } __except (EXCEPTION_EXECUTE_HANDLER) { logf("btnfull: 0x9CE600 fault"); }
}

// 2026-12-08：退出商店 = 点「走了」按钮（名字 'exit'，0x99D650 创建时缓存）。
// 带鱼指认：商店里不是 Esc，是「走了」。按钮点击走 call_button（+0x130 回调优先，退回 0x9A0080）。
static void shop_exit() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("shop_exit: no base"); return; }
    Sleep(600);   // 2026-12-08 20:2x：等界面按钮重建（hook 更新缓存），避免点到旧对象
    if (!g_shopExitBtn) { logf("shop_exit: no button captured (open shop first)"); return; }
    logf("shop_exit: btn=%p", g_shopExitBtn);
    call_button(g_shopExitBtn, "shop_exit", base);
}

// 2026-12-08 19:5x：宝箱「chest」按钮 / 事件结果「skip」按钮——与 shop_exit 同法。
// 带鱼要求：这些操作列入自动化清单，走调用不模拟点击。
static void open_chest() {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("chest: no base"); return; }
    Sleep(600);   // 2026-12-08 20:2x：等界面按钮重建（hook 更新缓存）
    if (!g_chestBtn) { logf("chest: no button captured (enter treasure first)"); return; }
    logf("chest: btn=%p", g_chestBtn);
    call_button(g_chestBtn, "chest", base);
}
// 事件结果页动作（2026-12-15 重构）：只点「本事件生命周期内创建、此刻可点」的真实按钮，不用全局最后指针。
// skip = 结果页底部按钮（普通事件回地图；链事件/循环事件进下一段；给技能时打开替换面板）。
static void event_skip(int waitMs) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("event_skip: no base"); return; }
    if (!g_worldEvent || !ev_alive()) { logf("event_skip: not in event"); return; }
    if (ev_panel_ready()) { logf("event_skip: panel active -> use event_panel_pick"); return; }
    if (!ev_result_ready()) { logf("event_skip: result page not ready"); return; }
    void* b = nullptr;
    for (int i = 0; i < g_btnN; ++i) {
        if (!g_btnCache[i].ptr || strcmp(g_btnCache[i].name, "skip")) continue;
        if ((long long)g_btnCache[i].born - (long long)g_evLifeTick < 0) continue;
        if (ev_btn_clickable(g_btnCache[i].ptr)) { b = g_btnCache[i].ptr; break; }
    }
    if (!b) { logf("event_skip: no clickable skip button of this event"); return; }
    if (waitMs > 0) Sleep(waitMs);
    logf("event_skip: btn=%p", b);
    call_button(b, "event_skip", base);
}
// 事件奖励技能/被动/疾病、槽满时的替换面板：点本事件的 spell<slot>（或 passive<slot>）按钮。
static void event_panel_pick(int slot) {
    unsigned long long base = (unsigned long long)(hc_game_base());
    if (!base) { logf("event_panel: no base"); return; }
    if (!g_worldEvent || !ev_alive() || !ev_panel_ready()) { logf("event_panel: panel not active"); return; }
    char want[16] = {0};
    void* b = nullptr;
    _snprintf_s(want, sizeof(want), _TRUNCATE, "spell%d", slot);
    for (int i = 0; i < g_btnN && !b; ++i) {
        if (!g_btnCache[i].ptr || strcmp(g_btnCache[i].name, want)) continue;
        if ((long long)g_btnCache[i].born - (long long)g_evLifeTick < 0) continue;
        if (ev_btn_clickable(g_btnCache[i].ptr)) b = g_btnCache[i].ptr;
    }
    if (!b) {
        _snprintf_s(want, sizeof(want), _TRUNCATE, "passive%d", slot);
        for (int i = 0; i < g_btnN && !b; ++i) {
            if (!g_btnCache[i].ptr || strcmp(g_btnCache[i].name, want)) continue;
            if ((long long)g_btnCache[i].born - (long long)g_evLifeTick < 0) continue;
            if (ev_btn_clickable(g_btnCache[i].ptr)) b = g_btnCache[i].ptr;
        }
    }
    if (!b) { logf("event_panel: slot %d button not found in this event", slot); return; }
    logf("event_panel: click %s=%p", want, b);
    call_button(b, want, base);
}
// 2026-12-09 游戏状态机骨架（P1）：聚合已有信号 → {scene, sub, paused, actions}，写 run/game_state.json。
// 只读，不改行为；检测器边界按 dst data/game-state-machine-design.md 的 Detector 表留好。
static void write_game_state(const char* json) {
    const char* path = mp("run\\game_state.json");
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%s\n", json);
    fclose(f);
}

// ---- 检测器（每个只写自己的 sub；返回 true = 已写）----
typedef bool (*DetProbe)(char* sub, size_t n);

static bool det_event(char* sub, size_t n) {
    void* ev = g_worldEvent;
    if (!ev) { _snprintf_s(sub, n, _TRUNCATE, "?"); return true; }
    _snprintf_s(sub, n, _TRUNCATE, "%s", ev_sub_kind(ev));
    return true;
}
static bool det_map(char* sub, size_t n) {
    void* ms = g_mapScreen;
    int inNode = 0;
    if (ms) inNode = (int)(*(unsigned char*)((char*)ms + 0x1E8)) & 1;
    _snprintf_s(sub, n, _TRUNCATE, "%s", inNode ? "in_node" : "play");
    return true;
}
static bool det_levelup(char* sub, size_t n) {
    if (!g_lvlupSelf) { _snprintf_s(sub, n, _TRUNCATE, "?"); return true; }
    // 2026-12-11：LEVELUP 分两态——choose = 选卡界面（0x318=0）；replace = 已应用、替换面板
    // （0x318=1；不管升级是事件/糖/战斗引起的，只看状态）。面板本身按钮 passiveN/spellN 由消费者点。
    unsigned char applied = 0;
    mc::read_bytes((char*)g_lvlupSelf + 0x318, &applied, 1);
    _snprintf_s(sub, n, _TRUNCATE, "%s", applied ? "replace" : "choose");
    return true;
}
static bool det_shop(char* sub, size_t n) {
    _snprintf_s(sub, n, _TRUNCATE, "%s", g_shopCache ? "browse" : "?");
    return true;
}
static bool det_home(char* sub, size_t n) {
    _snprintf_s(sub, n, _TRUNCATE, "%s", g_house ? "view" : "?");
    return true;
}
// 2026-12-09 22:4x：BATTLE 检测器 v1（只读）——谁在行动。
// g_tc 由 hook_nextturn 缓存；TC_CurActor = 当前回合单位，team==1 是我方。
// actions 保持空（设计 §5：BATTLE 只读）。判据依赖 scene==BATTLE（g_battleActive）。
static bool det_battle(char* sub, size_t n) {
    const char* s = "wait";
    __try {
        if (g_tc) {
            const void* actor = (const void*)rdp(g_tc, off::TC_CurActor);
            if (actor && (int)rdv<short>(actor, off::Ch_Team, -1) == 1) s = "turn";
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    _snprintf_s(sub, n, _TRUNCATE, "%s", s);
    return true;
}

// 2026-12-15：LOADOUT 子状态（背包/装备界面）= equip。
static bool det_loadout(char* sub, size_t n) {
    _snprintf_s(sub, n, _TRUNCATE, "equip");
    return true;
}

struct Detector { const char* id; const char* scene; DetProbe probe; };
static const Detector g_detectors[] = {
    { "event",   "EVENT",   det_event },
    { "map",     "MAP",     det_map },
    { "loadout", "LOADOUT", det_loadout },
    { "levelup", "LEVELUP", det_levelup },
    { "shop",    "SHOP",    det_shop },
    { "home",    "HOME",    det_home },
    { "battle",  "BATTLE",  det_battle },
};

static void det_sub(char* sub, size_t n, const char* sc) {
    _snprintf_s(sub, n, _TRUNCATE, "-");
    for (const Detector& d : g_detectors) {
        if (d.scene && strcmp(d.scene, sc)) continue;
        if (d.probe(sub, n)) return;
    }
}

// 2026-12-15：JSON 字符串转义（只用于状态文件里的猫名/装备名；UTF-8 字节原样保留）。
static void jesc_str(char* out, size_t n, const char* s) {
    if (!n) return;
    size_t o = 0;
    if (!s) s = "";
    for (const unsigned char* p = (const unsigned char*)s; *p && o + 8 < n; ++p) {
        if (*p == '"' || *p == '\\') { out[o++] = '\\'; out[o++] = (char)*p; }
        else if (*p < 0x20) {
            static const char hx[] = "0123456789abcdef";
            out[o++] = '\\'; out[o++] = 'u'; out[o++] = '0'; out[o++] = '0';
            out[o++] = hx[(*p) >> 4]; out[o++] = hx[*p & 15];
        } else out[o++] = (char)*p;
    }
    out[o] = 0;
}

static void state_report(bool quiet) {
    const char* sc = scene_now();
    char sub[32] = {0};
    det_sub(sub, sizeof sub, sc);
    void* dir = g_inputMgr;
    int paused = dir ? (int)*(unsigned char*)((char*)dir + 0xC0) : -1;
    int transitioning = (g_tickSceneChange && GetTickCount() - g_tickSceneChange <= 500) ? 1 : 0;
    char acts[160] = {0};
    if (paused == 1) _snprintf_s(acts, sizeof acts, _TRUNCATE, "resume,pause_menu");
    else if (!strcmp(sc, "EVENT")) {
        if (!strcmp(sub, "panel")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "event_panel_pick");
        else if (!strcmp(sub, "settled")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "event_skip");
        else if (!strcmp(sub, "rolling")) acts[0] = 0;   // roll 动画中，无可执行动作
        else _snprintf_s(acts, sizeof acts, _TRUNCATE, "event_choose_native");
    } else if (!strcmp(sc, "MAP")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "enter_node2,map_refresh");
    else if (!strcmp(sc, "LOADOUT")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "switch_cat,unequip_cur,equip_key,store_scan,btn close");
    else if (!strcmp(sc, "LEVELUP")) {
        if (!strcmp(sub, "replace")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "btn passiveN,btn spellN");
        else _snprintf_s(acts, sizeof acts, _TRUNCATE, "lvlup_pick,lvlup_finish");
    }
    else if (!strcmp(sc, "SHOP")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "shop_buy,shop_exit");
    else if (!strcmp(sc, "HOME")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "house_view,close_drawer");
    else if (!strcmp(sc, "MENU")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "menu_cb");
    else if (!strcmp(sc, "SAVESEL")) _snprintf_s(acts, sizeof acts, _TRUNCATE, "menu_slot2");
    // 2026-12-15：EVENT 时把当前选项（名字+属性，逆向：选项向量 ev+0xE0/E8、属性 +0x40）直接写进状态文件，
    // 外部（event_auto）不用再发 __event_state__ 命令；next 字段已删（链事件由 skip 按钮推进）。
    char opts[640] = {0};
    if (!strcmp(sc, "EVENT")) {
        char body[512] = {0};
        ev_options_json(g_worldEvent, body, sizeof(body));
        _snprintf_s(opts, sizeof opts, _TRUNCATE, ",\"options\":[%s]", body);
    }
    // 2026-12-15：LOADOUT 附 loadout 对象：当前猫 key / 下标 / 名字 + 5 个装备槽名字（空槽 ""）。
    // 读法：key = [Inv+0x50]+0x88、idx = +0x78；名字/槽取 g_lastCat 的 CatData（hook_af 同步缓存）。
    char lo[768] = {0};
    if (!strcmp(sc, "LOADOUT")) {
        unsigned long long lkey = g_curCatKey;
        int lidx = -1;
        void* sel1 = g_inv ? *(void**)((char*)g_inv + 0x50) : nullptr;
        if (sel1) { lkey = *(unsigned long long*)((char*)sel1 + 0x88); lidx = *(int*)((char*)sel1 + 0x78); }
        char cn[64] = {0}, eq[5][48] = {{0}};
        if (g_lastCat) {
            static unsigned char cb[0xD10];
            if (mc::read_bytes((const void*)g_lastCat, cb, sizeof(cb))) {
                mc::CatInfo ci;
                mc::read_cat(cb, ci);
                strcpy_s(cn, ci.name);
                for (int i = 0; i < 5; ++i) strcpy_s(eq[i], ci.equip[i]);
            }
        }
        char e_cn[160], e_eq[5][128];
        jesc_str(e_cn, sizeof e_cn, cn);
        for (int i = 0; i < 5; ++i) jesc_str(e_eq[i], sizeof e_eq[i], eq[i]);
        _snprintf_s(lo, sizeof lo, _TRUNCATE,
            ",\"loadout\":{\"key\":%llu,\"idx\":%d,\"cat\":\"%s\",\"slots\":[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]}",
            lkey, lidx, e_cn, e_eq[0], e_eq[1], e_eq[2], e_eq[3], e_eq[4]);
    }
    // 2026-12-15 晚：状态机「可执行动作表」——外部只读 game_state.json 就能选命令（LOADOUT 的装备操作）。
    char ops[640] = {0};
    if (!strcmp(sc, "LOADOUT")) {
        _snprintf_s(ops, sizeof ops, _TRUNCATE,
            ",\"ops\":["
            "{\"cmd\":\"__switch_cat__\",\"args\":\"<delta>\",\"desc\":\"切猫 (+1/-1)\"},"
            "{\"cmd\":\"__unequip_cur__\",\"args\":\"<kind 0-4>\",\"desc\":\"卸下当前猫某槽\"},"
            "{\"cmd\":\"__equip_key__\",\"args\":\"<item_key> <group>\",\"desc\":\"穿上/替换 (group 0=背包)\"},"
            "{\"cmd\":\"__store_scan__\",\"args\":\"0\",\"desc\":\"列出背包 item key/name\"},"
            "{\"cmd\":\"__btn__\",\"args\":\"close\",\"desc\":\"关闭背包\"}]");
    }
    char ex[2560];
    long long nowEpoch = (long long)time(nullptr);   // 2026-12-11：心跳时间戳（外部据此判断游戏是否在跑）
    _snprintf_s(ex, sizeof ex, _TRUNCATE,
        "{\"scene\":\"%s\",\"sub\":\"%s\",\"paused\":%d,\"transitioning\":%d,\"actions\":\"%s\"%s%s%s,\"t\":%lld}",
        sc, sub, paused, transitioning, acts, opts, lo, ops, nowEpoch);
    static char lastJson[2560] = {0};
    if (strcmp(lastJson, ex) != 0) {   // 内容不变不写（写盘 = 状态变化时）
        memcpy(lastJson, ex, sizeof(lastJson));
        write_game_state(ex);
    }
    if (!quiet) logf("state: scene=%s sub=%s paused=%d actions=[%s]", sc, sub, paused, acts);
}

// 2026-12-09 21:3x：过渡期（DoTransition 后 500ms）不执行的操作 UI 对象命令——
// pick/点按钮会碰到正在换/销毁的对象（21:21 升级选卡崩溃）。命令已被读走，调用方靠重试再来。
static bool is_ui_op_cmd(const char* c) {
    return !strcmp(c, "__btn__") || !strcmp(c, "__btn_full__") ||
           !strcmp(c, "__event_choose_native__") || !strcmp(c, "__event_skip__") ||
           !strcmp(c, "__event_panel_pick__") || !strcmp(c, "__lvlup_pick__") ||
           !strcmp(c, "__lvlup_finish__") || !strcmp(c, "__lvlup_replace__") ||
           !strcmp(c, "__chest_open__") ||
           !strcmp(c, "__shop_buy__") || !strcmp(c, "__shop_exit__");
}
static volatile LONG g_pollBusy = 0;
// 2026-12-15：UI scope 探针。1.3 的 Button 原生点击/界面构造在 UI 框架的「当前 UI 根」全局
// [base+0x13FCBB0]（0x98C490 设置、0x999B70(0) 用作默认 UI 对象）非空时才完整；FrameBegin 里该全局=0，
// 直接调会半初始化（0xE4EA0→0x99AF10→0x28CB40(null) 访问冲突）。手动点按钮在这个 scope 内。
static bool ui_scope_active() {
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr);
    void* v = nullptr;
    __try { v = *(void**)(base + 0x13FCBB0); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return v != nullptr;
}
// 2026-12-10：poll_console_cmd 里有 PollBusyGuard（对象展开），函数内不能直接 __try（C2712）；
// 把 SEH 读取包成独立函数。
static bool read_mem_seh(void* addr, unsigned char* buf, size_t n) {
    __try { mc::read_bytes(addr, buf, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct PollBusyGuard {
    volatile LONG* p; bool ok;
    explicit PollBusyGuard(volatile LONG* q) : p(q), ok(InterlockedCompareExchange(q, 1, 0) == 0) {}
    ~PollBusyGuard() { if (ok) InterlockedExchange(p, 0); }
};
static void poll_console_cmd() {
    // 2026-12-13：TC+0x90==7 卡死兜底——update 的 0x902DD7 看到非 0 就旁路整个回合泵，
    // type=7 的缓冲没人清（apply 的 0x90359E 只清 type==2）。外部模式下持续 ~5s 就清 0。
    if (g_aiMode == 3 && g_tc) {
        static int s_seen7 = 0;
        unsigned int a90 = rdv<unsigned int>(g_tc, 0x90, 0);
        if (a90 == 7) {
            if (++s_seen7 >= 20) {
                *(unsigned int*)((char*)g_tc + 0x90) = 0;
                logf("tc: clear stuck 0x90=7");
                s_seen7 = 0;
            }
        } else {
            s_seen7 = 0;
        }
    }
// 2026-12-12：soft_reset 观察窗——每 100ms 记 scene，定位过场动画开始的时刻。
    if (g_softWatchUntil) {
        unsigned long n = GetTickCount();
        if (n < g_softWatchUntil) {
            static unsigned long swLast = 0;
            if (n - swLast >= 100) {
                swLast = n;
                logf("softwatch: scene=%s trans=%d", scene_now(), g_tickSceneChange ? 1 : 0);
            }
        } else {
            g_softWatchUntil = 0;
        }
    }
// 2026-12-12：fuzz 轮次结束 → 不再重载（观测证实游戏自己每轮调 0x36F760 装场）。
// 保留日志/打点；reload 分支禁用。
    if (false && g_reloadPending && g_reloadArmed && g_loadLevel[0]) {
        if (++g_restartDelay >= 4) {
            g_reloadPending = 0;
            g_restartDelay = 0;
            logf("reload: 0x8B7450 act=%p ctx=%p lvl=%s", g_loadAct, g_loadCtx, g_loadLevel);
            std::string lv(g_loadLevel);
            call_8b7450_guarded(g_loadAct, g_loadCtx, &lv);
        }
    }
    // 2026-12-08：三个 hook（FrameBegin / 抽屉 / cinfo）都会调这里，无锁并发会让同一命令执行两次
    // （进存档「点槽」触发两次的根因）。用原子忙标志互斥。
    // 2026-12-13：命令处理里异常被 poll 外层 __except 接住时，C++ 析构不保证执行 → g_pollBusy 可能卡 1。
    // 超过 3s 强制复位（否则所有命令从此不执行，且没有任何日志）。
    static volatile DWORD s_pollBusyTick = 0;
    DWORD pollNow = GetTickCount();
    if (g_pollBusy) {
        if (s_pollBusyTick == 0) s_pollBusyTick = pollNow;   // 首次看到 busy 记时（含「从未成功过」）
        else if (pollNow - s_pollBusyTick > 3000) {
            InterlockedExchange(&g_pollBusy, 0);
            s_pollBusyTick = 0;
            logf("poll: busy reset (stuck >3s)");
        }
    }
    PollBusyGuard busyGuard(&g_pollBusy);
    if (!busyGuard.ok) return;
    s_pollBusyTick = 0;
    if (g_cmdInFlight) return;
    // 2026-12-11：去掉 mtime 去重——实测命令写入的 mtime 与基线相同（或属性读取异常）时 poll 直接跳过、
    // 连日志都没有（进战斗后 brain_set/mode 丢失的根因）。改为「读内容非空就执行，读完立即清空」。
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
    // 2026-12-15：按名点按钮（__btn__/__btn_full__）只能在 UI scope 内执行；FrameBegin 里 uictx=0 时留着命令，
    // 等 MapScreen::update / InventoryScreen2::update 末尾的 poll 来执行（手动点按钮 = 游戏自己在 UI scope 内调）。
    if ((!strcmp(lines[0], "__btn__") || !strcmp(lines[0], "__btn_full__")) && !ui_scope_active()) {
        static DWORD s_lastNoUiLog = 0;
        DWORD nowU = GetTickCount();
        if (nowU - s_lastNoUiLog > 1000) { s_lastNoUiLog = nowU; logf("cmd: %s waiting (no ui context)", lines[0]); }
        return;
    }
    // 2026-12-15：场景过渡中（换屏 500ms 内）UI 操作命令**不消费**——不清文件、下一拍再读。
    // 旧做法是清掉后直接丢（只记一行 skipped），调用方还得猜/重发；现在命令等到过渡结束自然执行。
    if (g_tickSceneChange && GetTickCount() - g_tickSceneChange <= 500 && is_ui_op_cmd(lines[0])) {
        static DWORD s_lastDeferLog = 0;
        DWORD nowD = GetTickCount();
        if (nowD - s_lastDeferLog > 1000) { s_lastDeferLog = nowD; logf("cmd: %s waiting (scene transitioning)", lines[0]); }
        return;
    }
    // 读到可执行的命令 → 立即清空命令文件（防同一命令被下一个 poll 再执行一次）。
    {
        FILE* fw = nullptr;
        if (fopen_s(&fw, CONSOLE_CMD_FILE, "w") == 0 && fw) fclose(fw);
    }
    logf("poll: exec %s", lines[0]);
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
    if (!strcmp(lines[0], "__state__")) {   // 2026-12-09 游戏状态机骨架（只读，写 run/game_state.json）
        state_report(false);
        return;
    }
    // 2026-12-10 回合数探索：dump TurnControl 前 0x300 字节，跨回合对比找 round 字段
    if (!strcmp(lines[0], "__dump_tc__")) {
        void* tc = g_tc;
        if (!tc) { logf("dump_tc: no TurnControl"); return; }
        static unsigned char buf[0x300];
        if (!read_mem_seh(tc, buf, sizeof(buf))) { logf("dump_tc: read fault"); return; }
        const char* path = mp("run\\dump_tc.bin");
        FILE* f = nullptr;
        if (fopen_s(&f, path, "wb") == 0 && f) {
            fwrite(buf, 1, sizeof(buf), f);
            fclose(f);
            logf("dump_tc: wrote %s tc=%p", path, tc);
        } else {
            logf("dump_tc: open failed");
        }
        return;
    }
    // 2026-12-09 队伍数据探索：dump MapScreen 对象前 0x1000 字节，离线找队伍列表/猫指针
    if (!strcmp(lines[0], "__dumpmap__")) {
        void* ms = g_mapScreen;
        if (!ms) { logf("dumpmap: no map screen"); return; }
        static unsigned char buf[0x1000];
        if (!read_mem_seh(ms, buf, sizeof(buf))) { logf("dumpmap: read fault"); return; }
        const char* path = mp("run\\dump_map.bin");
        FILE* f = nullptr;
        if (fopen_s(&f, path, "wb") == 0 && f) {
            fwrite(buf, 1, sizeof(buf), f);
            fclose(f);
            logf("dumpmap: wrote %s ms=%p", path, ms);
        } else {
            logf("dumpmap: open failed");
        }
        return;
    }
    if (!strcmp(lines[0], "__equip_map__")) {
        char itemId[64] = {0};
        if (lines[1][0]) sscanf_s(lines[1], "%63s", itemId, (unsigned)sizeof(itemId));
        if (itemId[0]) equip_from_map(itemId);
        else logf("equip_map: usage line2 = '<itemId>'");
        return;
    }
    if (!strcmp(lines[0], "__collar__")) {
        InterlockedExchange(&g_collarWant, 1);
        return;
    }
    if (!strcmp(lines[0], "__invdump__")) {
        dump_inv_ptr();
        return;
    }
    if (!strcmp(lines[0], "__storage__")) {
        dump_storage();
        return;
    }
    if (!strcmp(lines[0], "__select_refresh__")) {
        InterlockedExchange(&g_forceRebuild, 1);
        logf("select: refresh requested");
        return;
    }
    if (!strcmp(lines[0], "__hc_stale__")) {   // 2026-12-08 调试：把地址表置空（模拟换档后表失效），验证 house_view 空 → 自动重建
        for (int i = 0; i < g_hcCount; i++) g_hcAddrs[i] = nullptr;
        logf("select: hc stale (addrs cleared), count=%d", g_hcCount);
        return;
    }
    if (!strcmp(lines[0], "__drawer_state__")) {   // 2026-12-08：抽屉状态（sel 非空=开）
        drawer_state_call();
        return;
    }
    if (!strcmp(lines[0], "__click_last__")) {   // 2026-12-08：按「最近被点击的按钮」（带鱼点 ≪ 后调它）
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("click_last: btn=%p", g_click80Btn);
        call_button(g_click80Btn, "last80", base);
        return;
    }
    if (!strcmp(lines[0], "__hide_drawer__")) {   // 2026-12-08：直接隐藏抽屉（清选中 + 0x51=0）
        unsigned long long base = (unsigned long long)hc_game_base();
        hide_drawer_call(base);
        return;
    }
    if (!strcmp(lines[0], "__close_drawer__")) {   // 2026-12-08：点抽屉的「≪」（openclose 按钮）关抽屉
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("close_drawer: cnt=%d", g_openCloseCnt);
        for (int i = 0; i < g_openCloseCnt; ++i) {
            logf("close_drawer: try [%d] btn=%p", i, g_openCloseBtns[i]);
            click8_call(g_openCloseBtns[i], i);
            call_button(g_openCloseBtns[i], "openclose", base);
        }
        return;
    }
    if (!strcmp(lines[0], "__drop_drawer__")) {   // 2026-12-08：关闭猫抽屉（0xF1C80(drawer,null,1)）
        unsigned long long base = (unsigned long long)hc_game_base();
        drop_drawer_call(base);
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
    if (!strcmp(lines[0], "__click__")) {
        int x = 0, y = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d %d", &x, &y);
        click_client(x, y);
        return;
    }
    if (!strcmp(lines[0], "__client__")) {
        report_client_size();
        return;
    }
    if (!strcmp(lines[0], "__lvlup__")) {
        dump_lvlup_choices();
        return;
    }
    if (!strcmp(lines[0], "__lvlup_pick__")) {
        int idx = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &idx);
        pick_lvlup(idx);
        return;
    }
    if (!strcmp(lines[0], "__lvlup_finish__")) {   // 2026-12-08 21:2x：pick + 选替换槽（能力候选两步）
        int idx = 0, slot = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &idx);
        if (lines[2][0]) sscanf_s(lines[2], "%d", &slot);
        lvlup_finish(idx, slot);
        return;
    }
    if (!strcmp(lines[0], "__lvlup_replace__")) {   // 2026-12-11：LEVELUP/replace 状态消费者——点替换面板槽按钮
        int slot = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &slot);
        lvlup_replace_click(slot);
        return;
    }
    if (battle_ai_cmd(lines[0], lines, ln)) return;   // 2026-12-11：战场 AI / 托管命令集中分发
    if (!strcmp(lines[0], "__shop__")) {
        dump_shop();
        return;
    }
    if (!strcmp(lines[0], "__shop_buy__")) {
        int k = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &k);
        shop_buy(k);
        return;
    }
    if (!strcmp(lines[0], "__shop_exit__")) {   // 2026-12-08：点「走了」退出商店
        shop_exit();
        return;
    }
    if (!strcmp(lines[0], "__chest_open__")) {   // 2026-12-08：点宝箱（chest 按钮）
        open_chest();
        return;
    }
    if (!strcmp(lines[0], "__event_skip__")) {   // 2026-12-08：事件结果点 skip；第二行可选 wait_ms
        int wait = 600;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &wait);
        event_skip(wait);
        return;
    }
    if (!strcmp(lines[0], "__event_choose_native__")) {   // 唯一选项路径：写 ev+0x100 → 点当前事件的可点选项按钮
        int i = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &i);
        event_choose_native(i);
        return;
    }
    if (!strcmp(lines[0], "__event_panel_pick__")) {   // 替换面板：点本事件的 spellN/passiveN 槽位
        int slot = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &slot);
        event_panel_pick(slot);
        return;
    }
    if (!strcmp(lines[0], "__scan_ptr__")) {   // 2026-12-09：判活扫描（worker 线程，不再卡主线程）——第二行=逗号分隔候选地址 hex
        if (InterlockedCompareExchange(&g_scanPtrBusy, 1, 0) == 0) {
            strncpy_s(g_scanPtrList, lines[1], _TRUNCATE);
            HANDLE th = CreateThread(nullptr, 0, scan_ptr_thread, nullptr, 0, nullptr);
            if (th) CloseHandle(th); else InterlockedExchange(&g_scanPtrBusy, 0);
        } else {
            logf("scanptr: already running");
        }
        return;
    }
    if (!strcmp(lines[0], "__ev_addr__")) {   // 2026-12-09：当前 WorldEvent 地址（g_worldEvent 缓存，不扫描）
        logf("evaddr: 0x%llx", (unsigned long long)g_worldEvent);
        return;
    }
    if (!strcmp(lines[0], "__ev_find__")) {   // 2026-12-09：eventdesc 候选扫描（dll C++，跳过 U+200B）——第二行 small|full，第三行 hex
        if (InterlockedCompareExchange(&g_evFindBusy, 1, 0) == 0) {
            InterlockedExchange(&g_evFindFull, !strcmp(lines[1], "full") ? 1 : 0);
            strncpy_s(g_evFindHex, lines[2], _TRUNCATE);
            HANDLE th = CreateThread(nullptr, 0, ev_find_thread, nullptr, 0, nullptr);
            if (th) CloseHandle(th); else InterlockedExchange(&g_evFindBusy, 0);
        } else {
            logf("evfind: already running");
        }
        return;
    }
    if (!strcmp(lines[0], "__event_state__")) {   // 2026-12-09 00:1x：事件状态机快照（state/options/btns）
        event_state_report();
        return;
    }
    if (!strcmp(lines[0], "__event_dump__")) {   // 2026-12-09 00:2x：dump 选项结构 hex（找属性/阈值字段）
        event_dump_options();
        return;
    }
    if (!strcmp(lines[0], "__event_ev__")) {   // 2026-12-09 00:3x：dump ev 里的指针（找事件猫）
        event_dump_ev();
        return;
    }
    if (!strcmp(lines[0], "__event_cat__")) {   // 2026-12-09 22:0x：在 ev/adv 的 Entity 里找 CatData（事件猫/队伍）
        event_cat_scan();
        return;
    }
    if (!strcmp(lines[0], "__adv_dump__")) {   // 2026-12-09 00:3x：dump 冒险管理器里的对象（找小队/猫）
        adv_dump();
        return;
    }
    if (!strcmp(lines[0], "__event_text__")) {   // 2026-12-09 00:3x：dump 事件里的字符串（找描述文本）
        event_dump_text();
        return;
    }
    if (!strcmp(lines[0], "__btn__")) {   // 2026-12-08：按名字点最近缓存的 UI 按钮（事件选项=con_tt 等）
        const char* want = lines[1];
        void* b = nullptr;
        for (int i = 0; i < g_btnN; i++) if (!strcmp(g_btnCache[i].name, want)) { b = g_btnCache[i].ptr; break; }
        logf("btn: want=%s -> %p (cache n=%d)", want, b, g_btnN);
        if (b) {
            unsigned long long base = (unsigned long long)(hc_game_base());
            // 2026-12-15：通用按名点击先走原生 Button::Click（0x9A02E0）；fault 才退老路（+0x130 / impl vt[2]）。
            if (!call_button_native(b, want, base)) call_button(b, want, base);
        } else logf("btn: no cached button named '%s'", want);
        return;
    }
    if (!strcmp(lines[0], "__btn_full__")) {   // 2026-12-08 22:3x：完整按钮点击 0x9CE600(btn)
        // Button::Click 的真实流程：设 +0xA2 状态位（按下+触发）→ 调 [+0x98] 回调的 vt[+0x10] → 收尾。
        // `__btn__` 走的是 +0x130 回调的 vt[2]，绕过了这条；面板/技能槽这类按钮可能要完整路径才生效。
        const char* want = lines[1];
        void* b = nullptr;
        for (int i = 0; i < g_btnN; i++) if (!strcmp(g_btnCache[i].name, want)) { b = g_btnCache[i].ptr; break; }
        if (!b) { logf("btnfull: no cached button named '%s'", want); return; }
        unsigned long long base = (unsigned long long)(hc_game_base());
        void* cb = *(void**)((char*)b + 0x98);
        logf("btnfull: want=%s -> %p cb98=%p -> 0x9CE600", want, b, cb);
        call_click_full(b, base);
        return;
    }
    if (!strcmp(lines[0], "__map__")) {   // 2026-12-08 22:4x：立刻刷新 run/map_state.json（外部薄客户端用）
        void* ms = g_mapScreen;
        if (!ms) { logf("map: no MapScreen cached"); return; }
        dump_map_state(ms, true);
        logf("map: dumped force=1 writes=%ld", (long)g_mapWrites);
        return;
    }
    if (!strcmp(lines[0], "__btnlist__")) {   // 2026-12-08：列最近缓存的按钮名→地址
        logf("btnlist: n=%d", g_btnN);
        for (int i = 0; i < g_btnN; i++) logf("btnlist: [%d] %s -> %p", i, g_btnCache[i].name, g_btnCache[i].ptr);
        logf("btnlist: anon n=%d", g_anonN);
        for (int i = 0; i < g_anonN; i++) logf("btnlist: anon[%d] -> %p", i, g_anonBtns[i]);
        return;
    }
    if (!strcmp(lines[0], "__anon__")) {   // 2026-12-08：点第 i 个无名按钮（事件选项候选）
        int i = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &i);
        if (i < 0 || i >= g_anonN || !g_anonBtns[i]) { logf("anon: no %d (n=%d)", i, g_anonN); return; }
        unsigned long long base = (unsigned long long)(hc_game_base());
        logf("anon: click [%d] -> %p", i, g_anonBtns[i]);
        call_button(g_anonBtns[i], "anon", base);
        return;
    }
    if (!strcmp(lines[0], "__pause__")) {   // 2026-12-08：程序化暂停（0x298EE0）
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("pause: start");
        pause_call(base);
        return;
    }
    if (!strcmp(lines[0], "__pausestate__")) {   // 2026-12-08：读暂停状态（+0xC0）与 PauseMenu 指针
        void* dir = g_inputMgr;
        int paused = dir ? (int)*(unsigned char*)((char*)dir + 0xC0) : -1;
        void* pm = dir ? *(void**)((char*)dir + 0xB0) : nullptr;
        logf("pausestate: dir=%p paused=%d pm=%p", dir, paused, pm);
        return;
    }
    if (!strcmp(lines[0], "__resume__")) {   // 2026-12-08：关闭暂停（0x299140；恢复）
        unsigned long long base = (unsigned long long)hc_game_base();
        resume_call(base);
        return;
    }
    if (!strcmp(lines[0], "__pause_menu__")) {   // 2026-12-08：按暂停菜单按钮（resume/menu/desktop）
        unsigned long long base = (unsigned long long)hc_game_base();
        const char* w = lines[1];
        void* btn = nullptr;
        if (!strcmp(w, "resume")) btn = g_pauseResumeBtn;
        else if (!strcmp(w, "menu")) btn = g_pauseQuitMenuBtn;
        else if (!strcmp(w, "desktop")) btn = g_pauseQuitDesktopBtn;
        logf("pause_menu: which=%s btn=%p", w, btn);
        call_button(btn, w, base);
        return;
    }
    if (!strcmp(lines[0], "__sceneobj__")) {        unsigned long long vt = 0;
        int size = 0x400;
        if (lines[1][0]) sscanf_s(lines[1], "%llx %x", &vt, &size);
        if (!vt) { logf("scene: usage line2 = '<vtable_rva_hex> [size_hex]'"); return; }
        dump_scene_object(vt, size);
        return;
    }
    if (!strcmp(lines[0], "__menu_goto__")) {   // 2026-12-08：调 0x1C6980（lambda 里创建组件）
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("menu_goto: start");
        menu_goto_call(base);
        return;
    }
    if (!strcmp(lines[0], "__menu_slot__")) {   // 2026-12-08：存档选择页点槽 3（bounds2）
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("menu_slot: start");
        menu_slot_call(base);
        return;
    }
    if (!strcmp(lines[0], "__slot_probe__")) {   // 2026-12-08：点槽参数探针
        slot_probe_call();
        return;
    }
    if (!strcmp(lines[0], "__menu_slot2__")) {   // 2026-12-08：程序化点槽（0x1C2ED0(&{saveSel, idx})）
        int idx = 2;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &idx);
        unsigned long long base = (unsigned long long)hc_game_base();
        menu_slot2_call(base, idx);
        return;
    }
    if (!strcmp(lines[0], "__menu_cb__")) {   // 2026-12-08：调 btn_play 的 lambda 回调（_Do_call）
        unsigned long long base = (unsigned long long)hc_game_base();
        logf("menu_cb: start");
        menu_cb_call(base);
        return;
    }
    if (!strcmp(lines[0], "__menu_factory__")) {   // 2026-12-08：用缓存的 factory 参数调 0x1C7340
        unsigned long long base = (unsigned long long)hc_game_base();
        if (!g_menuFacRcx) { logf("menu_factory: no cached params"); return; }
        logf("menu_factory: call 0x1C7340 rcx=%p r8=%p r9=%p", g_menuFacRcx, g_menuFacR8, (void*)g_menuFacR9);
        menu_factory_call(base);
        return;
    }
    if (!strcmp(lines[0], "__menu_init__")) {   // 2026-12-08：复现「点开始」→ 创建 SaveSelection
        unsigned long long base = (unsigned long long)hc_game_base();
        if (!g_menuInitRcx) { logf("menu_init: no cached params (click 开始 once first)"); return; }
        logf("menu_init: call 0x1C4910 rcx=%p rdx=%p", g_menuInitRcx, g_menuInitRdx);
        menu_init_call(base);
        return;
    }
    if (!strcmp(lines[0], "__units__")) {
        dump_units();
        return;
    }
    if (!strcmp(lines[0], "__enter_node2__")) {
        int idx = -1;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &idx);
        enter_node2(idx);
        return;
    }
    // 2026-12-08 22:1x：强制进节点（跳过 +0x18C「可进」检查）——只为复现 exit 崩溃/测非相邻节点，
    // 语义上不等价于正常玩法（正常只能进相邻的可进节点）。
    if (!strcmp(lines[0], "__enter_force__")) {
        int idx = -1;
        if (lines[1][0]) sscanf_s(lines[1], "%d", &idx);
        enter_node2(idx, true);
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
        unsigned long long ekey = 0;
        char itemId[64] = {0};
        int kind = 0;
        if (lines[1][0]) sscanf_s(lines[1], "%llu %63s %d", &ekey, itemId, (unsigned)sizeof(itemId), &kind);
        if (ekey && itemId[0]) equip_item_by_id(ekey, itemId, kind);
        else logf("equip_item: usage line2 = '<key> <itemId> <kind>'");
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
    if (!strcmp(lines[0], "__move_cats__")) {
        int ref = lines[2][0] ? atoi(lines[2]) : 0;
        move_cats(lines[1], ref);
        return;
    }
    // 2026-12-13 调试：走「UI 请求」路径（不经过鼠标点击），隔离「点击/ImGui 路径」与「select/move 逻辑」。
    if (!strcmp(lines[0], "__ui_select__")) {
        int k = lines[1][0] ? atoi(lines[1]) : 0;
        if (k) house_select_request(k);
        return;
    }
    if (!strcmp(lines[0], "__ui_move__")) {
        int ref = lines[2][0] ? atoi(lines[2]) : 0;
        if (lines[1][0]) house_move_request(lines[1], ref);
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
        unsigned long long gbase = (unsigned long long)hc_game_base();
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

// 2026-12-08：game 全局 0x1411D90 在本版 exe 里零引用（失效）；改成从游戏自己的调用里缓存
// catMap —— GetCatDataByKey 的 rcx 就是 map，且该函数在家园/抽屉流程会被游戏调用。
static void* g_getcatOrig = nullptr;
static void* __fastcall hook_getcatdata(void* map, unsigned long long key) {
    if (map && !g_catMapFromGame) g_catMapFromGame = map;
    return ((void* (__fastcall*)(void*, unsigned long long))g_getcatOrig)(map, key);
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
            // 2026-12-13：抽屉猫实时高亮——游戏里点猫/焦点变化经过 SelectCat 时记 key
            // （hCI 撤掉后 current_drawer_key 只能靠这里更新）。
            if (k > 0 && k < 100000000) g_lastCatKey = k;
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

// --- 2026-12-06：RVA 漂移自检（hook 前确认函数起点） ---------------------------
// 游戏小补丁会把 RVA 整体漂移（例如 -0x10）。漂移后旧 RVA 会落在函数中间，
// inline hook 改写中间指令 → 游戏一调用就崩。装 hook 前用 exe 的 .pdata 函数表核对：
// 不是函数起点就跳过该 hook（丢实验功能，不崩游戏）。
static UINT_PTR g_pdBeg[65536];
static UINT_PTR g_pdEnd[65536];
static int      g_pdN = 0;
static bool     g_pdLoaded = false;
static void pv_load_pdata() {
    if (g_pdLoaded) return;
    g_pdLoaded = true;
    char path[MAX_PATH] = {0};
    if (!GetModuleFileNameA(nullptr, path, MAX_PATH)) return;
    FILE* f = fopen(path, "rb");
    if (!f) return;
    unsigned char hdr[0x1000];
    size_t got = fread(hdr, 1, sizeof(hdr), f);
    if (got < 0x200) { fclose(f); return; }
    uint32_t peoff = *(uint32_t*)(hdr + 0x3C);
    if (peoff + 0x18 > got) { fclose(f); return; }
    unsigned char* nt = hdr + peoff;
    if (*(uint32_t*)nt != 0x00004550) { fclose(f); return; }
    uint16_t nsec = *(uint16_t*)(nt + 6);
    uint16_t optsz = *(uint16_t*)(nt + 20);
    uint32_t secOff = peoff + 24 + optsz;
    for (int i = 0; i < nsec; i++) {
        uint32_t off = secOff + i * 40;
        if (off + 40 > got) break;
        unsigned char* s = hdr + off;
        if (strncmp((const char*)s, ".pdata", 6) != 0) continue;
        uint32_t vsize = *(uint32_t*)(s + 8);
        uint32_t rptr = *(uint32_t*)(s + 20);
        if (fseek(f, (long)rptr, SEEK_SET) != 0) break;
        uint32_t cnt = vsize / 12;
        if (cnt > 65536) cnt = 65536;
        for (uint32_t k = 0; k < cnt && g_pdN < 65536; k++) {
            uint32_t b = 0, e = 0, u = 0;
            if (fread(&b, 4, 1, f) != 1 || fread(&e, 4, 1, f) != 1 || fread(&u, 4, 1, f) != 1) break;
            if (b) { g_pdBeg[g_pdN] = b; g_pdEnd[g_pdN] = e; g_pdN++; }
        }
        break;
    }
    fclose(f);
}
static bool pv_is_func_start(UINT_PTR rva) {
    pv_load_pdata();
    for (int i = 0; i < g_pdN; i++) if (g_pdBeg[i] == rva) return true;
    return false;
}
static bool pv_in_func(UINT_PTR rva) {
    pv_load_pdata();
    for (int i = 0; i < g_pdN; i++) if (rva >= g_pdBeg[i] && rva < g_pdEnd[i]) return true;
    return false;
}
// 直调游戏函数前的统一校验：不是 .pdata 函数起点就跳过并记日志（fail-open 仅当 pdata 未读到）。
// 与 install_verified 同一判据，针对「调用」而不是「hook」——2026-12-08 进家园崩在直调的 0x987020。
// 当前无调用者（同日 ECS 改成「直接读组件表」，不再调刷新函数）；以后加高风险直调时用它。
static bool pv_call_ok(const char* tag, UINT_PTR rva) {
    pv_load_pdata();
    if (g_pdN > 0 && !pv_is_func_start(rva)) {
        logf("call %s rva=0x%llX SKIPPED (not a function start%s)", tag, (unsigned long long)rva,
             pv_in_func(rva) ? ", inside function" : "");
        return false;
    }
    return true;
}

// 2026-12-08：主菜单「开始」→ 存档选择的参数抓取（只 log + 转发，不改行为）。
// 点一次「开始」，日志给出 rcx/rdx/r8/r9；之后用同样的参数模式在 dll 里复现。
static void* g_saveSelFactoryOrig = nullptr;
static void* g_saveSelInitOrig = nullptr;
static void* g_uiClickOrig = nullptr;
static void __fastcall hook_savesel_factory(void* a1, void* a2, void* a3, void* a4) {
    g_menuFacRcx = a1; g_menuFacR8 = a3; g_menuFacR9 = (unsigned long long)a4;
    logf("menu: factory rcx=%p rdx=%p r8=%p r9=%p", a1, a2, a3, a4);
    if (g_saveSelFactoryOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_saveSelFactoryOrig)(a1, a2, a3, a4);
}
static void __fastcall hook_ui_click(void* a1, void* a2, void* a3, void* a4) {
    // 0x9C8BC0：UI 按钮点击处理。rdx=事件对象（+0x20 目标、+0x28 kind），抓结构看能否构造。
    unsigned long long tgt = 0, kind = 0;
    if (a2) {
        __try {
            tgt = *(unsigned long long*)((char*)a2 + 0x20);
            kind = *(unsigned long long*)((char*)a2 + 0x28);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    logf("ui_click: this=%p ev=%p ev20=%llX ev28=%llX", a1, a2, tgt, kind);
    if (g_uiClickOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_uiClickOrig)(a1, a2, a3, a4);
}
// 2026-12-08 14:5x：存档页「点槽」链路参数抓取（确认框 0x79CBA0 / 进档过渡 0x1C2ED0 / 槽 update 0x1C20B0），只 log + 转发。
// （g_slotConfirmOrig / g_slotTransOrig / g_slotUpdateOrig / g_slotSaveSel / g_slotPCache / g_slotIdxCache 声明在文件前部。）
static void __fastcall hook_slot_confirm(void* a1, void* a2, void* a3, void* a4) {
    logf("slot_confirm: rcx=%p rdx=%p r8=%p r9=%p", a1, a2, a3, a4);
    if (g_slotConfirmOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_slotConfirmOrig)(a1, a2, a3, a4);
}
static void __fastcall hook_slot_trans(void* a1, void* a2, void* a3, void* a4) {
    unsigned long long p = 0; int idx = -1;
    if (a1) {
        __try { p = *(unsigned long long*)a1; idx = *(int*)((char*)a1 + 8); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    g_slotPCache = p; g_slotIdxCache = idx;
    logf("slot_trans: rcx=%p p=%llX idx=%d rdx=%p r8=%p", a1, p, idx, a2, a3);
    if (g_slotTransOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_slotTransOrig)(a1, a2, a3, a4);
}
static void __fastcall hook_slot_update(void* a1, void* a2, void* a3, void* a4) {
    if (g_slotSaveSel != a1) { g_slotSaveSel = a1; logf("slot_update: this=%p rdx=%p", a1, a2); }
    if (g_slotUpdateOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_slotUpdateOrig)(a1, a2, a3, a4);
}
// 2026-12-08：暂停管理器（0x298DD0 的 this；0x298EE0 打开 PauseMenu 的 this 就是它）。
static void __fastcall hook_298dd0(void* a1, void* a2, void* a3, void* a4) {
    if (!g_inputMgr) { g_inputMgr = a1; logf("inputmgr: this=%p rdx=%p", a1, a2); }
    if (g_298dd0Orig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_298dd0Orig)(a1, a2, a3, a4);
}
// 2026-12-08：0x99D650(root, &name, &str12, &functor) 建按钮；抓 btn_play 的返回对象
static void* __fastcall hook_ui_makebtn(void* a1, void* a2, void* a3, void* a4) {
    char nm[32] = {0};
    if (a2) {
        unsigned long long sz = 0;
        __try { sz = *(unsigned long long*)((char*)a2 + 0x10); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        const char* d = (sz <= 15) ? (const char*)a2 : (const char*)*(unsigned long long*)a2;
        if (sz && sz < 32) { __try { memcpy(nm, d, (size_t)sz); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    }
    void* ret = nullptr;
    if (g_uiMakeBtnOrig)
        ret = ((void*(__fastcall*)(void*, void*, void*, void*))g_uiMakeBtnOrig)(a1, a2, a3, a4);
    if (ret && nm[0]) {
        static int cnt = 0;
        if (cnt < 40) { ++cnt; logf("menu_btn: name='%s' -> %p", nm, ret); }
        else if (strstr(nm, "pb_") || strstr(nm, "PauseMenu") ||
                 strcmp(nm, "btn_play") == 0 || strcmp(nm, "bounds0") == 0)
            logf("menu_btn#: name='%s' -> %p", nm, ret);
        if (strcmp(nm, "btn_play") == 0) { g_menuPlayBtn = ret; g_tickMainMenu = GetTickCount(); }
        if (strcmp(nm, "bounds2") == 0) g_slotBtn = ret;
        if (strcmp(nm, "Button_PauseMenu_Resume") == 0 || strstr(nm, "pb_resume")) g_pauseResumeBtn = ret;
        if (strcmp(nm, "Button_PauseMenu_QuitToMenu") == 0 || strstr(nm, "pb_menu")) g_pauseQuitMenuBtn = ret;
        if (strcmp(nm, "Button_PauseMenu_QuitToDesktop") == 0 || strstr(nm, "pb_quit")) g_pauseQuitDesktopBtn = ret;
        if (strcmp(nm, "openclose") == 0) {
            if (g_openCloseCnt < 8) { g_openCloseBtns[g_openCloseCnt] = ret; logf("openclose[%d] -> %p", g_openCloseCnt, ret); g_openCloseCnt++; }
        }
        if (strcmp(nm, "exit") == 0) { g_shopExitBtn = ret; logf("shop_exit_btn: 'exit' -> %p", ret); }
        if (strcmp(nm, "chest") == 0) { g_chestBtn = ret; logf("chest_btn: 'chest' -> %p", ret); }
        // 2026-12-08 19:5x：通用名字→指针缓存（覆盖同名，最多 24 个）——供 `__btn__ <name>` 用。
        // 2026-12-09：带出生 tick（born），事件内取按钮时只认本事件生命周期内的对象。
        {
            bool found = false;
            for (int i = 0; i < g_btnN; i++)
                if (!strcmp(g_btnCache[i].name, nm)) { g_btnCache[i].ptr = ret; g_btnCache[i].born = GetTickCount(); found = true; break; }
            if (!found && g_btnN < 48) {
                strncpy_s(g_btnCache[g_btnN].name, nm, _TRUNCATE);
                g_btnCache[g_btnN].ptr = ret;
                g_btnCache[g_btnN].born = GetTickCount();
                g_btnN++;
            }
        }
    } else if (ret) {
        // 2026-12-08 20:0x：无名按钮（事件选项点击层候选）按创建顺序缓存。
        if (g_anonN < 16) { g_anonBtns[g_anonN] = ret; logf("anon_btn: [%d] -> %p", g_anonN, ret); g_anonN++; }
    }
    return ret;
}
// 2026-12-08：0x1C6980（lambda 里「创建组件」）的调用观察 + 参数缓存
static void __fastcall hook_menu_goto(void* a1, void* a2, void* a3, void* a4) {
    int busy = -1;
    if (a1) { __try { busy = *(unsigned char*)((char*)a1 + 0x4B0); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    logf("menu_goto: rcx=%p rdx=%p r8=%p r9=%p busy=%d", a1, a2, a3, a4, busy);
    g_gotoRcx = a1; g_gotoRdx = a2; g_gotoR8 = a3;
    if (g_gotoOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_gotoOrig)(a1, a2, a3, a4);
}
static void __fastcall hook_savesel_init(void* a1, void* a2, void* a3, void* a4) {
    g_menuInitRcx = a1; g_menuInitRdx = a2;
    logf("menu: init rcx=%p rdx=%p r8=%p r9=%p", a1, a2, a3, a4);
    g_tickSavesel = GetTickCount();   // 2026-12-09 状态机：存档选择页
    if (g_saveSelInitOrig)
        ((void(__fastcall*)(void*, void*, void*, void*))g_saveSelInitOrig)(a1, a2, a3, a4);
}

// 校验后安装：不是函数起点就跳过并记日志（返回 0）。fail-open 仅当 pdata 没读到时。
static int install_verified(const char* name, UINT_PTR rva, void* fn, void** orig) {
    pv_load_pdata();
    if (g_pdN > 0 && !pv_is_func_start(rva)) {
        logf("hook %s rva=0x%llX SKIPPED (not a function start%s)", name, (unsigned long long)rva,
             pv_in_func(rva) ? ", inside function" : "");
        return 0;
    }
    int h = hc_install(rva, 0, fn, orig, 100, OWNER);
    logf("hook %s rva=0x%llX ok=%d", name, (unsigned long long)rva, h);
    return h;
}

static DWORD WINAPI init_thread(LPVOID) {
    Sleep(1500);
    if (!hc_init()) { logf("hook backend init failed (no usable hook backend)"); return 0; }
    logf("init begin owner=%s base=0x%llX backend=%s", OWNER, (unsigned long long)hc_game_base(), hc_backend());
    if (hc_backend_reason()[0]) logf("hook backend fallback: %s", hc_backend_reason());
    read_ini();
    host_load_config();   // 2026-12-11：恢复托管开关/名单（run\host_config.json）
    weight_over_load();   // 2026-12-11：恢复两级权重偏好（run\host_weights.txt）
    {
        // 2026-12-11：启动时清空命令文件，避免重放遗留命令（不再依赖 mtime 去重）。
        FILE* fw = nullptr;
        if (fopen_s(&fw, CONSOLE_CMD_FILE, "w") == 0 && fw) fclose(fw);
    }

    int hTurn = 0, hFrame = 0;
    // 2026-12-03（1.2）：RVA 已重定位（证据 notes/mewgenics/1.2-hooks.md），
    // 战斗三件套 + console 恢复安装；命令泵仍挂 CatDrawer update（见 hook_cat_drawer）。
    if (g_turnOn) {
        hTurn = hc_install(RVA_NEXT_TURN, 0, (void*)&hook_nextturn, (void**)&g_nextTurnOrig, 100, OWNER);
        logf("hook NextTurn rva=0x%llX ok=%d", (unsigned long long)RVA_NEXT_TURN, hTurn);
    }
    // FrameBegin 1.2 = 0x9D65A0：命令泵挂这里（每 15 帧 poll 一次），冒险中也能执行。
    hFrame = hc_install(RVA_FRAME_BEGIN, 0, (void*)&hook_frame, (void**)&g_frameOrig, 100, OWNER);
    logf("hook FrameBegin rva=0x%llX ok=%d", (unsigned long long)RVA_FRAME_BEGIN, hFrame);
    int hApply = 0;
    hApply = hc_install(RVA_APPLY, 0, (void*)&hook_apply, (void**)&g_applyOrig, 100, OWNER);
    logf("hook ApplyTurnAction rva=0x%llX ok=%d", (unsigned long long)RVA_APPLY, hApply);
    // 2026-12-11：AI 决策观测（Brain::GetChoice）。EA 表函数只能入口 detour；GetChoice 有 EH，入口 16 字节无 rip-relative，可搬。
    int hBrainChoice = install_verified("hBrainChoice", 0x13DA80, (void*)&hook_brain_getchoice, (void**)&g_brainChoiceOrig);
    (void)hBrainChoice;
    // 2026-12-11：回合开始刷新 0x13D230（托管中面板同步 + 自动托管状态机记录行动者）。
    int hUiSync = install_verified("hUiSync", 0x13D240, (void*)&hook_13d230, (void**)&g_13d230Orig);
    (void)hUiSync;
    int hFocus = install_verified("hFocus", 0x8BFA70, (void*)&hook_8c1d40, (void**)&g_8c1d40Orig);
    {   // 2026-12-12：fuzz/stress 收尾崩溃修复（0x3728F0 列表 NULL 槽）
        int hSweep = install_verified("hTestSweep", 0x370080, (void*)&hook_test_sweep, (void**)&g_testSweepOrig);
        (void)hSweep;
    }
    {   // 2026-12-12：捕获 DebugConsole（0x98C920 系统注册）
        int hSysReg = install_verified("hSysReg", 0x98A9D0, (void*)&hook_sys_register, (void**)&g_sysRegOrig);
        (void)hSysReg;
    }
    {   // 2026-12-12：观察 ExecuteCommand 实际进入（验证 __exec__）
        int hExecCmd = install_verified("hExecCmd", 0xA35B40, (void*)&hook_exec_cmd, (void**)&g_execCmdOrig);
        (void)hExecCmd;
    }
    {   // 2026-12-15：过场创建 hook（0x849FD0 返回 SwfCutscene*）——机制化跳过场（方案 A）
        int hSwfCut = install_verified("hSwfCut", 0x847AC0, (void*)&hook_swfcut_start, (void**)&g_swfCutOrig);
        logf("hook hSwfCut=%d", hSwfCut);
    }
    {   // 2026-12-12：GetChoice 外层入口——换脑（AI 驱动，抢跑修复）
        int hGc2 = install_verified("hGc2", 0x13D3E0, (void*)&hook_getchoice_outer, (void**)&g_gcOuterOrig);
        (void)hGc2;
    }
    {   // 2026-12-12：轮次收尾——fuzz 每轮结束重载
        int hRoundEnd = install_verified("hRoundEnd", 0x37CE40, (void*)&hook_round_end, (void**)&g_roundEndOrig);
        (void)hRoundEnd;
    }
    {   // 2026-12-12：每轮重载参数抓取（0x387900）。2026-12-14：改用途为 __set_level__（fuzz 每轮指定关卡）而安装。
        int hAct = install_verified("h387900", 0x385090, (void*)&hook_387900, (void**)&g_387900Orig);
        (void)hAct;
    }
    {   // 2026-12-14：fuzz 加速（批推进）——0x375CB0 每游戏帧推进 1 帧，测试模式循环 N 次
        int hB = install_verified("h375CB0", 0x373440, (void*)&hook_375cb0, (void**)&g_375cb0Orig);
        (void)hB;
    }
    {   // 2026-12-12 观测：0x378BB0 系统对象（名单 [obj+0x668] 的来源）
        int hSys = install_verified("h378BB0", 0x376340, (void*)&hook_378bb0, (void**)&g_378bb0Orig);
        (void)hSys;
    }
    {   // 2026-12-12 观测：0x36F760 装场调用计数（决定重载是否多余）
        int h36 = install_verified("h36F760", 0x36CEF0, (void*)&hook_36f760, (void**)&g_36f760Orig);
        (void)h36;
    }
    {   // 2026-12-13：装场队列观测（0x3D3C60 填充者 / 0x371D30 消费者，只读）
        int h3d = install_verified("h3D3C60", 0x3D11F0, (void*)&hook_3d3c60, (void**)&g_3d3c60Orig);
        int h37 = install_verified("h371D30", 0x36F4C0, (void*)&hook_371d30, (void**)&g_371d30Orig);
        int hb140 = install_verified("h37B140", 0x3788D0, (void*)&hook_37b140, (void**)&g_37b140Orig);
        int hb090 = install_verified("h371090", 0x36E820, (void*)&hook_371090, (void**)&g_371090Orig);
        int hq98 = 0;   // 2026-12-13：0x98AAD0 是内存分配器，hook 它危险——不装
        (void)h3d; (void)h37; (void)hb140; (void)hb090; (void)hq98;
    }
    {   // 2026-12-12：fuzz 速度节流（0x373180，测试模式下每动作 Sleep）
        int h37 = install_verified("h373180", 0x370910, (void*)&hook_373180, (void**)&g_373180Orig);
        (void)h37;
    }
    {   // 2026-12-12：Character 析构（0x37C830）——测试期不销毁（防尸体被摧毁后永久消失）
        int hDt = install_verified("hCharDtor", 0x379FC0, (void*)&hook_char_dtor, (void**)&g_charDtorOrig);
        (void)hDt;
    }
    {   // 2026-12-12：后台扫描 console 对象（避免首次 __exec__ 卡 ~10 秒）
        if (!g_debugConsole && !g_scanRunning) {
            g_scanRunning = 1;
            CreateThread(nullptr, 0, scan_console_thread, nullptr, 0, nullptr);
        }
    }
    // 2026-12-12：hTestRound（0x37DEB0 第二轮拦截）已撤——真机验证：直接 ret 会让外层继续执行到
    // 无效状态（0x98CAA0 引用计数悬空 / 0x37DCA8），两种模式都在挡后 0.1s 崩。测试模式收尾不完整，
    // 不修第二轮；第一轮完整跑完后按「一场一重启」使用。
    (void)hFocus;
    int hDmg = install_verified("hDmg", RVA_RECEIVE_DMG, (void*)&hook_damage, (void**)&g_dmgOrig);
    // 2026-12-15：旧 Console 观察 hook（0xA0F910，签名未验）已删除——控制台走 g_debugConsole + ExecuteCommand 直调，
    // 见 exec_console_line / __exec__ 与 notes/mewgenics-console.md。
    logf("hook Console skipped (removed 2026-12-15; console via ExecuteCommand direct)");
#if 0   // ClassChooser：1.2 RVA 未定/未验（见 notes/mewgenics/1.2-hooks.md）
    int hCC = install_verified("hCC", 0x142B60, (void*)&hook_classChooserInit, (void**)&g_ccInitOrig);
#endif
    // 2026-12-03 12:0x：装备链已按 1.1 特征重定位（notes/mewgenics/1.2-hooks.md）。
    // 先装观测 hook（EquipWrap/Equip2/Ins1）拿真实参数；程序化装备的调用 RVA 已同步换成 1.2 值。
    logf("hook EquipWrap rva=0x%llX skipped (crash 2026-12-06 unequip)", (unsigned long long)RVA_EQUIPWRAP);
    // 2026-12-03 12:03 实测：hook 0xCEDD0 后，点「穿」装备 → 游戏 0xc0000005 @0x95E661（0xCEDD0 内部调 0x95E640 处）崩溃。
    // 0xCEDD0 的签名/身份可疑（经它时 r8 是垃圾值、data 像 UI 文本缓冲），先撤掉；
    // 穿装备路径改由 EquipWrap(0xCF2C0) 观测（1.1 里手动装/卸都经过它）。见 notes/mewgenics/1.2-hooks.md。
    int hEq2 = 0;
    logf("hook Equip2 rva=0x%llX skipped (crashed 2026-12-03 12:03)", (unsigned long long)RVA_EQUIP2);
    // 2026-12-06：Ins1 hook 在 buildid 27136843 上会让卸下崩（inline hook 改写入口指令后
    // 游戏执行 insert_item 时跳坏，崩在 dll 0xA72xx；崩前无 ins1 日志 = 没走到 hook 体）。
    // 它只服务于 __unequip_cur__ 实验（缓存 g_invPtr），面板不需要，先不装。
    int hIns1 = install_verified("hIns1", RVA_INSERT_ITEM, (void*)&hook_ins1, (void**)&g_ins1Orig);
    int hUI = install_verified("hUI", RVA_UI_EVENT, (void*)&hook_ui_event, (void**)&g_uiOrig);
    // 2026-12-06：RVA 已修正为函数起点（+0x10 漂移），恢复安装验证。
    int hIBox = install_verified("hIBox", RVA_IBOX_CLICK, (void*)&hook_ibox_click, (void**)&g_iboxOrig);
    int hAf = install_verified("hAf", RVA_INV_UPDATE, (void*)&hook_af, (void**)&g_afOrig);
    int hPSync = install_verified("hPSync", RVA_PANEL_SYNC, (void*)&hook_panel_sync, (void**)&g_psyncOrig);
    logf("hook Equip2(cedd) rva=0x%llX skipped (crash 2026-12-06)", (unsigned long long)RVA_EQUIP2);
    logf("hook EquipDrag rva=0x%llX skipped (crash 2026-12-06)", (unsigned long long)RVA_EQUIP_DRAG);
    logf("hook Equip2Wrap rva=0x%llX skipped (crash 2026-12-06)", (unsigned long long)RVA_EQUIP2_WRAP);
    // 2026-12-03 B3（1.2）：当前猫探针
    int hCD = install_verified("hCD", RVA_DRAWER_UPDATE, (void*)&hook_cat_drawer, (void**)&g_drawerOrig);
    // 2026-12-08：缓存游戏自己传给 GetCatDataByKey 的 map（game 全局失效的替代）
    int hGCD = install_verified("hGCD", RVA_GETCATDATA, (void*)&hook_getcatdata, (void**)&g_getcatOrig);
    // 2026-12-13 重装测试：12-08 撤掉是「家园崩溃时先撤它」的 A/B 结论，不是签名失败。
    // 0xE68F0 在新版本仍是函数起点（序言存 rcx/r8/r9，4 参数，与 detour 签名一致）。
    int hCI = install_verified("hCI", RVA_CATINFO, (void*)&hook_cat_info, (void**)&g_infoOrig);
    int hCL = install_verified("hCL", RVA_SELECTCAT, (void*)&hook_cat_list, (void**)&g_listOrig);
    // 屏幕→家园世界坐标 hook 撤掉（主菜单也走 0x995290，hook 破坏主菜单鼠标）。
    // int hSTW = hc_install(0x995290, 0, (void*)&hook_stw, (void**)&g_stwOrig, 10, OWNER);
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
        // 2026-12-13 重定位（子智能体 RTTI 证实）：House::update 真正的 vtable 槽 = 0x1EE770
        // （House vtable 0xF44248 slot10，RTTI .?AVHouse@glaiel@@）；0x1ECDC0 只是它调用的 UI
        // 子函数（不读 rdx、不碰 House+0x88）——上次 hook 0x1ECDC0 读 0x88 失败就是这个原因。
        int hHU = install_verified("hHU", 0x1EE8C0, (void*)&hook_house_update, (void**)&g_hupOrig);
        // 2026-12-13：0x1EECBF 的 stub 内点 hook 在 Mewjector 链下跳转错位（进家园崩 0x1EECCB），
        // 先关掉；等确认后端对「函数内点」的 trampoline 语义再开（或换 MinHook 直装）。
        // build_hit_stub();
        // int hHit = hc_install(0x1EECBF, 0, (void*)g_hitStub, (void**)&g_hitTramp, 100, "mewobs");
        // logf("hook hitpoint rva=0x1EECBF ok=%d", hHit);
        // 2026-12-13：hRP 装 0x1ECDC0（1.2a 的 0x1ECBE0/rdx 方案等价物）——入口 rdx = [House+0x88]
        // ?: 本帧命中（0x1EF209 唯一调用点）。MJ 站点按 LDE 解码到指令边界，函数起点序言可安全覆盖。
        int hRP = install_verified("hRP", 0x1ECED0, (void*)&hook_room_panel, (void**)&g_panelOrig);
    }
    // 2026-12-06 23:3x：场景 tick——地图/升级屏 update（装备屏用上面的 hAf，家园用 hHU）。
    int hMapUp = install_verified("hMapUp", RVA_MAP_UPDATE, (void*)&hook_map_update, (void**)&g_mapUpOrig);
    // 2026-12-08 1.2 重定位（事件观测线，见 tmp/20261208-reloc/reloc_final.json）：
    // hook 只能装 .pdata 函数起点；直调点（roll/apply/next）用「函数内点」值在别处，不混用。
    // 2026-12-08：进节点诊断 hook——记录手动点击 EnterNode 的真实调用者（12-07 文档地址链不可信）。
    int hEnterNode = install_verified("hEnterNode", 0x3A4070, (void*)&hook_enter_node, (void**)&g_enterNodeOrig);
    logf("hook enterNode rva=0x3A68D0 ok=%d", hEnterNode);
    // 2026-12-08 22:0x：出口 exit0 诊断（见 hook_exit_* 与 crash_veh 注释）。
    // 实测（22:0x，带鱼纠正）：装了 hook 0x3B17C0 时进 exit0 → 日志 "exit_diag: reg fault" 后卡在「在节点内」
    // —— 那是**游戏自己在 exit 流程里 AV**，被 hook 的 __except 接住，于是从「静默退进程」变成「卡住」。
    // 结论：崩溃点在 0x3B17C0 及其调用链内。所以链路 hook 默认不装（它们会吞异常、改变可观测症状），
    // 只有 run\exit_hooks.flag 存在时才装；现场改用 first-chance VEH（crash_veh）抓，记录后放行。
    {
        WIN32_FILE_ATTRIBUTE_DATA xfad;
        bool wantExitHooks = GetFileAttributesExA(mp("run\\exit_hooks.flag"), GetFileExInfoStandard, &xfad) != 0;
        if (!wantExitHooks) {
            logf("exit_diag: chain hooks off (no run\\exit_hooks.flag)");
        } else {
            int hExitReg = install_verified("hExitReg", 0x3AEF60, (void*)&hook_exit_reg, (void**)&g_exitRegOrig);
            int hExitFade = install_verified("hExitFade", 0x3AFD30, (void*)&hook_exit_fade, (void**)&g_exitFadeOrig);
            logf("hook exit_diag reg=%d fade=%d (settle 常装，见下)", hExitReg, hExitFade);
        }
    }
    AddVectoredExceptionHandler(1, crash_veh);
    SetUnhandledExceptionFilter(crash_filter);
    logf("exit_diag: VEH(first) + UEF installed");
    {
        // 0x3A7800 常装：exit 换图的地图名修复依赖它（2026-12-08 22:29 正式启用，见 hook_3a7800 注释）。
        int h37 = install_verified("h3A7800", 0x3A4FA0, (void*)&hook_3a7800, (void**)&g_3a7800Orig);
        // 2026-12-08 22:4x：结算 hook 常装——0x3A7C70 会改 visited / 重算可进，结算后立刻刷新地图状态。
        int hSet = install_verified("hExitSettle", 0x3A5410, (void*)&hook_exit_settle, (void**)&g_exitSettleOrig);
        logf("hook mapname fix (3A7800)=%d settle=%d", h37, hSet);
        WIN32_FILE_ATTRIBUTE_DATA tfad;
        if (GetFileAttributesExA(mp("run\\trans_diag.flag"), GetFileExInfoStandard, &tfad) != 0) {
            int hC6 = install_verified("hC6C40", 0x3C4180, (void*)&hook_3c6c40, (void**)&g_c6c40Orig);
            int hDF = install_verified("h62F30", 0x62F70, (void*)&hook_62f30, (void**)&g_dbf30Orig);
            int h93 = install_verified("h93D720", 0x93B480, (void*)&hook_93d720, (void**)&g_93d720Orig);
            logf("hook trans diag 3C6C40=%d 62F30=%d 93D720=%d", hC6, hDF, h93);
        } else {
            logf("trans_diag: off (no run\\trans_diag.flag)");
        }
    }
    int hEvInit = install_verified("hEvInit", 0x2F0950, (void*)&hook_ev_init, (void**)&g_evInitOrig);
    int hEvSw = install_verified("hEvSwitch", 0x3CD810, (void*)&hook_ev_switch, (void**)&g_evSwOrig);
    // 2026-12-15 16:0x：WorldEvent 构造时立即缓存实例（首个事件不再等后台全内存扫 ~4.2s）
    int hEvCtor = install_verified("hEvCtor", 0x2F14E0, (void*)&hook_ev_ctor, (void**)&g_evCtorOrig);
    logf("hook evCtor=%d", hEvCtor);
    // 2026-12-07：观测手动 UI 路径（选项点击 / 然后呢按钮 / 名字解析）
    int hEvRoll = install_verified("hEvRoll", 0x93A0E0, (void*)&hook_ev_roll, (void**)&g_evRollOrig);
    int hEvApply = install_verified("hEvApply", 0x93A910, (void*)&hook_ev_apply, (void**)&g_evApplyOrig);
    // 2026-12-15：删掉「然后呢」专用路径（hBtnFactory / hEvNext2）——工厂 hook 从未触发过；链事件走 skip 已验证。
    int hEvName = install_verified("hEvName", 0x3A8FE0, (void*)&hook_ev_name, (void**)&g_evNameOrig);
    // 2026-12-08：hAvm2（0x9BC860 起点）装上后每帧刷 castpoint/PlayVoice 日志——观测噪音，先不装（需要时再开）。
    // 2026-12-08 21:2x：0x9B6BD0 是内点（1.2 SWF callnative 起点 = 0x9BC860），hAvm2 之前根本没装
    // → g_pickCtx/g_lastAvm2Ctx 永远空 → `__event_pick_v2__` 报 no ctx。改装 0x9BC860。
    int hAvm2 = install_verified("hAvm2", 0x9BA6B0, (void*)&hook_9b6bd0, (void**)&g_9b6bd0Orig);
    logf("hook hAvm2=%d", hAvm2);
    // 0x9C8A70 hook 撤销（2026-12-08 00:18）：该函数入口未初始化 rbx，依赖调用者寄存器，inline hook 改写导致主菜单崩溃。
    // int hBtnClick = install_verified("hBtnClick", 0x9C6A10, (void*)&hook_9c8a70, (void**)&g_9c8a70Orig);
    int hBtnClick = 0;
    // 2026-12-08 21:2x：0x9B9FF0 不是函数起点（+0xd0 内点，install_verified 拒绝→ hHandler=0）。
    // 起点 = 0x9B9F20（.pdata 0x9B9F20..0x9B9FFD，参数 (rcx=system, rdx=key, r8=args) 与内点同）。
    int hHandler = install_verified("hHandler9b9f20", 0x9B7FD0, (void*)&hook_9b9ff0, (void**)&g_9b9ff0Orig);
    // 2026-12-08：hNodeClick（旧 0x3AA740 lambda）无可靠签名；MapScreen 改由 hook_map_update 缓存 g_mapScreen。
    int hNodeClick = 0; (void)hNodeClick;
    logf("hook ev obs roll=%d apply=%d name=%d avm2=%d handler=%d nodeclick=%d", hEvRoll, hEvApply, hEvName, hAvm2, hHandler, hNodeClick);
    int hLvlUp = install_verified("hLvlUp", RVA_LEVEL_UPDATE, (void*)&hook_level_update, (void**)&g_lvlUpOrig);
    // 2026-12-08 21:2x：观测能力替换界面真实点击链（apply 0x3982A0 的 caller）
    int hLvlApply = install_verified("hLvlApply", 0x3958C0, (void*)&hook_lvl_apply, (void**)&g_lvlApplyOrig);
    logf("hook hLvlApply=%d", hLvlApply);
    int hClassUp = install_verified("hClassUp", RVA_CLASS_UPDATE, (void*)&hook_class_update, (void**)&g_classUpOrig);
    logf("hook scene ticks map=%d level=%d class=%d", hMapUp, hLvlUp, hClassUp);
    // 2026-12-08：抓 caller 的观测钩子（商店购买 0x7B8370 / 升级选卡 0x39BFF0）——参数形状待手动操作校准。
    int hShopTry = install_verified("hShopTry", 0x7B5900, (void*)&hook_shop_try, (void**)&g_shopTryOrig);
    int hLvlupPick = install_verified("hLvlupPick", 0x399790, (void*)&hook_lvlup_pick, (void**)&g_lvlupPickOrig);
    logf("hook shopTry=%d lvlupPick=%d", hShopTry, hLvlupPick);
    int hPre780 = install_verified("hPre780", 0x3A5320, (void*)&hook_pre780, (void**)&g_pre780Orig);
    logf("hook pre780=%d", hPre780);
    // 2026-12-08：主菜单「开始」→ SaveSelection 的参数抓取（点一次「开始」后读日志 menu: 行）
    int hMenuF = install_verified("hMenuFactory", 0x1C7360, (void*)&hook_savesel_factory, (void**)&g_saveSelFactoryOrig);
    int hMenuI = install_verified("hMenuSsInit", 0x1C4930, (void*)&hook_savesel_init, (void**)&g_saveSelInitOrig);
    // 2026-12-08：0x9C8BC0 不是 UI 点击分发，是 WAV 解析（research/menu-button-20260812 §0.1）——不装，日志噪音。
    int hUiClick = 0;
    int hMakeBtn = install_verified("hUiMakeBtn", 0x99B700, (void*)&hook_ui_makebtn, (void**)&g_uiMakeBtnOrig);
    int hGoto = install_verified("hMenuGoto", 0x1C69A0, (void*)&hook_menu_goto, (void**)&g_gotoOrig);
    logf("hook menu factory=%d init=%d uiclick=%d makebtn=%d goto=%d", hMenuF, hMenuI, hUiClick, hMakeBtn, hGoto);
    int hSlotC = install_verified("hSlotConfirm", 0x79A130, (void*)&hook_slot_confirm, (void**)&g_slotConfirmOrig);
    int hSlotT = install_verified("hSlotTrans", 0x1C2EF0, (void*)&hook_slot_trans, (void**)&g_slotTransOrig);
    int hSlotU = install_verified("hSlotUpdate", 0x1C20D0, (void*)&hook_slot_update, (void**)&g_slotUpdateOrig);
    int hInputMgr = install_verified("hInputMgr", 0x296310, (void*)&hook_298dd0, (void**)&g_298dd0Orig);
    // 2026-12-08：hClick870（0x20C870）在 1.2 是每帧调用的高频函数（不是点击入口，日志 0.5s 一条）——不装。
    int hClick870 = 0; (void)hClick870;
    int hClick80 = install_verified("hClick80", 0x99E130, (void*)&hook_9a0080, (void**)&g_9a0080Orig);
    logf("hook slot confirm=%d trans=%d update=%d inputmgr=%d click870=%d click80=%d", hSlotC, hSlotT, hSlotU, hInputMgr, hClick870, hClick80);
    // 2026-12-03：0xF1C80 不能 hook（SEH/inline 栈布局，实测崩溃）——暂时不装。
    // int hOP = hc_install(RVA_SELECTCAT_OPEN, 0, (void*)&hook_open, (void**)&g_openOrig, 100, OWNER);
    // logf("hook Open(1.2) rva=0x%llX ok=%d", (unsigned long long)RVA_SELECTCAT_OPEN, hOP);
    // 0x2E24D0 的签名没验证过（参数个数是猜的），hook 它可能破坏栈——先不装。
    // V1 边界：启动先记一次 rogue 全局状态基线（g_rsTick=29 让下一次轮询立即执行）
    g_rsTick = 29;
    __try { poll_rogue_state(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    CreateThread(nullptr, 0, collar_worker, nullptr, 0, nullptr);  // 项圈扫描放后台线程
    CreateThread(nullptr, 0, shop_worker, nullptr, 0, nullptr);    // 2026-12-08：Shop 实例后台扫描（避免卡游戏帧）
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
