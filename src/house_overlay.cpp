// house_overlay.cpp — P4a: ImGui overlay.
//
// 挂点：exe 导入表里的 Gdi32!SwapBuffers IAT 条目（1.2 build 27109250 已确认导入）。
// 游戏每帧 ExchangeBuffers 前经过我们：初始化 ImGui（首次）、画面板、恢复 GL 状态、再调原函数。
//
// 设计要点（见 features/house/DESIGN.md §2）：
// - ImGui 只在首次 SwapBuffers 初始化（GL context 当前、窗口已存在）；用 SwapBuffers 的 HDC 反查 HWND。
// - 画之前 glBindFramebuffer(0) + 清 GL_PIXEL_UNPACK_BUFFER；画后恢复 viewport/FBO/PBO。
// - WndProc subclass：WantCapture 时鼠标事件扣下（move 改送窗外坐标，模拟 CombatRoster 的做法）。
// - 任何异常 → 本次会话关掉 overlay，游戏继续。
// - F8 开关面板。

#include "house_overlay.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <cstdarg>
#include <unordered_map>
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_opengl3.h"
#include "house_view.h"
#include "house_filter.h"
#include "house_sets.h"
#include "ability_catalog.h"
#include "overlay_state.h"   // 2026-12-04：共享状态（UiCond/MiscEntry/PanelState/SortKey + 设置)
#include "mod_path.h"

extern void logf(const char* fmt, ...);

// --- i18n（2026-12-05）：run/i18n/en.json，key = 源码中文原文 ---
int  g_lang = 0;   // 0=中文（原文） 1=English
static std::vector<std::pair<std::string, std::string>> g_i18n;

static std::string i18n_dir() {
    char exe[MAX_PATH] = {0};
    HMODULE hSelf = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&i18n_dir, &hSelf);
    GetModuleFileNameA(hSelf, exe, MAX_PATH);
    std::string s = exe;
    size_t p = s.find_last_of("\\/");
    if (p != std::string::npos) s = s.substr(0, p);
    std::string c0 = s + "\\run\\i18n\\";
    std::string c1 = s + "\\..\\run\\i18n\\";
    if (GetFileAttributesA((c0 + "en.json").c_str()) != INVALID_FILE_ATTRIBUTES) return c0;
    if (GetFileAttributesA((c1 + "en.json").c_str()) != INVALID_FILE_ATTRIBUTES) return c1;
    return c0;
}

static void i18n_load_impl(int lang) {
    g_lang = lang;
    g_i18n.clear();
    if (lang == 0) return;
    std::string path = i18n_dir() + "en.json";
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) { logf("i18n: open failed %s", path.c_str()); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return; }
    std::string buf((size_t)n, '\0');
    fread(&buf[0], 1, (size_t)n, f);
    fclose(f);
    JVal root;
    char err[128] = {0};
    if (!json_parse(buf.c_str(), root, err, sizeof(err))) { logf("i18n: json error %s", err); return; }
    for (auto& kv : root.o) if (kv.second.t == JVal::STR) g_i18n.emplace_back(kv.first, kv.second.s);
    logf("i18n: loaded %d entries lang=%d", (int)g_i18n.size(), lang);
}

void i18n_load(int lang) { i18n_load_impl(lang); }

const char* T(const char* zh) {
    if (g_lang == 0 || !zh) return zh;
    for (auto& kv : g_i18n) if (kv.first == zh) return kv.second.c_str();
    return zh;
}

// --- 内容本地化（2026-12-05）：技能/被动/疾病/变异的名字与描述走 catalog 的 en 字段，按 g_lang 选 ---
static const char* cname(const CatalogItem* it) { return (g_lang && it->en[0]) ? it->en : it->zh; }
static const char* cname_id(const char* id) {
    const CatalogItem* it = catalog_find(id);
    return it ? cname(it) : id;
}
static const char* cdesc(const CatalogItem* it) { return (g_lang && it->en_desc[0]) ? it->en_desc : it->desc; }
static const char* cdesc2(const CatalogItem* it) { return (g_lang && it->en_desc2[0]) ? it->en_desc2 : it->desc2; }
static const char* cclass(int c) {
    const char* en = catalog_class_en(c);
    return (g_lang && en[0]) ? en : catalog_class_zh(c);
}
extern int current_drawer_key();   // probe.cpp：当前抽屉打开的猫 key（0 = 无）

// imgui_impl_win32.h 把 WndProcHandler 的声明放在 #if 0 里，要求使用方自己在 .cpp 里前置声明。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// --- GL 常量（只用到少数几个，不引 GL 头）------------------------------------
static const unsigned GL_VIEWPORT_BINDING            = 0x0BA2; // GL_VIEWPORT
static const unsigned GL_FRAMEBUFFER                  = 0x8D40;
static const unsigned GL_FRAMEBUFFER_BINDING          = 0x8CA6;
static const unsigned GL_PIXEL_UNPACK_BUFFER          = 0x88EC;
static const unsigned GL_PIXEL_UNPACK_BUFFER_BINDING  = 0x88EF;

typedef BOOL (WINAPI *fn_swap)(HDC);
typedef void (APIENTRY *fn_gl_getint)(unsigned, int*);
typedef void (APIENTRY *fn_gl_bind)(unsigned, unsigned);
typedef void (APIENTRY *fn_gl_viewport)(int, int, int, int);

static void*         g_orig_swap = nullptr;
static HWND          g_hwnd = nullptr;
static WNDPROC       g_old_wndproc = nullptr;
static bool          g_imgui_ready = false;
static bool          g_visible = true;
static bool          g_failed = false;
static bool          g_iat_hooked = false;
static bool          g_moveMode = false;   // 移动模式（WndProc 也要用，前置声明）
static DWORD64       g_moveModeStart = 0;  // 移动模式开启时间（WndProc 超时保险）
static volatile bool g_panelShown = false; // 面板当前是否真的在显示（主菜单/无数据时 false，WndProc 不吞鼠标）
static LONG          g_frames = 0;
static int           g_init_tries = 0;

static fn_gl_getint  p_glGetIntegerv = nullptr;
static fn_gl_bind    p_glBindFramebuffer = nullptr;
static fn_gl_bind    p_glBindBuffer = nullptr;
static fn_gl_viewport p_glViewport = nullptr;

// --- IAT 查找 -----------------------------------------------------------------
static void** find_iat_slot(HMODULE mod, const char* dll_name, const char* fn_name) {
    if (!mod) return nullptr;
    auto base = (BYTE*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    auto imp_dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imp_dir->VirtualAddress) return nullptr;
    auto desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + imp_dir->VirtualAddress);
    for (; desc->Name; desc++) {
        const char* dll = (const char*)(base + desc->Name);
        if (_stricmp(dll, dll_name) != 0) continue;
        auto oft = (IMAGE_THUNK_DATA*)(base + desc->OriginalFirstThunk);
        auto iat = (IMAGE_THUNK_DATA*)(base + desc->FirstThunk);
        if (!desc->OriginalFirstThunk) continue;
        for (; oft->u1.AddressOfData; oft++, iat++) {
            if (oft->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
            if (!strcmp((const char*)ibn->Name, fn_name)) return (void**)&iat->u1.Function;
        }
    }
    return nullptr;
}

// --- WndProc subclass ---------------------------------------------------------
static LRESULT CALLBACK wndproc_hook(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    // overlay 崩溃后必须完全透传：否则 g_moveMode/ImGui 卡住时的吞消息会让游戏鼠标永久失效。
    if (g_failed) return CallWindowProcW(g_old_wndproc, h, msg, wp, lp);
    if (g_imgui_ready) {
        // 先让 ImGui 记录输入（不依赖它的返回值，统一由 WantCapture 判定）。
        ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp);
        // 移动模式：右键取消 / 超时自动取消（不依赖渲染循环，防卡死吞鼠标）。
        if (g_moveMode) {
            if (GetTickCount64() - g_moveModeStart > 15000) {
                g_moveMode = false;
            } else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
                g_moveMode = false;
                return 0;
            } else if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
                return 0;
            }
        }
        if (g_visible && g_panelShown) {
            ImGuiIO& io = ImGui::GetIO();
            const bool mouse_event = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_MOUSELEAVE;
            if (mouse_event && io.WantCaptureMouse) {
                if (msg == WM_MOUSEMOVE) {
                    // 2026-12-13：不再把坐标改写成 -32000 发给游戏——游戏 1.2 的 House::update
                    // 在异常鼠标坐标下会在 string 拷贝处崩（社区反馈「点面板/移动时闪退」）。
                    // 直接吞掉；SDL 的指针缓存由下一帧真实 move 修正。
                    return 0;
                }
                return 0;   // 按钮/滚轮/双击：不给游戏
            }
            const bool key_event = (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR ||
                                    msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP);
            if (key_event && io.WantCaptureKeyboard) return 0;
            if (msg == WM_SETCURSOR && io.WantCaptureMouse) return TRUE;
        }
    }
    return CallWindowProcW(g_old_wndproc, h, msg, wp, lp);
}

static bool install_wndproc() {
    if (g_old_wndproc) return true;
    if (!g_hwnd || !IsWindow(g_hwnd)) return false;
    g_old_wndproc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)wndproc_hook);
    logf("overlay: wndproc installed hwnd=%p old=%p", g_hwnd, g_old_wndproc);
    return g_old_wndproc != nullptr;
}

// --- 字体/UI 缩放（2026-12-08，带鱼要求：设置里选字体大小，UI 同步缩放） ----------
static ImGuiStyle g_baseStyle;   // 基准 style（未缩放）
static const char* kFontCandidates[] = {
    "C:\\Windows\\Fonts\\msyh.ttc",   // 微软雅黑（中文语言包）
    "C:\\Windows\\Fonts\\msyhbd.ttc",
    "C:\\Windows\\Fonts\\simsun.ttc", // 宋体
    "C:\\Windows\\Fonts\\simhei.ttf", // 黑体（旧/精简映像）
};
// 按缩放重建字体图集（当前 imgui 支持动态图集：Fonts->Build() 后 backend 自动换纹理）。
static void load_fonts(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    const float size = 17.0f * scale;
    for (const char* fp : kFontCandidates) {
        if (GetFileAttributesA(fp) == INVALID_FILE_ATTRIBUTES) continue;
        ImFont* f = io.Fonts->AddFontFromFileTTF(fp, size, nullptr, io.Fonts->GetGlyphRangesChineseFull());
        if (f) { logf("overlay: font %s loaded (%.0fpx)", fp, size); return; }
    }
    io.Fonts->AddFontDefault();
    logf("overlay: no CJK font found (tried msyh/simsun/simhei), fallback default");
}
// 应用字体/UI 缩放：重建字体 + style.ScaleAllSizes + 面板窗口尺寸按比例。
void apply_ui_scale(float s) {
    if (s < 0.75f) s = 0.75f;
    if (s > 2.0f) s = 2.0f;
    if (fabsf(s - g_uiScale) < 0.001f) return;
    const float ratio = s / g_uiScale;
    g_uiScale = s;
    load_fonts(g_uiScale);
    ImGui::GetIO().Fonts->Build();
    ImGuiStyle st = g_baseStyle;
    st.ScaleAllSizes(g_uiScale);
    ImGui::GetStyle() = st;
    g_panel.expandedSize.x *= ratio;
    g_panel.expandedSize.y *= ratio;
    g_leftWidth *= ratio;
    logf("overlay: ui scale %.2f (font %.0fpx)", s, 17.0f * s);
}

// --- ImGui 初始化 -------------------------------------------------------------
static bool init_imgui() {
    if (g_imgui_ready) return true;
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (gl) {
        p_glGetIntegerv = (fn_gl_getint)GetProcAddress(gl, "glGetIntegerv");
        p_glViewport = (fn_gl_viewport)GetProcAddress(gl, "glViewport");
        auto wglGetProcAddress = (PROC (WINAPI*)(LPCSTR))GetProcAddress(gl, "wglGetProcAddress");
        if (wglGetProcAddress) {
            p_glBindFramebuffer = (fn_gl_bind)wglGetProcAddress("glBindFramebuffer");
            p_glBindBuffer = (fn_gl_bind)wglGetProcAddress("glBindBuffer");
        }
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;    // 不写 imgui.ini，面板状态以后自己存
    io.LogFilename = nullptr;
    g_baseStyle = ImGui::GetStyle();   // 基准 style（apply_ui_scale 从这里缩放）

    // 2026-12-08：默认语言跟随系统 UI 语言——中文系统才默认中文；英文/其它系统默认 English，
    // 避免「英文 Windows 没有中文字体 → 中文界面全豆腐块、还找不到设置」。
    g_lang = (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE) ? 0 : 1;
    if (g_lang) i18n_load(1);

    // 2026-12-08：字体候选链 + 缩放（apply_ui_scale 重建时复用同一函数）。
    load_fonts(g_uiScale);

    if (!ImGui_ImplWin32_Init(g_hwnd)) { logf("overlay: ImGui_ImplWin32_Init failed"); return false; }
    if (!ImGui_ImplOpenGL3_Init("#version 150")) { logf("overlay: ImGui_ImplOpenGL3_Init failed"); return false; }
    install_wndproc();
    g_imgui_ready = true;
    logf("overlay: imgui ready hwnd=%p gl_bindfb=%p", g_hwnd, (void*)p_glBindFramebuffer);
    // 2026-12-13：不再在 init 时隐藏系统光标——旧行为压到底且从不恢复，社区反馈「吞游戏内光标」。
    // 现在由 render_frame 按「面板是否捕获鼠标」切换（set_sys_cursor_hidden）。
    return true;
}

// 竖向双柄滑条（结果表右侧批量选择；上端 = 小值）。
static bool dual_slider_v(const char* id, float* lo, float* hi, float vmin, float vmax, float height) {
    ImGui::PushID(id);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float w = 64.0f * g_uiScale;
    ImGui::InvisibleButton("##dsv", ImVec2(w, height));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    bool changed = false;
    // 2026-12-04：按下时锁定被拖的把手，拖动中不再按距离猜（旧算法在 lo≈hi 时抖动）；
    // 穿过另一个把手时交换身份，区间平滑翻转成 [v, 原另一端]。
    static int grab = -1;   // 0=lo 1=hi
    if (ImGui::IsItemActivated()) {
        float t = (ImGui::GetIO().MousePos.y - pos.y) / height;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float v = vmin + t * (vmax - vmin);
        float dl = fabsf(v - *lo), dh = fabsf(v - *hi);
        grab = (dl <= dh) ? 0 : 1;
    }
    if (ImGui::IsItemActive() && vmax > vmin) {
        float t = (ImGui::GetIO().MousePos.y - pos.y) / height;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float v = vmin + t * (vmax - vmin);
        if (grab == 0) {
            if (v > *hi) { *lo = *hi + 1; grab = 1; *hi = v; }   // 越过上端：新区间从原 hi 后一个开始（1-5 → 6-v）
            else *lo = v;
        } else {
            if (v < *lo) { *hi = *lo - 1; grab = 0; *lo = v; }   // 越过下端：[v, 原 lo-1]
            else *hi = v;
        }
        changed = true;
    }
    if (ImGui::IsItemDeactivated()) grab = -1;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = pos.x + w * 0.5f;
    dl->AddRectFilled(ImVec2(x - 6, pos.y), ImVec2(x + 6, pos.y + height), IM_COL32(70, 70, 70, 255));
    float yl = pos.y + (*lo - vmin) / (vmax - vmin) * height;
    float yh = pos.y + (*hi - vmin) / (vmax - vmin) * height;
    dl->AddRectFilled(ImVec2(x - 6, yl), ImVec2(x + 6, yh), IM_COL32(70, 130, 220, 255));
    dl->AddCircleFilled(ImVec2(x, yl), 16.0f, IM_COL32(210, 210, 255, 255));
    dl->AddCircleFilled(ImVec2(x, yh), 16.0f, IM_COL32(210, 210, 255, 255));
    ImGui::PopID();
    return changed;
}

// --- 面板 ---------------------------------------------------------------------
static const char* age_stage_name(int s) {
    return s == 0 ? T("幼") : s == 1 ? T("成") : s == 2 ? T("老") : "?";
}

// --- P4d：条件栏 + 结果表 -----------------------------------------------------
static const char* kFieldNames[21] = {"力量","敏捷","体质","智力","速度","魅力","幸运","属性总和",
                                      "性欲","性向","攻击性","近亲","年龄阶段",
                                      "力量","敏捷","体质","智力","速度","魅力","幸运","属性总和"};
static const char* kFieldKeys[21]  = {"live.str","live.dex","live.con","live.int","live.spd","live.cha",
                                      "live.lck","live.all","libido","sexuality","aggression","coi","age_stage",
                                      "raw.str","raw.dex","raw.con","raw.int","raw.spd","raw.cha","raw.lck","raw.all"};

// 2026-12-04：UiCond / MiscEntry / PanelState / SortKey 定义在 overlay_state.h。

std::vector<UiCond> g_uiConds;
std::vector<std::string> g_rooms;
std::vector<std::string> g_passives;
std::vector<std::string> g_muts;
std::vector<std::string> g_actives;
std::vector<std::string> g_disorders;

// 2026-12-04：面板设置（全局，设置窗口里改；后续新设置项都加在这里）。
float g_panelAlpha = 1.0f;   // 面板不透明度
float g_uiScale = 1.0f;      // 字体/UI 缩放（2026-12-08，设置窗口改；1.0 = 17px 基准）
float g_leftWidth = 470.0f;  // 左栏（条件面板）宽度，可拖分界线调整（2026-12-08）
// 2026-12-08：字体重建必须在帧边界做——在 draw 中途 Clear/Build 会崩（0xC0000005，overlay disabled）。
static volatile LONG g_pendingScaleSet = 0;
static float g_pendingScale = 1.0f;
void request_ui_scale(float s) { g_pendingScale = s; InterlockedExchange(&g_pendingScaleSet, 1); }
bool  g_settingsOpen = false;
int   g_cursorMode = 1;      // 0=始终游戏光标；1=面板内软件光标（默认）
// 2026-12-13：系统光标可见性状态。旧代码 init 时 while(ShowCursor(FALSE)) 一压到底、从不恢复，
// 社区反馈「用 mod 登录后吞游戏内光标」。现在只在面板捕获鼠标（且软件光标开启）时隐藏，其余恢复。
static bool g_sysCursorHidden = false;
static void set_sys_cursor_hidden(bool want) {
    if (want == g_sysCursorHidden) return;
    if (want) { while (ShowCursor(FALSE) >= 0) {} }
    else      { while (ShowCursor(TRUE) <= 0) {} }
    g_sysCursorHidden = want;
    logf("overlay: sys cursor hidden=%d", (int)want);
}

// 杂项：固定存在的一组条件（活/死、性欲、近亲、攻击性、生长期、房间、年龄、性向）。
MiscEntry g_misc[8] = {
    {0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1, {0, 0, 0}, {false, false, false}, "", false, 80.0f},   // 存活：正常 + 排除死猫
    {1, 2, 0.0f, 1.0f, 0.0f, 1.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},    // 性欲：默认忽略（权重 0..1）
    {2, 2, 0.0f, 1.0f, 0.0f, 1.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},    // 近亲：默认忽略（权重 0..1）
    {3, 2, 0.0f, 1.0f, 0.0f, 1.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},    // 攻击性：默认忽略（权重 0..1）
    {4, 2, 0.0f, 0.0f, 0.0f, 0.0f, 0, {0, 0, 0}, {true, true, true}, "", true, 80.0f},       // 生长期：默认忽略
    {5, 2, 0.0f, 0.0f, 0.0f, 0.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},    // 房间：默认忽略
    {6, 2, 0.0f, 80.0f, 0.0f, 0.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},   // 年龄：默认忽略
    {7, 2, 0.0f, 1.0f, 0.0f, 1.0f, 0, {0, 0, 0}, {false, false, false}, "", true, 80.0f},    // 性向：默认忽略（筛选 0..1，权重 0..1）
};

static FilterResult g_fr[HOUSE_VIEW_MAX];

// 2026-12-04（带鱼）：排序 = 多键列表，点击表头切换。默认「分数降 → 年龄升 → 姓名升」；
// 点击某列 → 它成为第一键（首次降序，再点切升序），其它键保持原顺序顺延。
// （SortField/SortKey 定义在 overlay_state.h）
std::vector<SortKey> g_sortKeys = {{SF_SCORE, true}, {SF_AGE, false}, {SF_NAME, false}};

static int fr_cmp_field(const FilterResult& a, const FilterResult& b, int field) {
    switch (field) {
    case SF_SCORE: return (a.score < b.score) ? -1 : (a.score > b.score) ? 1 : 0;
    case SF_NAME: return strcmp(a.name, b.name);
    case SF_ROOM: return strcmp(a.room, b.room);
    case SF_AGE: return a.age_stage - b.age_stage;
    case SF_AGEDAYS: return a.age_days - b.age_days;
    case SF_LIBIDO: return (a.libido < b.libido) ? -1 : (a.libido > b.libido) ? 1 : 0;
    case SF_SEXUALITY: return (a.sexuality < b.sexuality) ? -1 : (a.sexuality > b.sexuality) ? 1 : 0;
    case SF_AGGR: return (a.aggression < b.aggression) ? -1 : (a.aggression > b.aggression) ? 1 : 0;
    case SF_COI: return (a.coi < b.coi) ? -1 : (a.coi > b.coi) ? 1 : 0;
    case SF_ALIVE: return (int)a.alive - (int)b.alive;
    }
    return 0;
}

static bool fr_less(const FilterResult& a, const FilterResult& b) {
    for (auto& k : g_sortKeys) {
        int c = fr_cmp_field(a, b, k.field);
        if (c) return k.desc ? (c > 0) : (c < 0);
    }
    return false;
}

// 表头点击：把 field 提为第一键；已是第一键则翻转升降。
static void sort_click(int field) {
    for (size_t i = 0; i < g_sortKeys.size(); i++) {
        if (g_sortKeys[i].field == field) {
            if (i == 0) { g_sortKeys[0].desc = !g_sortKeys[0].desc; }
            else {
                SortKey k = g_sortKeys[i];
                g_sortKeys.erase(g_sortKeys.begin() + i);
                g_sortKeys.insert(g_sortKeys.begin(), k);
            }
            return;
        }
    }
    g_sortKeys.insert(g_sortKeys.begin(), SortKey{field, true});
}

// 2026-12-04：面板状态（PanelState 定义在 overlay_state.h）——折叠/尺寸/排序/隐藏 0 分等从这里读写。
PanelState g_panel;

static int  g_frn = 0;
static bool g_usedScore = false;
static int  g_selectedKey = -1;
static float g_selLo = 0.0f, g_selHi = 0.0f;   // 批量选择：滑块范围
// 2026-12-04：手动选择层（与滑块互补）；滑块一动就清空，覆盖手动选择
static std::unordered_map<int, bool> g_manualSel;    // 在滑块范围外、手动选中的 key
static std::unordered_map<int, bool> g_manualUnsel;  // 在滑块范围内、手动取消的 key
static float g_prevSelLo = -1, g_prevSelHi = -1;
static bool g_rowDrag = false;
static int  g_rowDragStart = -1;
static float g_rowDragStartY = 0;
static bool g_rowDragVal = false;

static bool row_selected(int i) {
    if (i < 0 || i >= g_frn) return false;
    const FilterResult& fr = g_fr[i];
    bool inRange = (i >= (int)g_selLo && i <= (int)g_selHi);
    return inRange ? (g_manualUnsel.count(fr.key) == 0) : (g_manualSel.count(fr.key) > 0);
}

static void row_set_selected(int i, bool want) {
    if (i < 0 || i >= g_frn) return;
    int key = g_fr[i].key;
    bool inRange = (i >= (int)g_selLo && i <= (int)g_selHi);
    if (want) {
        if (inRange) g_manualUnsel.erase(key);
        else g_manualSel[key] = true;
    } else {
        if (inRange) g_manualUnsel[key] = true;
        else g_manualSel.erase(key);
    }
}
static ImVec2 g_moveBtnPos = ImVec2(0, 0);
static bool   g_moveWasDown = false;   // 全局左键上一帧状态
static bool   g_moveWasRDown = false;
static void*  g_moveHoverCache = nullptr;   // 移动模式最近一次有效悬停房间（点击瞬间 0x88 可能被清 0）
static DWORD  g_moveHoverTick = 0;

// 房间屏幕矩形（客户区坐标；2026-12-03 从家园截图估算，待校准）。
struct RoomRect { const char* name; float x0, y0, x1, y1; };
static RoomRect g_roomRects[6] = {
    {"Attic",        368, 48, 2000, 176},
    {"Floor2_Large", 368, 184, 1184, 432},
    {"Floor2_Small", 1200, 184, 2000, 432},
    {"Floor1_Large", 368, 432, 1184, 896},
    {"Floor1_Small", 1200, 432, 2000, 896},
    {"",              0, 0, 0, 0},   // 外界：暂不支持
};
static int detect_room_at(float sx, float sy) {
    for (int i = 0; i < 5; i++) {
        RoomRect& r = g_roomRects[i];
        if (sx >= r.x0 && sx <= r.x1 && sy >= r.y0 && sy <= r.y1) return i;
    }
    return -1;
}
// 2026-12-13：g_roomRects 是 12-03 客户区约 2000x896 下估的；按当前客户区缩放后再判定。
static int detect_room_at_scaled(float sx, float sy) {
    RECT rc{};
    if (!g_hwnd || !GetClientRect(g_hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return detect_room_at(sx, sy);
    float sw = (float)rc.right / 2000.0f;
    float sh = (float)rc.bottom / 896.0f;
    for (int i = 0; i < 5; i++) {
        RoomRect& r = g_roomRects[i];
        if (sx >= r.x0 * sw && sx <= r.x1 * sw && sy >= r.y0 * sh && sy <= r.y1 * sh) return i;
    }
    return -1;
}

static const char* state_name(int s) {
    switch (s) { case 0: return T("正常"); case 1: return T("隐藏"); case 2: return T("忽略"); default: return T("排除"); }
}
static ImU32 state_color(int s) {
    switch (s) {
    case 0: return IM_COL32(120, 220, 120, 255);
    case 1: return IM_COL32(150, 150, 150, 255);
    case 2: return IM_COL32(120, 160, 255, 255);
    default: return IM_COL32(255, 100, 100, 255);
    }
}

static void collect_rooms(const HouseViewRow* rows, int count) {
    g_rooms.clear();
    for (int i = 0; i < count; i++) {
        if (!rows[i].room[0]) continue;
        bool found = false;
        for (auto& r : g_rooms) if (r == rows[i].room) { found = true; break; }
        if (!found) g_rooms.emplace_back(rows[i].room);
    }
}

// 被动/变异的候选集合：从当前数据里出现过名字的收集（技能/疾病未接数据）。
static void collect_enums(const HouseViewRow* rows, int count) {
    g_passives.clear();
    g_muts.clear();
    auto add = [](std::vector<std::string>& v, const char* s) {
        if (!s || !s[0]) return;
        for (auto& x : v) if (x == s) return;
        v.emplace_back(s);
    };
    for (int i = 0; i < count; i++) {
        add(g_passives, rows[i].pas[0]); add(g_passives, rows[i].pas[1]);
        for (int k = 0; k < 14; k++) add(g_muts, rows[i].mut_id[k]);
        add(g_muts, rows[i].mut_tex_id);
        for (int k = 0; k < 10; k++) add(g_actives, rows[i].act[k]);
        for (int k = 0; k < 2; k++) add(g_disorders, rows[i].dis[k]);
    }
    std::sort(g_passives.begin(), g_passives.end());
    std::sort(g_muts.begin(), g_muts.end());
    std::sort(g_actives.begin(), g_actives.end());
    std::sort(g_disorders.begin(), g_disorders.end());
}

static void add_misc_conds(std::vector<FilterCond>& conds) {
    for (auto& m : g_misc) {
        if (m.state == 2) continue;   // 忽略：完全不参与（隐藏 = 参与计算，只是不在结果表展示列）
        if (m.kind == 0) {            // 活/死
            if (m.state != 0) continue;
            if (m.aliveMode == 1) {
                FilterCond c; c.kind = "range"; c.field = "alive"; c.lo = 0; c.hi = 0; c.exclude = true;
                conds.push_back(c);
            } else if (m.aliveMode == 2) {
                FilterCond c; c.kind = "range"; c.field = "alive"; c.lo = 0; c.hi = 0; c.only = true;
                conds.push_back(c);
            }
        } else if (m.kind >= 1 && m.kind <= 3) {   // 性欲 / 近亲 / 攻击性（连续）
            const char* key = m.kind == 1 ? "libido" : m.kind == 2 ? "coi" : "aggression";
            FilterCond c; c.kind = "range"; c.field = key; c.lo = m.lo; c.hi = m.hi;
            c.w_lo = m.w_lo; c.w_hi = m.w_hi; c.weight = m.w_lo;
            c.exclude = (m.state == 3);
            conds.push_back(c);
        } else if (m.kind == 4) {   // 生长期（离散，每阶段一个权重）
            for (int i = 0; i < 3; i++) {
                if (!m.stage[i]) continue;
                FilterCond c; c.kind = "range"; c.field = "age_stage";
                c.lo = (double)i; c.hi = (double)i;
                c.w_lo = c.w_hi = c.weight = m.stage_w[i];
                c.exclude = (m.state == 3);
                conds.push_back(c);
            }
        } else if (m.kind == 5) {   // 房间（筛选：只保留该房间）
            if (m.roomValue.empty()) continue;   // 未选房间 → 不生效
            FilterCond c; c.kind = "enum"; c.field = "room";
            c.values.push_back(m.roomValue);
            c.weight = m.w_lo; c.only = true;
            c.exclude = (m.state == 3);
            conds.push_back(c);
        } else if (m.kind == 6) {   // 连续年龄（天）
            FilterCond c; c.kind = "range"; c.field = "age_days"; c.lo = m.lo; c.hi = m.hi;
            c.w_lo = m.w_lo; c.w_hi = m.w_hi; c.weight = m.w_lo;
            c.exclude = (m.state == 3);
            conds.push_back(c);
        } else if (m.kind == 7) {   // 性向（连续值 0..1：直≈0，双≈0.5，同≈1）
            FilterCond c; c.kind = "range"; c.field = "sexuality"; c.lo = m.lo; c.hi = m.hi;
            c.w_lo = m.w_lo; c.w_hi = m.w_hi; c.weight = m.w_lo;
            c.exclude = (m.state == 3);
            conds.push_back(c);
        }
    }
}

// 2026-12-04：集合成员可能是旧 id（无类型前缀）——按 id 直查失败时再试 act:/pas:/dis: 前缀。
static const CatalogItem* find_by_any(const char* id) {
    if (!id || !id[0]) return nullptr;
    const CatalogItem* it = catalog_find(id);
    if (it) return it;
    char buf[96];
    static const char* kPre[3] = {"act:", "pas:", "dis:"};
    for (int k = 0; k < 3; k++) {
        snprintf(buf, sizeof(buf), "%s%s", kPre[k], id);
        it = catalog_find(buf);
        if (it) return it;
    }
    return nullptr;
}

static void compute_filter(const HouseViewRow* rows, int count) {
    std::vector<FilterCond> conds;
    conds.reserve(g_uiConds.size() + 5);
    add_misc_conds(conds);                 // 杂项：固定的一组条件（置顶）
    for (auto& u : g_uiConds) {
        FilterCond c;
        if (u.enumKind == 7) {                      // 命名集合：动态取成员
            const AbilitySet* s = sets_find(u.setId.c_str());
            if (!s) continue;
            if (s->kind == "mixed") {               // 混合集合：按 kind 拆成多组
                static const char* kField[4] = {"act", "pas", "dis", "mut"};
                std::vector<std::string> mem[4];
                std::vector<double> wt[4];
                for (int k = 0; k < (int)s->members.size(); k++) {
                    const CatalogItem* it = find_by_any(s->members[k].c_str());
                    if (!it) continue;
                    int ki = !strcmp(it->kind, "act") ? 0 : !strcmp(it->kind, "pas") ? 1
                           : !strcmp(it->kind, "dis") ? 2 : 3;
                    mem[ki].push_back(s->members[k]);
                    wt[ki].push_back(k < (int)u.picks_w.size() ? u.picks_w[k] : 0.0);
                }
                for (int ki = 0; ki < 4; ki++) {
                    if (mem[ki].empty()) continue;
                    FilterCond fc;
                    fc.kind = "group";
                    fc.field = kField[ki];
                    fc.members = mem[ki];
                    fc.member_weights = wt[ki];
                    fc.hidden = (u.state == 1);
                    fc.ignore = (u.state == 2);
                    fc.exclude = (u.state == 3);
                    conds.push_back(fc);
                }
            } else {
                c.kind = "group";
                c.field = s->kind;
                c.members = s->members;
                c.member_weights.assign(u.picks_w.begin(), u.picks_w.end());
                c.hidden = (u.state == 1);
                c.ignore = (u.state == 2);
                c.exclude = (u.state == 3);
                conds.push_back(c);
            }
            continue;
        }
        if (u.enumKind == 4) {                      // 集合：逐项权重
            // 2026-12-04 修：按成员实际类型**拆成多个 group**（之前只按多数类型定一个 field——
            // 主动+被动放进同一个集合时，被动成员永远不匹配，分数少一两项）。
            static const char* kF[4] = {"act", "pas", "dis", "mut"};
            std::vector<std::string> mem[4];
            std::vector<double> wt[4];
            int cnt[4] = {0, 0, 0, 0};
            for (int k = 0; k < (int)u.picks.size(); k++) {
                const CatalogItem* it = find_by_any(u.picks[k].c_str());
                if (!it) continue;
                int ki = !strcmp(it->kind, "act") ? 0 : !strcmp(it->kind, "pas") ? 1
                       : !strcmp(it->kind, "dis") ? 2 : 3;
                mem[ki].push_back(u.picks[k]);
                wt[ki].push_back(k < (int)u.picks_w.size() ? u.picks_w[k] : 0.0);
                cnt[ki]++;
            }
            int groups = 0;
            for (int ki = 0; ki < 4; ki++) if (!mem[ki].empty()) groups++;
            if (groups == 0) continue;   // 成员全查不到（catalog 未加载/数据缺失）
            for (int ki = 0; ki < 4; ki++) {
                if (mem[ki].empty()) continue;
                FilterCond fc;
                fc.kind = "group";
                fc.field = kF[ki];
                fc.members = mem[ki];
                fc.member_weights = wt[ki];
                fc.hidden = (u.state == 1);
                fc.ignore = (u.state == 2);
                fc.exclude = (u.state == 3);
                conds.push_back(fc);
            }
            continue;
        }
        if (u.enumKind != 0) {                      // 房间 / 被动 / 变异 / 主动技能 / 疾病：只保留命中
            c.kind = "enum";
            c.field = u.enumKind == 1 ? "room" : u.enumKind == 2 ? "pas" : u.enumKind == 3 ? "mut"
                    : u.enumKind == 5 ? "act" : "dis";
            if (u.enumKind == 1) c.values.push_back(u.roomValue);
            else c.values = u.picks;
            c.weight = u.w_lo;
            c.only = true;
            c.hidden = (u.state == 1);
            c.ignore = (u.state == 2);
            c.exclude = (u.state == 3);
            conds.push_back(c);
            continue;
        }
        c.kind = "range";
        c.field = kFieldKeys[u.field];
        c.lo = u.lo; c.hi = u.hi;
        c.w_lo = u.w_lo; c.w_hi = u.w_hi; c.weight = u.w_lo;
        c.hidden = (u.state == 1);
        c.ignore = (u.state == 2);
        c.exclude = (u.state == 3);
        conds.push_back(c);
    }
    int outn = house_filter_compute(rows, count, conds.empty() ? nullptr : conds.data(),
                                    (int)conds.size(), g_fr, HOUSE_VIEW_MAX, &g_usedScore);
    if (g_panel.hideZero) {                 // 分数恰为 0 的猫不显示、不参与批量选择/移动
        int w = 0;
        for (int i = 0; i < outn; i++) if (g_fr[i].score != 0.0) g_fr[w++] = g_fr[i];
        outn = w;
    }
    g_frn = outn;
    // 诊断：每 2 秒打一次条件摘要（P4e 调 bug 用；稳定后可删）
    static int dbg = 0;
    if ((++dbg % 120) == 0) {
        logf("filter: rows=%d conds=%d out=%d", count, (int)conds.size(), g_frn);
        for (int i = 0; i < (int)conds.size(); i++) {
            const FilterCond& c = conds[i];
            logf("filter[%d]: kind=%s field=%s lo=%.2f hi=%.2f w=%.1f/%.1f only=%d excl=%d hid=%d ign=%d",
                 i, c.kind.c_str(), c.field.c_str(), c.lo, c.hi, c.w_lo, c.w_hi,
                 (int)c.only, (int)c.exclude, (int)c.hidden, (int)c.ignore);
        }
    }
}

static void tri_combo(const char* id, int* state) {
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(80 * g_uiScale);
    const char* opts[] = {"正常", "隐藏", "忽略", "排除"};
    const char* optsT[] = {T(opts[0]), T(opts[1]), T(opts[2]), T(opts[3])};
    ImGui::Combo("##st", state, optsT, 4);
    ImGui::PopID();
}

static void draw_dashed_line(ImVec2 a, ImVec2 b, ImU32 col, float thickness, float dash = 6.0f, bool fg_layer = true) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1.0f) return;
    dx /= len; dy /= len;
    ImDrawList* fg = fg_layer ? ImGui::GetForegroundDrawList() : ImGui::GetWindowDrawList();
    for (float t = 0; t < len; t += dash * 2.0f) {
        float t2 = t + dash < len ? t + dash : len;
        fg->AddLine(ImVec2(a.x + dx * t, a.y + dy * t),
                    ImVec2(a.x + dx * t2, a.y + dy * t2), col, thickness);
    }
}

// 双柄滑条；返回端点屏幕坐标（loPos/hiPos）供画虚线。
// 折叠箭头：自绘三角形（不依赖字体字形）。折叠=▸，展开=▾。
static bool collapse_button(bool collapsed) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##col", ImVec2(14 * g_uiScale, 14 * g_uiScale));
    bool clicked = ImGui::IsItemClicked();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float cx = p.x + 7, cy = p.y + 7;
    ImU32 col = IM_COL32(210, 210, 210, 255);
    if (collapsed)
        dl->AddTriangleFilled(ImVec2(cx - 2, cy - 5), ImVec2(cx - 2, cy + 5), ImVec2(cx + 4, cy), col);
    else
        dl->AddTriangleFilled(ImVec2(cx - 5, cy - 2), ImVec2(cx + 5, cy - 2), ImVec2(cx, cy + 4), col);
    return clicked;
}

static bool dual_slider(const char* id, float* lo, float* hi, float vmin, float vmax, float width,
                        ImVec2* loPos = nullptr, ImVec2* hiPos = nullptr, bool* pActive = nullptr) {
    ImGui::PushID(id);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float h = 36.0f;
    ImGui::InvisibleButton("##ds", ImVec2(width, h));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (pActive) *pActive = ImGui::IsItemActive();
    bool changed = false;
    if (ImGui::IsItemActive()) {
        float t = (ImGui::GetIO().MousePos.x - pos.x) / width;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float v = vmin + t * (vmax - vmin);
        float dl = fabsf(v - *lo), dh = fabsf(v - *hi);
        if (dl < dh) *lo = v; else *hi = v;
        if (*lo > *hi) { float tmp = *lo; *lo = *hi; *hi = tmp; }
        changed = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float y = pos.y + h * 0.5f;
    dl->AddRectFilled(ImVec2(pos.x, y - 3), ImVec2(pos.x + width, y + 3), IM_COL32(70, 70, 70, 255));
    float cl = *lo < vmin ? vmin : (*lo > vmax ? vmax : *lo);
    float ch = *hi < vmin ? vmin : (*hi > vmax ? vmax : *hi);
    float xl = pos.x + (cl - vmin) / (vmax - vmin) * width;
    float xh = pos.x + (ch - vmin) / (vmax - vmin) * width;
    dl->AddRectFilled(ImVec2(xl, y - 3), ImVec2(xh, y + 3), IM_COL32(70, 130, 220, 255));
    dl->AddCircleFilled(ImVec2(xl, y), 12.0f, IM_COL32(210, 210, 255, 255));
    dl->AddCircleFilled(ImVec2(xh, y), 12.0f, IM_COL32(210, 210, 255, 255));
    if (loPos) *loPos = ImVec2(xl, y);
    if (hiPos) *hiPos = ImVec2(xh, y);
    ImGui::PopID();
    return changed;
}

// 2026-12-04：多预设——每个预设一个文件 run/presets/<名字>.json（2026-12-04 mod 化：相对 dll 目录）
static const char* preset_dir() {
    static const char* p = nullptr;
    if (!p) p = mp_dup("run\\presets");
    return p;
}

static void preset_path(const char* name, char* out, size_t cap) {
    char safe[80];
    size_t j = 0;
    for (const char* p = name; *p && j < sizeof(safe) - 1; ++p) {
        char c = *p;
        if (strchr("\\/:*?\"<>|", c)) c = '_';
        safe[j++] = c;
    }
    safe[j] = 0;
    if (!safe[0]) snprintf(safe, sizeof(safe), T("未命名"));
    snprintf(out, cap, "%s\\%s.json", preset_dir(), safe);
}

static void draw_preset_bar() {
    static char s_name[64] = "";
    ImGui::SetNextItemWidth(150 * g_uiScale);
    ImGui::InputText("##pname", s_name, sizeof(s_name));
    ImGui::SameLine();
    if (ImGui::Button(T("保存预设"))) {
        CreateDirectoryA(preset_dir(), nullptr);
        char path[512];
        preset_path(s_name, path, sizeof(path));
        save_presets_to(path);
        logf("presets: saved %s", path);
    }
    ImGui::SameLine();
    if (ImGui::Button(T("读取预设"))) ImGui::OpenPopup("presetload");
    if (ImGui::BeginPopup("presetload")) {
        char pat[512];
        snprintf(pat, sizeof(pat), "%s\\*.json", preset_dir());
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            ImGui::TextDisabled(T("（还没有预设）"));
        } else {
            do {
                if (fd.cFileName[0] == '.') continue;
                std::string nm = fd.cFileName;
                if (nm.size() > 5 && nm.substr(nm.size() - 5) == ".json") nm = nm.substr(0, nm.size() - 5);
                char path[512];
                snprintf(path, sizeof(path), "%s\\%s", preset_dir(), fd.cFileName);
                ImGui::TextUnformatted(nm.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton(T("覆盖"))) { load_presets_from(path, false); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ImGui::SmallButton(T("增量"))) { load_presets_from(path, true); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ImGui::SmallButton(T("删除"))) { DeleteFileA(path); }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        ImGui::EndPopup();
    }
}

// 2026-12-04（带鱼要求）：所有可调数字统一「双击才进入直接输入」。
// 用 DragFloat 实现：单击是拖拽调值、双击进入文本输入（InputFloat 是单击即进入输入，行为不统一）。
static void input_float_dbl(const char* id, float* v, float step = 0.0f, float fast = 0.0f,
                            const char* fmt = "%.2f") {
    (void)fast;
    float spd = (step > 0.0f) ? step : 0.5f;
    ImGui::DragFloat(id, v, spd, 0.0f, 0.0f, fmt);
}

static void draw_misc_section() {
    draw_preset_bar();   // 预设栏（在「杂项」上面）
    if (!ImGui::CollapsingHeader(T("杂项（固定条件）"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    ImGui::Separator();
    ImGui::PushID("misc");
    const char* names[8] = {"存活", "性欲", "近亲度", "攻击性", "生长期", "房间", "年龄", "性向"};
    for (int k = 0; k < 8; k++) {
        MiscEntry& m = g_misc[k];
        ImGui::PushID(k);
        if (collapse_button(m.collapsed)) m.collapsed = !m.collapsed;
        ImGui::SameLine(); tri_combo(names[k], &m.state);
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(state_color(m.state)), "%s", T(names[k]));
        if (!m.collapsed) {
            if (k == 0) {
                ImGui::SetNextItemWidth(150 * g_uiScale);
                const char* opts[] = {"不变", "排除死猫", "只选死猫"};
                const char* optsT[] = {T(opts[0]), T(opts[1]), T(opts[2])};
                ImGui::Combo("##alive", &m.aliveMode, optsT, 3);
            } else if ((k >= 1 && k <= 3) || k == 6 || k == 7) {
                float vmax = (k == 6) ? 400.0f : 1.0f;   // 年龄 0..400 天；性向/性欲/近亲/攻击性 0..1
                ImVec2 fl, fh, wl, wh;
                ImGui::TextUnformatted(T("筛选")); ImGui::SameLine();
                ImGui::SetNextItemWidth(190 * g_uiScale);
                dual_slider("range", &m.lo, &m.hi, 0.0f, vmax, 190.0f * g_uiScale, &fl, &fh);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(68 * g_uiScale); input_float_dbl(T("低##na"), &m.lo, 0, 0, "%.2f");
                ImGui::SameLine(); ImGui::SetNextItemWidth(68 * g_uiScale); input_float_dbl(T("高##nb"), &m.hi, 0, 0, "%.2f");
                ImGui::TextUnformatted(T("权重")); ImGui::SameLine();
                ImGui::SetNextItemWidth(190 * g_uiScale);
                bool wact = false;
                // 2026-12-08：性欲/近亲/攻击性/性向是 0..1 连续量，权重也用 0..1；年龄（k==6）保留动态上限。
                const bool w01 = (k >= 1 && k <= 3) || k == 7;
                dual_slider("weight", &m.w_lo, &m.w_hi, w01 ? 0.0f : -m.wmax, w01 ? 1.0f : m.wmax, 190.0f * g_uiScale, &wl, &wh, &wact);
                if (!w01 && !wact) {
                    float amax = fmaxf(fabsf(m.w_lo), fabsf(m.w_hi));
                    float want = fmaxf(80.0f, amax * 1.6f);
                    if (want > 20000.0f) want = 20000.0f;
                    if (fabsf(want - m.wmax) > m.wmax * 0.02f) m.wmax = want;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(68 * g_uiScale); input_float_dbl(T("低##nc"), &m.w_lo, 0, 0, "%.2f");
                ImGui::SameLine(); ImGui::SetNextItemWidth(68 * g_uiScale); input_float_dbl(T("高##nd"), &m.w_hi, 0, 0, "%.2f");
                draw_dashed_line(fl, wl, IM_COL32(120, 180, 255, 200), 2.0f, 6.0f, false);
                draw_dashed_line(fh, wh, IM_COL32(255, 170, 110, 200), 2.0f, 6.0f, false);
            } else if (k == 4) {
                for (int s = 0; s < 3; s++) {
                    ImGui::PushID(s);
                    ImGui::Checkbox(s == 0 ? T("幼") : s == 1 ? T("成") : T("老"), &m.stage[s]);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(90 * g_uiScale); ImGui::DragFloat(T("分"), &m.stage_w[s], 0.1f, 0.0f, 80.0f, "%.1f");
                    ImGui::PopID();
                }
            } else if (k == 5) {
                ImGui::SetNextItemWidth(200 * g_uiScale);
                if (ImGui::BeginCombo("##room", m.roomValue.c_str())) {
                    for (auto& r : g_rooms)
                        if (ImGui::Selectable(r.c_str(), r == m.roomValue)) m.roomValue = r;
                    ImGui::EndCombo();
                }
            }
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    ImGui::PopID();
}

static void add_set_condition(const AbilitySet& s) {
    UiCond c;
    c.enumKind = 7;
    c.setId = s.id;
    c.roomValue = s.name;
    c.kind = s.kind;                      // act/pas/dis/mut/mixed
    c.picks_w.assign(s.members.size(), 1.0f);   // 2026-12-04：技能/变异类默认权重 1
    c.parent_w = 1.0f;
    g_uiConds.push_back(c);
}

// --- 集合选择器（二维表，2026-12-04） -----------------------------------------
// 2026-12-04 14:5x 按带鱼需求改版：技能/疾病 与 变异 两个面板；预设可加载且选中蓝色；
// 二维表格；右键看描述；拖拽刷选。
static bool g_pkOpen = false;
static int  g_pkCond = -1;      // >=0 编辑已有条件；-1 新建
static int  g_pkMode = 0;       // 0 技能/疾病，1 变异
static bool g_pkKind[4] = {true, true, true, false};
static bool g_pkClass[32] = {false};
static std::unordered_map<std::string, bool> g_pkPicked;
static int  g_pkDragVis = -1;
static int  g_pkLastVis = -1;
static bool g_pkDragVal = false;
static bool g_pkDragging = false;
static bool g_pkHideUnpicked = false;
static char g_pkName[64] = "";
static char g_pkPreset[64] = "";
static char g_pkDescId[64] = "";
static std::unordered_map<std::string, bool> g_pkRightSel;  // 右栏待确认勾选
static bool g_pkDescOpen = false;
static char g_pkImportId[96] = "";
static bool g_pkClickPending = false;   // 单击待定：等双击窗口过去再开资料
static double g_pkClickTime = 0;
static char g_pkClickId[64] = "";
static ImVec2 g_pkDescPos(0, 0);
static ImVec2 g_pkDescMouse0(0, 0);
static bool g_pkDescArmed = false;
static char g_pkHoverId[64] = "";
static double g_pkHoverStart = 0;
static int g_pkHoverVis = -1;   // 本帧 hover 的行（vis 索引）；-1 = 没有
static std::unordered_map<std::string, bool> g_pkLeftSel;   // 左栏勾选（用于 → 移除）
static bool g_pkLDragging = false;
static int  g_pkLDragVis = -1;
static bool g_pkLDragVal = false;

static int kind_idx(const char* k) {
    if (!strcmp(k, "act")) return 0;
    if (!strcmp(k, "pas")) return 1;
    if (!strcmp(k, "dis")) return 2;
    return 3;
}

// 2026-12-04：统一「导入集合」——预设/导入合并成层级来源，点击子项后选应用方式。
static std::vector<std::string> g_pkImpIds;
static char g_pkImpName[96] = "";
static char g_pkImpSetId[96] = "";   // 导入来源是自定义集合时，记下 id（供删除）
static bool g_pkImpOpen = false;

static void pk_apply_ids(const std::vector<std::string>& ids, int mode) {
    if (mode == 0) {          // 覆盖
        g_pkPicked.clear();
        for (auto& id : ids) g_pkPicked[id] = true;
    } else if (mode == 1) {   // 增量
        for (auto& id : ids) g_pkPicked[id] = true;
    } else if (mode == 2) {   // 取交集
        std::unordered_map<std::string, bool> keep;
        for (auto& id : ids) keep[id] = true;
        for (auto it = g_pkPicked.begin(); it != g_pkPicked.end(); ) {
            if (!keep.count(it->first)) it = g_pkPicked.erase(it); else ++it;
        }
    }
    g_pkLeftSel.clear();
    logf("setpanel: import name=%s n=%d mode=%d", g_pkImpName, (int)g_pkImpIds.size(), mode);
}

static void pk_open_import(const char* name, const std::vector<std::string>& ids) {
    snprintf(g_pkImpName, sizeof(g_pkImpName), "%s", name);
    g_pkImpSetId[0] = 0;
    g_pkImpIds = ids;
    g_pkImpOpen = true;
}

static void pk_import_menu() {
    int n = 0;
    const CatalogItem* items = catalog_items(&n);
    auto pick = [&](int kindFilter, int defectFilter, const char* part, int descMode) {
        std::vector<std::string> v;
        for (int i = 0; i < n; i++) {
            const CatalogItem& it = items[i];
            if (kindFilter >= 0 && kind_idx(it.kind) != kindFilter) continue;
            if (defectFilter >= 0 && it.defect != defectFilter) continue;
            if (part && strcmp(it.part, part)) continue;
            if (descMode == 1 && !it.desc[0]) continue;   // 只要特殊（有描述）
            if (descMode == 2 && it.desc[0]) continue;    // 只要数值型（无描述）
            v.push_back(it.id);
        }
        return v;
    };
    static const char* kParts[9] = {"body","head","ears","eyes","eyebrows","legs","mouth","tail","texture"};
    static const char* kPartsZh[9] = {"身体","脑袋","耳朵","眼睛","眉毛","腿","嘴","尾巴","纹理"};
    // 2026-12-04 修：导入菜单按面板模式过滤——技能面板不显示变异导入，变异面板不显示技能/疾病导入。
    if (g_pkMode == 1) {
        if (ImGui::BeginMenu(T("变异"))) {
            if (ImGui::MenuItem(T("全部变异"))) pk_open_import(T("全部变异"), pick(3, -1, nullptr, 0));
            if (ImGui::MenuItem(T("先天缺陷"))) pk_open_import(T("先天缺陷"), pick(3, 1, nullptr, 0));
            if (ImGui::MenuItem(T("数值型变异"))) pk_open_import(T("数值型变异"), pick(3, -1, nullptr, 2));
            if (ImGui::MenuItem(T("特殊变异"))) pk_open_import(T("特殊变异"), pick(3, -1, nullptr, 1));
            for (int p = 0; p < 9; p++) {
                std::string nm = std::string(T("所有")) + T(kPartsZh[p]) + T("变异");
                if (ImGui::MenuItem(nm.c_str())) pk_open_import(nm.c_str(), pick(3, -1, kParts[p], 0));
            }
            ImGui::EndMenu();
        }
    } else {
        if (ImGui::BeginMenu(T("主动技能"))) {
            if (ImGui::MenuItem(T("全部主动技能"))) pk_open_import(T("全部主动技能"), pick(0, -1, nullptr, 0));
            for (int c = 0; c < catalog_class_count(); c++) {
                const std::vector<std::string>* pool = catalog_class_pool(c, true);
                if (!pool || pool->empty()) continue;
                if (ImGui::MenuItem(cclass(c))) pk_open_import(cclass(c), *pool);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(T("被动技能"))) {
            if (ImGui::MenuItem(T("全部被动技能"))) pk_open_import(T("全部被动技能"), pick(1, -1, nullptr, 0));
            if (ImGui::MenuItem(T("全部疾病"))) pk_open_import(T("全部疾病"), pick(2, -1, nullptr, 0));
            if (ImGui::MenuItem(T("先天缺陷（被动）"))) pk_open_import(T("先天缺陷（被动）"), pick(1, 1, nullptr, 0));
            for (int c = 0; c < catalog_class_count(); c++) {
                const std::vector<std::string>* pool = catalog_class_pool(c, false);
                if (!pool || pool->empty()) continue;
                std::string nm = std::string(cclass(c)) + (g_lang ? " Passives" : T(" 被动"));
                if (ImGui::MenuItem(nm.c_str())) pk_open_import(nm.c_str(), *pool);
            }
            ImGui::EndMenu();
        }
    }
    if (ImGui::BeginMenu(T("自定义"))) {
        int cnt = 0;
        for (int i = 0; i < sets_count(); i++) {
            const AbilitySet* s = sets_at(i);
            if (!s || s->builtin) continue;
            // 只列与当前面板类型匹配的自定义集合（mix 集合两边都列出）
            bool isMut = !strcmp(s->kind.c_str(), "mut");
            if ((g_pkMode == 1) != isMut && strcmp(s->kind.c_str(), "mixed")) continue;
            cnt++;
            if (ImGui::MenuItem(s->name.c_str())) {
                pk_open_import(s->name.c_str(), s->members);
                snprintf(g_pkImpSetId, sizeof(g_pkImpSetId), "%s", s->id.c_str());
            }
        }
        if (!cnt) ImGui::TextDisabled(T("（还没有自定义集合）"));
        ImGui::EndMenu();
    }
}

static void open_set_picker(int ci, int mode) {
    g_pkOpen = true;
    g_pkCond = ci;
    g_pkMode = mode;
    g_pkPicked.clear();
    g_pkRightSel.clear();
    g_pkLeftSel.clear();
    g_pkDescOpen = false;
    g_pkDescArmed = false;
    g_pkClickPending = false;
    g_pkImportId[0] = 0;
    g_pkDragVis = g_pkLastVis = -1;
    g_pkDragging = false;
    g_pkHideUnpicked = false;
    g_pkName[0] = g_pkPreset[0] = g_pkDescId[0] = 0;
    memset(g_pkClass, 0, sizeof(g_pkClass));
    memset(g_pkKind, 0, sizeof(g_pkKind));
    if (mode == 1) {
        g_pkKind[3] = true;
    } else {
        g_pkKind[0] = g_pkKind[1] = g_pkKind[2] = true;
    }
    if (ci >= 0 && ci < (int)g_uiConds.size()) {
        UiCond& u = g_uiConds[ci];
        const AbilitySet* s = (u.enumKind == 7) ? sets_find(u.setId.c_str()) : nullptr;
        if (s) {
            for (auto& m : s->members) g_pkPicked[m] = true;
            snprintf(g_pkName, sizeof(g_pkName), "%s", s->name.c_str());
            if (s->builtin) snprintf(g_pkPreset, sizeof(g_pkPreset), "%s", s->name.c_str());
            if (s->kind == "mut") {
                g_pkMode = 1;
                memset(g_pkKind, 0, sizeof(g_pkKind));
                g_pkKind[3] = true;
            }
        } else {
            for (auto& m : u.picks) g_pkPicked[m] = true;
            if (!u.roomValue.empty()) snprintf(g_pkName, sizeof(g_pkName), "%s", u.roomValue.c_str());
        }
    }
    logf("setpanel: open cond=%d mode=%d", ci, g_pkMode);
}

// 2026-12-04：应用 = 临时集合（成员直接写进条件，不落盘）。只有「储存集合」才写 ability_sets.json。
// 这样多个临时集合可以共存，条件之间互不覆盖。
static void apply_set_cond(int condIdx, const std::vector<std::string>& ids, const char* name) {
    UiCond u;
    u.enumKind = 4;
    u.picks = ids;
    u.picks_w.assign(ids.size(), 1.0f);   // 2026-12-04：默认权重 1（之前 0 → 条件不计分）
    u.parent_w = 1.0f;
    u.roomValue = name ? name : "";
    // 按成员的实际类型定 field（之前按名字中文猜：「技能集合」不含「主动」→ 被当成疾病）。
    int cnt[4] = {0, 0, 0, 0};
    for (auto& id : ids) {
        const CatalogItem* it = find_by_any(id.c_str());
        if (!it) continue;
        int ki = !strcmp(it->kind, "act") ? 0 : !strcmp(it->kind, "pas") ? 1
               : !strcmp(it->kind, "dis") ? 2 : 3;
        cnt[ki]++;
    }
    int best = 0;
    for (int k = 1; k < 4; k++) if (cnt[k] > cnt[best]) best = k;
    static const char* kn[4] = {"act", "pas", "dis", "mut"};
    u.kind = cnt[best] > 0 ? kn[best] : "";
    if (condIdx >= 0 && condIdx < (int)g_uiConds.size()) g_uiConds[condIdx] = u;
    else g_uiConds.push_back(u);
    logf("setcond: apply name=%s n=%d kind=%s cond=%d", name ? name : "", (int)ids.size(), u.kind.c_str(), condIdx);
}

static void draw_set_picker() {
    if (!g_pkOpen) return;
    if (g_pkCond >= (int)g_uiConds.size()) g_pkCond = -1;
    int n = 0;
    const CatalogItem* items = catalog_items(&n);

    ImGui::SetNextWindowSize(ImVec2(900 * g_uiScale, 620 * g_uiScale), ImGuiCond_FirstUseEver);
    // 2026-12-04：标题栏叉在 NoTitleBar 下不显示（12-04 UI 调整时丢了叉）——改为自绘顶栏右端 X（见下）。
    if (!ImGui::Begin(g_pkMode == 1 ? T("变异集合") : T("技能 / 疾病集合"), nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar)) { ImGui::End(); return; }
    // 顶部拖动条（宽度与底部一致）；右端是关闭叉
    {
        ImVec2 wp = ImGui::GetWindowPos();
        float bw = ImGui::GetWindowWidth() - 16;
        if (bw < 50) bw = 50;
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 8, wp.y + 8));
        ImVec2 dp = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##pktopdrag", ImVec2(bw - 36, 32));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemActive()) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            ImVec2 wp2 = ImGui::GetWindowPos();
            ImGui::SetWindowPos(ImVec2(wp2.x + d.x, wp2.y + d.y));
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(dp, ImVec2(dp.x + bw, dp.y + 32), IM_COL32(90, 90, 90, 210));
        ImGui::SetCursorScreenPos(ImVec2(dp.x + bw - 30, dp.y + 4));
        if (ImGui::Button("X##pkclose", ImVec2(26, 24))) g_pkOpen = false;
    }

    // 悬浮 500ms 自动显示资料（替代单击）；移开行即关
    g_pkHoverVis = -1;

    // 导入集合（统一入口：主动/被动/变异/自定义）；点击子项后选应用方式
    if (ImGui::Button(T("导入集合##imp"))) ImGui::OpenPopup("importmenu");
    if (ImGui::BeginPopup("importmenu")) { pk_import_menu(); ImGui::EndPopup(); }
    ImGui::SameLine();
    ImGui::TextDisabled(T("（覆盖 / 增量 / 取交集 应用到左栏）"));

    ImGui::TextUnformatted(T("类型")); ImGui::SameLine();
    if (g_pkMode == 1) {
        bool m = g_pkKind[3];
        if (ImGui::Checkbox(T("变异"), &m)) g_pkKind[3] = m;
    } else {
        static const char* kK[3] = {"主动", "被动", "疾病"};
        for (int k = 0; k < 3; k++) {
            ImGui::Checkbox(T(kK[k]), &g_pkKind[k]);
            ImGui::SameLine();
        }
        ImGui::NewLine();
        ImGui::TextUnformatted(T("职业")); ImGui::SameLine();
        for (int c = 0; c < catalog_class_count() && c < 32; c++) {
            ImGui::Checkbox(cclass(c), &g_pkClass[c]);
            if (c % 7 == 6) ImGui::NewLine(); else ImGui::SameLine();
        }
    }
    ImGui::NewLine();

    bool anyClass = false;
    for (int c = 0; c < catalog_class_count() && c < 32; c++) if (g_pkClass[c]) anyClass = true;
    auto pass = [&](const CatalogItem& it) {
        if ((g_pkMode == 1) != (strcmp(it.kind, "mut") == 0)) return false;
        if (!g_pkKind[kind_idx(it.kind)]) return false;
        if (anyClass) {
            // 勾了职业 = 只看这些职业的技能；疾病/变异没有职业归属，不显示（2026-12-05 带鱼要求）
            if (strcmp(it.kind, "act") && strcmp(it.kind, "pas")) return false;
            bool hit = false;
            for (int c = 0; c < catalog_class_count() && c < 32 && !hit; c++) {
                if (!g_pkClass[c]) continue;
                const std::vector<std::string>* pool = catalog_class_pool(c, !strcmp(it.kind, "act"));
                if (!pool) continue;
                // 池里是裸 id（"HogRush"），item.id 带前缀（"act:HogRush"）——必须去前缀再比（2026-12-05 修）
                const char* colon = strchr(it.id, ':');
                const char* bare = colon ? colon + 1 : it.id;
                for (auto& m : *pool) if (m == bare) { hit = true; break; }
            }
            if (!hit) return false;
        }
        return true;
    };
    std::vector<int> vis;
    for (int i = 0; i < n; i++) if (pass(items[i])) vis.push_back(i);
    auto kindAllowed = [&](const CatalogItem& it) {
        if ((g_pkMode == 1) != (strcmp(it.kind, "mut") == 0)) return false;
        return g_pkKind[kind_idx(it.kind)];
    };

    int leftN = 0, rightN = 0;
    for (int vi = 0; vi < (int)vis.size(); vi++) {
        if (g_pkPicked[items[vis[vi]].id]) leftN++;
        rightN++;
    }
    ImGui::TextDisabled(T("候选 %d · 已选 %d（左栏双击删除，右栏双击加入；中间箭头批量处理）"), rightN, leftN);

    float halfW = (ImGui::GetContentRegionAvail().x - 40) * 0.5f;
    if (halfW < 160) halfW = 160;
    if (ImGui::BeginChild("pkleft", ImVec2(halfW, -70), ImGuiChildFlags_Border)) {
        ImGui::TextDisabled(T("已选（单击/拖动勾选；双击删除）"));
        if (ImGui::Button(T("全选"))) {
            for (int vi = 0; vi < (int)vis.size(); vi++)
                if (g_pkPicked[items[vis[vi]].id]) g_pkLeftSel[items[vis[vi]].id] = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(T("清空"))) g_pkLeftSel.clear();
        ImGui::SameLine();
        ImGui::TextDisabled(T("勾选 %d"), (int)g_pkLeftSel.size());
        std::vector<int> lRowVis;
        std::vector<float> lY0, lY1;
        if (ImGui::BeginTable("pkl", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 0))) {
            ImGui::TableSetupColumn(T("名称"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(T("类型"), ImGuiTableColumnFlags_WidthFixed, (int)(50 * g_uiScale));
            ImGui::TableSetupColumn(T("职业"), ImGuiTableColumnFlags_WidthFixed, (int)(80 * g_uiScale));
            ImGui::TableHeadersRow();
            for (int vi = 0; vi < (int)vis.size(); vi++) {
                const CatalogItem& it = items[vis[vi]];
                if (!g_pkPicked[it.id]) continue;
                bool lsel = g_pkLeftSel[it.id];
                ImGui::TableNextRow();
                if (lsel) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(40, 90, 190, 150));
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(100000 + vis[vi]);
                bool lclicked = ImGui::Selectable("##l", lsel,
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
                if (ImGui::IsItemClicked()) {
                    g_pkLDragging = true;
                    g_pkLDragVis = vi;
                    g_pkLDragVal = !lsel;
                    g_pkLeftSel[it.id] = g_pkLDragVal;
                }
                if (ImGui::IsItemHovered()) {
                    if (strcmp(g_pkHoverId, it.id)) {
                        snprintf(g_pkHoverId, sizeof(g_pkHoverId), "%s", it.id);
                        g_pkHoverStart = ImGui::GetTime();
                    }
                    g_pkHoverVis = vi;
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    g_pkPicked.erase(it.id);
                    g_pkLeftSel.erase(it.id);
                }
                lRowVis.push_back(vi);
                lY0.push_back(ImGui::GetItemRectMin().y);
                lY1.push_back(ImGui::GetItemRectMax().y);
                ImGui::SameLine();
                ImGui::TextUnformatted(cname(&it));
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(it.kind);
                ImGui::TableSetColumnIndex(2);
                ImGui::TextUnformatted(it.cls);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (g_pkLDragging && ImGui::IsMouseDown(0)) {
            float my = ImGui::GetIO().MousePos.y;
            int hit = -1;
            for (size_t k = 0; k < lRowVis.size(); k++)
                if (my >= lY0[k] && my <= lY1[k]) { hit = lRowVis[k]; break; }
            if (hit >= 0) {
                int a = g_pkLDragVis < hit ? g_pkLDragVis : hit;
                int b = g_pkLDragVis > hit ? g_pkLDragVis : hit;
                for (int r = a; r <= b; r++) g_pkLeftSel[items[vis[r]].id] = g_pkLDragVal;
            }
        }
        if (!ImGui::IsMouseDown(0)) g_pkLDragging = false;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    // 中间箭头列
    if (ImGui::BeginChild("pkmid", ImVec2(30, -70), ImGuiChildFlags_None)) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));
        if (ImGui::Button("→")) {   // 左栏勾选 → 从已选移除（右栏自然变普通色）
            std::vector<std::string> rm;
            for (auto& kv : g_pkLeftSel) if (kv.second) rm.push_back(kv.first);
            for (auto& id : rm) { g_pkPicked.erase(id); g_pkLeftSel.erase(id); }
        }
        if (ImGui::Button("←")) {   // 右栏选中 → 增量加入左栏
            for (int vi = 0; vi < (int)vis.size(); vi++) {
                const CatalogItem& it = items[vis[vi]];
                if (g_pkRightSel[it.id]) g_pkPicked[it.id] = true;
            }
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("pkright", ImVec2(0, -70), ImGuiChildFlags_Border)) {
        ImGui::TextDisabled(T("候选（单击勾选/拖动批量，双击加入左边）"));
        if (ImGui::Button(T("全选"))) {
            for (int vi = 0; vi < (int)vis.size(); vi++) g_pkRightSel[items[vis[vi]].id] = true;
        }
        ImGui::SameLine();
        if (ImGui::Button(T("清空"))) g_pkRightSel.clear();
        ImGui::SameLine();
        ImGui::TextDisabled(T("勾选 %d"), (int)g_pkRightSel.size());
        std::vector<int> rowVis;
        std::vector<float> rowY0, rowY1;
        if (ImGui::BeginTable("pkr", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 0))) {
            ImGui::TableSetupColumn(T("名称"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(T("类型"), ImGuiTableColumnFlags_WidthFixed, (int)(50 * g_uiScale));
            ImGui::TableSetupColumn(T("职业"), ImGuiTableColumnFlags_WidthFixed, (int)(80 * g_uiScale));
            ImGui::TableHeadersRow();
            for (int vi = 0; vi < (int)vis.size(); vi++) {
                const CatalogItem& it = items[vis[vi]];
                bool picked = g_pkPicked[it.id];
                bool rsel = g_pkRightSel[it.id];
                ImGui::TableNextRow();
                if (rsel) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(40, 90, 190, 150));
                else if (picked) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(110, 150, 220, 90));
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(200000 + vis[vi]);
                bool rclicked = ImGui::Selectable("##r", rsel,
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
                // 按下就启动拖动（Selectable 的返回值要到松开才为真，拖不动就是这个原因）
                if (ImGui::IsItemClicked()) {
                    g_pkDragVis = vi;
                    g_pkLastVis = vi;
                    g_pkDragVal = !rsel;
                    g_pkDragging = true;
                    g_pkRightSel[it.id] = g_pkDragVal;
                }
                rowVis.push_back(vi);
                rowY0.push_back(ImGui::GetItemRectMin().y);
                rowY1.push_back(ImGui::GetItemRectMax().y);
                bool hovered = ImGui::IsItemHovered();
                if (hovered) {
                    if (strcmp(g_pkHoverId, it.id)) {
                        snprintf(g_pkHoverId, sizeof(g_pkHoverId), "%s", it.id);
                        g_pkHoverStart = ImGui::GetTime();
                    }
                    g_pkHoverVis = vi;
                }
                if (hovered && ImGui::IsMouseDoubleClicked(0)) {
                    g_pkPicked[it.id] = true;
                    g_pkRightSel.erase(it.id);
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(cname(&it));
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(it.kind);
                ImGui::TableSetColumnIndex(2);
                ImGui::TextUnformatted(it.cls);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        // 拖动刷选：用屏幕坐标命中行（跨行不会漏）
        if (g_pkDragging && ImGui::IsMouseDown(0)) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            if (fabsf(d.x) + fabsf(d.y) > 1.0f) g_pkClickPending = false;   // 拖拽不算单击
            float my = ImGui::GetIO().MousePos.y;
            int hit = -1;
            for (size_t k = 0; k < rowVis.size(); k++) {
                if (my >= rowY0[k] && my <= rowY1[k]) { hit = rowVis[k]; break; }
            }
            if (hit >= 0) {
                int a = g_pkDragVis < hit ? g_pkDragVis : hit;
                int b = g_pkDragVis > hit ? g_pkDragVis : hit;
                for (int r = a; r <= b; r++) g_pkRightSel[items[vis[r]].id] = g_pkDragVal;
                g_pkLastVis = hit;
            }
        }
        if (!ImGui::IsMouseDown(0)) g_pkDragging = false;
    }
    ImGui::EndChild();

    // 首次悬浮 500ms 才显示；已展开时移到另一项立即换；没有 hover 行就关
    if (g_pkHoverVis >= 0) {
        double wait = g_pkDescOpen ? 0.0 : 0.5;
        if (strcmp(g_pkDescId, g_pkHoverId) && ImGui::GetTime() - g_pkHoverStart > wait) {
            snprintf(g_pkDescId, sizeof(g_pkDescId), "%s", g_pkHoverId);
            g_pkDescPos = ImVec2(ImGui::GetIO().MousePos.x + 16, ImGui::GetIO().MousePos.y + 16);
            g_pkDescMouse0 = ImGui::GetIO().MousePos;
            g_pkDescOpen = true;
            ImGui::SetNextWindowFocus();   // 置顶
        }
    }
    if (g_pkDescOpen && g_pkHoverVis < 0) g_pkDescOpen = false;
    if (g_pkDescOpen) {
        ImGui::SetNextWindowPos(g_pkDescPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(470, 0), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 6));
        if (ImGui::Begin("##pkinfo", nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                ImGuiWindowFlags_AlwaysAutoResize)) {
            const CatalogItem* it = catalog_find(g_pkDescId);
            if (it) {
                if (!strcmp(it->kind, "mut")) {
                    // 变异：正常突变 / 先天缺陷 + 效果
                    ImGui::Text("%s  [%s]", cname(it), it->part);
                    ImGui::TextDisabled(it->defect ? T("先天缺陷") : T("正常突变"));
                    ImGui::Separator();
                    if (it->desc[0] || it->en_desc[0]) {
                        ImGui::PushTextWrapPos(440);
                        ImGui::TextUnformatted(cdesc(it));
                        ImGui::PopTextWrapPos();
                    }
                } else {
                    ImGui::Text("%s  [%s%s%s]", cname(it), it->kind, it->cls[0] ? " · " : "", it->cls);
                    ImGui::Separator();
                    ImGui::PushTextWrapPos(440);
                    bool isDis = !strcmp(it->kind, "dis");
                    if (!isDis) ImGui::TextUnformatted("Lv.1：");
                    const char* d = cdesc(it);
                    ImGui::TextUnformatted(d[0] ? d : T("（无）"));
                    if (!isDis && (it->desc2[0] || it->en_desc2[0])) {
                        ImGui::Spacing();
                        ImGui::TextUnformatted("Lv.2：");
                        ImGui::TextUnformatted(cdesc2(it));
                    }
                    ImGui::PopTextWrapPos();
                }
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
    ImGui::SetNextItemWidth(180 * g_uiScale);
    ImGui::InputText("##name", g_pkName, sizeof(g_pkName));
    ImGui::SameLine();
    if (ImGui::Button(T("应用为筛选条件"))) {
        std::vector<std::string> ids;
        // 2026-12-04 修：左栏已选 ∪ 右栏勾选——用户常在候选栏勾完直接点应用，之前只收左栏（应用后条件为空）。
        for (int i = 0; i < n; i++) {
            const CatalogItem& it = items[i];
            if ((g_pkPicked[it.id] || g_pkRightSel[it.id]) && kindAllowed(it)) ids.push_back(it.id);
        }
        // 名字默认按当前面板类型
        const char* nm = g_pkName[0] ? g_pkName : (g_pkMode == 1 ? T("变异集合") : T("技能集合"));
        apply_set_cond(g_pkCond, ids, nm);
    }
    ImGui::SameLine();
    if (ImGui::Button(T("储存集合"))) {
        // 显式落盘（ability_sets.json）——只有这个按钮会记录集合。
        std::vector<std::string> ids;
        for (int i = 0; i < n; i++) {
            const CatalogItem& it = items[i];
            if ((g_pkPicked[it.id] || g_pkRightSel[it.id]) && kindAllowed(it)) ids.push_back(it.id);
        }
        std::string kind = g_pkMode == 1 ? "mut" : "mixed";
        if (!g_pkName[0]) snprintf(g_pkName, sizeof(g_pkName), T("自定义 %d 项"), (int)ids.size());
        int idx = sets_add_user(g_pkName, kind.c_str(), ids);
        logf("setpanel: store name=%s n=%d idx=%d", g_pkName, (int)ids.size(), idx);
    }
    ImGui::SameLine();
    if (ImGui::Button(T("关闭"))) g_pkOpen = false;
    // 应用方式小框（附属，非独立窗口）：覆盖 / 增量 / 取交集 / 取消
    if (g_pkImpOpen) { ImGui::OpenPopup("importapply"); g_pkImpOpen = false; }
    if (ImGui::BeginPopup("importapply")) {
        ImGui::Text(T("导入「%s」：%d 项"), g_pkImpName, (int)g_pkImpIds.size());
        ImGui::Separator();
        if (ImGui::Button(T("覆盖"))) { pk_apply_ids(g_pkImpIds, 0); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(T("增量"))) { pk_apply_ids(g_pkImpIds, 1); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(T("取交集"))) { pk_apply_ids(g_pkImpIds, 2); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button(T("取消"))) ImGui::CloseCurrentPopup();
        if (g_pkImpSetId[0]) {
            ImGui::Separator();
            if (ImGui::Button(T("删除此集合"))) {
                sets_remove(g_pkImpSetId);
                g_pkImpSetId[0] = 0;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    // 底部拖动条（贴窗口底）：内容区不参与拖动。统一样式 = 与主面板同色灰条。
    {
        ImVec2 wp = ImGui::GetWindowPos();
        float bw = ImGui::GetWindowWidth() - 16;
        if (bw < 50) bw = 50;
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 8, wp.y + ImGui::GetWindowHeight() - 32));
        ImVec2 dp = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##pkbotdrag", ImVec2(bw, 32));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemActive()) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            ImVec2 wp = ImGui::GetWindowPos();
            ImGui::SetWindowPos(ImVec2(wp.x + d.x, wp.y + d.y));
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(dp, ImVec2(dp.x + bw, dp.y + 32), IM_COL32(80, 80, 80, 120));
    }
    ImGui::End();
}

static void draw_conds_panel() {
    sets_init();
    ImGui::BeginChild("conds", ImVec2(g_leftWidth, -1), ImGuiChildFlags_Border);
    draw_misc_section();
    ImGui::Text(T("条件 (%d)"), (int)g_uiConds.size());
    ImGui::SameLine();
    if (ImGui::Button(T("清空"))) g_uiConds.clear();
    ImGui::SameLine();
    if (ImGui::Button(T("+ 添加条件"))) ImGui::OpenPopup("addcond");
    ImGui::Separator();
    ImGui::BeginChild("condlist", ImVec2(0, -1));
    int remove = -1;
    for (int i = 0; i < (int)g_uiConds.size(); i++) {
        UiCond& u = g_uiConds[i];
        ImGui::PushID(i);
        if (collapse_button(u.collapsed)) u.collapsed = !u.collapsed;
        ImGui::SameLine(); tri_combo("cond", &u.state);
        ImGui::SameLine();
        const AbilitySet* uset = (u.enumKind == 7) ? sets_find(u.setId.c_str()) : nullptr;
        const char* label = u.enumKind == 7 ? (uset ? uset->name.c_str() : T("集合"))
                          : u.enumKind == 1 ? T("房间") : u.enumKind == 2 ? T("被动") : u.enumKind == 3 ? T("变异")
                          : u.enumKind == 5 ? T("主动技能") : u.enumKind == 6 ? T("疾病")
                          : u.enumKind == 4 ? u.roomValue.c_str() : T(kFieldNames[u.field]);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(state_color(u.state)), "%s", label);
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = i;
        if (!u.collapsed) {
            if (u.enumKind == 0) {
                float vmin = 0.0f, vmax = 40.0f;
                if (u.field <= 6) { vmin = -20.0f; vmax = 50.0f; }
                else if (u.field == 7) { vmin = 0.0f; vmax = 1000.0f; }
                else if (u.field <= 11) { vmin = -1.0f; vmax = 1.0f; }
                else { vmin = 0.0f; vmax = 2.0f; }
                ImVec2 fl, fh, wl, wh;
                ImGui::TextUnformatted(T("筛选")); ImGui::SameLine();
                ImGui::SetNextItemWidth(200 * g_uiScale);
                dual_slider("filter", &u.lo, &u.hi, vmin, vmax, 200.0f, &fl, &fh);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(72 * g_uiScale); input_float_dbl(T("低##a"), &u.lo, 0, 0, "%.2f");
                ImGui::SameLine(); ImGui::SetNextItemWidth(72 * g_uiScale); input_float_dbl(T("高##b"), &u.hi, 0, 0, "%.2f");
                ImGui::TextUnformatted(T("权重")); ImGui::SameLine();
                ImGui::SetNextItemWidth(200 * g_uiScale);
                bool wact = false;
                dual_slider("weight", &u.w_lo, &u.w_hi, -u.wmax, u.wmax, 200.0f, &wl, &wh, &wact);
                if (!wact) {
                    float amax = fmaxf(fabsf(u.w_lo), fabsf(u.w_hi));
                    float want = fmaxf(80.0f, amax * 1.6f);
                    if (want > 20000.0f) want = 20000.0f;
                    if (fabsf(want - u.wmax) > u.wmax * 0.02f) u.wmax = want;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(72 * g_uiScale); input_float_dbl(T("低##c"), &u.w_lo, 0, 0, "%.2f");
                ImGui::SameLine(); ImGui::SetNextItemWidth(72 * g_uiScale); input_float_dbl(T("高##d"), &u.w_hi, 0, 0, "%.2f");
                draw_dashed_line(fl, wl, IM_COL32(120, 180, 255, 200), 2.0f, 6.0f, false);   // 窗口层，会被其它控件遮住
                draw_dashed_line(fh, wh, IM_COL32(255, 170, 110, 200), 2.0f, 6.0f, false);
            } else if (u.enumKind == 1) {
                ImGui::SetNextItemWidth(200 * g_uiScale);
                if (ImGui::BeginCombo("##room", u.roomValue.c_str())) {
                    for (auto& r : g_rooms)
                        if (ImGui::Selectable(r.c_str(), r == u.roomValue)) u.roomValue = r;
                    ImGui::EndCombo();
                }
            } else if (u.enumKind == 2 || u.enumKind == 3 || u.enumKind == 5 || u.enumKind == 6) {
                std::vector<std::string>& pool = (u.enumKind == 2) ? g_passives : (u.enumKind == 3) ? g_muts
                                                 : (u.enumKind == 5) ? g_actives : g_disorders;
                ImGui::TextUnformatted(T("命中以下任意一项："));
                for (auto& name : pool) {
                    bool on = false;
                    for (auto& p : u.picks) if (p == name) { on = true; break; }
                    ImGui::PushID(name.c_str());
                    if (ImGui::Checkbox("##chk", &on)) {
                        if (on) u.picks.push_back(name);
                        else u.picks.erase(std::remove(u.picks.begin(), u.picks.end(), name), u.picks.end());
                    }
                    ImGui::SameLine();
                    ImGui::TextUnformatted(u.enumKind == 3 ? cname_id(name.c_str()) : name.c_str());
                    ImGui::PopID();
                }
            } else if (u.enumKind == 4 || u.enumKind == 7) {
                const std::vector<std::string>* mems = &u.picks;
                if (u.enumKind == 7 && uset) mems = &uset->members;
                if (u.picks_w.size() < mems->size()) u.picks_w.resize(mems->size(), 0.0f);
                // 父级权重：改动时覆盖所有子项
                ImGui::SetNextItemWidth((g_lang == 0 ? 120.0f : 180.0f) * g_uiScale);
                if (ImGui::DragFloat("##pw", &u.parent_w, 0.5f, -9999.0f, 9999.0f, T("父权重 %.1f"))) {
                    for (auto& w : u.picks_w) w = u.parent_w;
                }
                ImGui::SameLine();
                if (ImGui::Button(u.weightsOpen ? T("收起子项") : T("展开子项"))) u.weightsOpen = !u.weightsOpen;
                ImGui::SameLine();
                // 2026-12-04 修：面板模式按集合成员的实际类型判断（之前只看 uset->kind；
                // 从技能面板导入的变异集合 kind=mixed → 「编辑子项」会打开技能面板）。
                int pkMode = 0;
                if (u.enumKind == 3) pkMode = 1;
                else {
                    const std::vector<std::string>* mm = (u.enumKind == 7 && uset) ? &uset->members : &u.picks;
                    if (mm && !mm->empty()) {
                        const CatalogItem* first = find_by_any(mm->front().c_str());
                        if (first && !strcmp(first->kind, "mut")) pkMode = 1;
                    }
                }
                if (ImGui::Button(T("编辑子项..."))) open_set_picker(i, pkMode);
                ImGui::SameLine(); ImGui::TextDisabled(T("%d 项"), (int)mems->size());
                if (u.weightsOpen) {
                    for (int k = 0; k < (int)mems->size(); k++) {
                        if (k >= (int)u.picks_w.size()) u.picks_w.resize(k + 1, 0.0f);
                        ImGui::PushID(k);
                        ImGui::SetNextItemWidth(150 * g_uiScale);
                        ImGui::DragFloat("##w", &u.picks_w[k], 0.5f, -9999.0f, 9999.0f, "%.1f");
                        ImGui::SameLine();
                        ImGui::TextUnformatted(u.enumKind == 7 ? cname_id((*mems)[k].c_str()) : (*mems)[k].c_str());
                        ImGui::PopID();
                    }
                    if (mems->empty()) ImGui::TextDisabled(T("（空集合）"));
                }
            }
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) g_uiConds.erase(g_uiConds.begin() + remove);
    ImGui::EndChild();   // condlist
    if (ImGui::BeginPopup("addcond")) {
        if (ImGui::BeginMenu(T("属性"))) {
            for (int i = 0; i < 8; i++)
                if (ImGui::MenuItem(T(kFieldNames[i]))) {
                    UiCond c; c.field = i;
                    if (i <= 6) { c.lo = -20; c.hi = 50; c.w_lo = -20; c.w_hi = 50; }
                    else { c.lo = 0; c.hi = 120; c.w_lo = 0; c.w_hi = 120; }
                    g_uiConds.push_back(c);
                }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(T("原始属性"))) {
            for (int i = 13; i < 21; i++)
                if (ImGui::MenuItem(T(kFieldNames[i]))) {
                    UiCond c; c.field = i;
                    c.lo = 0; c.hi = 49; c.w_lo = 0; c.w_hi = 49;   // 范围/权重默认 0-49
                    g_uiConds.push_back(c);
                }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(T("房间"))) {
            UiCond c; c.enumKind = 1; g_uiConds.push_back(c);
        }
        if (ImGui::MenuItem(T("技能 / 疾病..."))) open_set_picker(-1, 0);
        if (ImGui::MenuItem(T("变异..."))) open_set_picker(-1, 1);
        if (ImGui::BeginMenu(T("我的集合"))) {
            bool any = false;
            for (int i = 0; i < sets_count(); i++) {
                const AbilitySet* s = sets_at(i);
                if (!s || s->builtin) continue;
                any = true;
                if (ImGui::MenuItem(s->name.c_str())) add_set_condition(*s);
            }
            if (!any) ImGui::MenuItem(T("（无）"), nullptr, false, false);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(T("杂项"))) {
            ImGui::MenuItem(T("（暂无）"), nullptr, false, false);
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

static void draw_results_table() {
    // 结果表列：只展示正在筛选的字段。——当前口径：隐藏/忽略不展示列（隐藏仍参与计算）。
    bool showStats = false, showRoom = false, showAge = false, showLibido = false;
    bool showSexuality = false, showAggr = false, showCoi = false, showAlive = false, showAgeDays = false;
    for (auto& u : g_uiConds) {
        if (u.state == 1 || u.state == 2) continue;
        if (u.enumKind) { if (u.enumKind == 1) showRoom = true; continue; }
        switch (u.field) {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: showStats = true; break;
        case 8: showLibido = true; break;
        case 9: showSexuality = true; break;
        case 10: showAggr = true; break;
        case 11: showCoi = true; break;
        case 12: showAge = true; break;
        }
    }
    for (auto& m : g_misc) {
        if (m.state == 1 || m.state == 2) continue;
        switch (m.kind) {
        case 0: showAlive = true; break;
        case 1: showLibido = true; break;
        case 2: showCoi = true; break;
        case 3: showAggr = true; break;
        case 4: showAge = true; break;
        case 5: showRoom = true; break;
        case 6: showAgeDays = true; break;
        }
    }
    if (!showStats && !showRoom && !showAge && !showLibido && !showSexuality && !showAggr &&
        !showCoi && !showAlive && !showAgeDays)
        showAge = true;   // 无条件时按年龄排序，显示年龄列

    int ncols = 3 + (showStats ? 1 : 0) + (showRoom ? 1 : 0) + (showAge ? 1 : 0) +
                    (showLibido ? 1 : 0) + (showSexuality ? 1 : 0) + (showAggr ? 1 : 0) +
                    (showCoi ? 1 : 0) + (showAlive ? 1 : 0) + (showAgeDays ? 1 : 0);
    ImGui::Text(T("结果：%d 只%s"), g_frn, g_usedScore ? "" : T("（无条件，按年龄升序）"));
    ImGui::SameLine();
    if (ImGui::Button(T("刷新数据"))) house_view_refresh();
    ImGui::SameLine();
    if (ImGui::Button(g_moveMode ? T("移动中…") : T("移动"))) {
        g_moveMode = !g_moveMode;
        g_moveBtnPos = ImGui::GetItemRectMin();
        if (g_moveMode) g_moveModeStart = GetTickCount64();
    }
    if (g_frn > 0) {
        if (g_selHi > (float)(g_frn - 1)) g_selHi = (float)(g_frn - 1);
        if (g_selLo > g_selHi) g_selLo = g_selHi;
        int selN = 0;
        for (int i = 0; i < g_frn; i++) if (row_selected(i)) selN++;
        ImGui::SameLine();
        ImGui::Text(T("选中 %d 只（滑块 %d-%d）"), selN, (int)g_selLo, (int)g_selHi);
    }
    ImGui::BeginChild("tblwrap", ImVec2(-84, -1));
    if (ImGui::BeginTable("results", ncols, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
                           ImVec2(0, -1))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, (int)(28 * g_uiScale));
        ImGui::TableSetupColumn(T("名字"), ImGuiTableColumnFlags_WidthFixed, (int)(150 * g_uiScale));
        ImGui::TableSetupColumn(T("分数"), ImGuiTableColumnFlags_WidthFixed, (int)(60 * g_uiScale));
        if (showStats) ImGui::TableSetupColumn(T("属性"), ImGuiTableColumnFlags_WidthFixed,
                                               ImGui::CalcTextSize("000").x * 1.3f * 7.0f + 12.0f);
        if (showRoom) ImGui::TableSetupColumn(T("房间"), ImGuiTableColumnFlags_WidthFixed, (int)(110 * g_uiScale));
        if (showAge) ImGui::TableSetupColumn(T("年龄"), ImGuiTableColumnFlags_WidthFixed, (int)(34 * g_uiScale));
        if (showAgeDays) ImGui::TableSetupColumn(T("年龄天"), ImGuiTableColumnFlags_WidthFixed, (int)(46 * g_uiScale));
        if (showLibido) ImGui::TableSetupColumn(T("性欲"), ImGuiTableColumnFlags_WidthFixed, (int)(48 * g_uiScale));
        if (showSexuality) ImGui::TableSetupColumn(T("性向"), ImGuiTableColumnFlags_WidthFixed, (int)(52 * g_uiScale));
        if (showAggr) ImGui::TableSetupColumn(T("攻击性"), ImGuiTableColumnFlags_WidthFixed, (int)(52 * g_uiScale));
        if (showCoi) ImGui::TableSetupColumn(T("近亲"), ImGuiTableColumnFlags_WidthFixed, (int)(46 * g_uiScale));
        if (showAlive) ImGui::TableSetupColumn(T("活"), ImGuiTableColumnFlags_WidthFixed, (int)(28 * g_uiScale));
        // 2026-12-04（带鱼）：表头可点击排序——首选列显示 ▼/▲（降/升），点击切换第一排序键。
        {
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            int hc = 0;
            auto hdr = [&hc](const char* label, int field) {
                ImGui::TableSetColumnIndex(hc++);
                const SortKey* first = g_sortKeys.empty() ? nullptr : &g_sortKeys[0];
                bool isFirst = first && field >= 0 && first->field == field;
                char buf[64];
                if (isFirst) snprintf(buf, sizeof(buf), "%s %s", label, first->desc ? "▼" : "▲");
                else snprintf(buf, sizeof(buf), "%s", label);
                ImGui::TextUnformatted(buf);
                if (field >= 0 && ImGui::IsItemClicked()) sort_click(field);
            };
            hdr("#", -1);
            hdr(T("名字"), SF_NAME);
            hdr(T("分数"), SF_SCORE);
            if (showStats) hdr(T("属性"), -1);
            if (showRoom) hdr(T("房间"), SF_ROOM);
            if (showAge) hdr(T("年龄"), SF_AGE);
            if (showAgeDays) hdr(T("年龄天"), SF_AGEDAYS);
            if (showLibido) hdr(T("性欲"), SF_LIBIDO);
            if (showSexuality) hdr(T("性向"), SF_SEXUALITY);
            if (showAggr) hdr(T("攻击性"), SF_AGGR);
            if (showCoi) hdr(T("近亲"), SF_COI);
            if (showAlive) hdr(T("活"), SF_ALIVE);
        }
        std::vector<int> rowIdx;
        std::vector<float> rowY0, rowY1;
        const int curDrawer = current_drawer_key();   // 当前抽屉打开的猫（面板行淡蓝高亮）
        ImGuiListClipper clipper;
        clipper.Begin(g_frn);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
                const FilterResult& fr = g_fr[i];
                ImGui::TableNextRow();
                bool sel = row_selected(i);
                // 2026-12-04 带鱼定：批量选中 = 淡蓝；打开抽屉的猫 = 蓝色，且**画在上层**（后设置覆盖）。
                if (sel)
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(120, 170, 255, 80));
                if (fr.key == curDrawer)
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(70, 120, 220, 150));
                ImGui::TableNextColumn(); ImGui::Text("%d", i + 1);
                ImGui::TableNextColumn();
                bool rclicked = ImGui::Selectable(fr.name[0] ? fr.name : T("(无)"), sel, ImGuiSelectableFlags_SpanAllColumns);
                if (ImGui::IsItemClicked()) {   // 按下只记录，不改变选中（单击只开抽屉）
                    g_rowDrag = true;
                    g_rowDragStart = i;
                    g_rowDragVal = !sel;
                    g_rowDragStartY = ImGui::GetIO().MousePos.y;
                }
                if (rclicked) {
                    g_selectedKey = fr.key;
                    house_select_request(fr.key);   // 打开该猫抽屉（游戏线程下一帧执行）
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    row_set_selected(i, !row_selected(i));
                    g_rowDrag = false;
                }
                rowIdx.push_back(i);
                rowY0.push_back(ImGui::GetItemRectMin().y);
                rowY1.push_back(ImGui::GetItemRectMax().y);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", fr.score);
                if (showStats) {
                    ImGui::TableNextColumn();
                    // 2026-12-04：7 个数字固定槽位、右对齐（三位数/负数不错位），槽宽 = 3 字符 × 1.3。
                    float cell = ImGui::CalcTextSize("000").x * 1.3f;
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
                    for (int k = 0; k < 7; k++) {
                        char b[16];
                        snprintf(b, sizeof(b), "%d", fr.stats[k]);
                        float w = ImGui::CalcTextSize(b).x;
                        dl->AddText(ImVec2(p0.x + k * cell + (cell - w), p0.y), col, b);
                    }
                    ImGui::Dummy(ImVec2(cell * 7.0f, ImGui::GetTextLineHeight()));
                }
                if (showRoom) {
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(fr.room[0] ? fr.room : "-");
                }
                if (showAge) {
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(age_stage_name(fr.age_stage));
                }
                if (showAgeDays) {
                    ImGui::TableNextColumn();
                    if (fr.age_days >= 0) ImGui::Text("%d", fr.age_days);
                    else ImGui::TextUnformatted("-");
                }
                if (showLibido) {
                    ImGui::TableNextColumn(); ImGui::Text("%.2f", fr.libido);
                }
                if (showSexuality) {
                    ImGui::TableNextColumn();
                    if (fr.sexuality > 0.9) ImGui::TextUnformatted(T("同"));
                    else if (fr.sexuality < 0.1) ImGui::TextUnformatted(T("直"));
                    else ImGui::Text("%.2f", fr.sexuality);
                }
                if (showAggr) {
                    ImGui::TableNextColumn(); ImGui::Text("%.2f", fr.aggression);
                }
                if (showCoi) {
                    ImGui::TableNextColumn(); ImGui::Text("%.2f", fr.coi);
                }
                if (showAlive) {
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(fr.alive ? T("活") : T("死"));
                }
            }
        }
        // 拖动刷选（可见行按屏幕坐标命中；移动超过 4px 才算拖动，单击不改选中）
        if (g_rowDrag && ImGui::IsMouseDown(0)) {
            float my = ImGui::GetIO().MousePos.y;
            if (fabsf(my - g_rowDragStartY) > 4.0f) {
                int hit = -1;
                for (size_t k = 0; k < rowIdx.size(); k++)
                    if (my >= rowY0[k] && my <= rowY1[k]) { hit = rowIdx[k]; break; }
                if (hit >= 0) {
                    int a = g_rowDragStart < hit ? g_rowDragStart : hit;
                    int b = g_rowDragStart > hit ? g_rowDragStart : hit;
                    for (int r = a; r <= b; r++) row_set_selected(r, g_rowDragVal);
                }
            }
        }
        if (!ImGui::IsMouseDown(0)) g_rowDrag = false;
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    float hh = ImGui::GetContentRegionAvail().y;
    if (hh < 60.0f) hh = 60.0f;
    dual_slider_v("selv", &g_selLo, &g_selHi, 0.0f, (float)(g_frn > 0 ? g_frn - 1 : 0), hh);
    if (g_selLo != g_prevSelLo || g_selHi != g_prevSelHi) {
        g_prevSelLo = g_selLo; g_prevSelHi = g_selHi;
        g_manualSel.clear(); g_manualUnsel.clear();   // 滑块一动，覆盖手动选择
    }
}

static void draw_test_panel() {
    int count = 0, version = 0;
    const HouseViewRow* rows = house_view_data(&count, &version);
    static int  lastVer = -1;
    static DWORD lastTick = 0;
    if (count <= 0) { g_panelShown = false; return; }          // 没数据（主菜单/加载中）不显示窗口
    if (version != lastVer) { lastVer = version; lastTick = GetTickCount(); }
    if (lastTick && GetTickCount() - lastTick > 5000) { g_panelShown = false; return; }   // 5 秒无新数据自动隐藏
    g_panelShown = true;
    if (!g_panel.autoLoaded) { load_presets_from(kAutoPath); g_panel.autoLoaded = true; }
    int dead = 0;
    for (int i = 0; i < count; i++) if (!rows[i].alive) dead++;
    // 窗口拖动只允许在顶部标题栏或底部拖动条；内容区不拖窗口。
    ImGui::SetNextWindowPos(ImVec2(30, 50), ImGuiCond_FirstUseEver);
    bool wasExpanding = g_panel.expanding;
    if (g_panel.collapsed) ImGui::SetNextWindowSize(ImVec2(390 * g_uiScale, 0), ImGuiCond_Always);
    else if (wasExpanding) {
        if (g_panel.expandedSize.x < 800 * g_uiScale || g_panel.expandedSize.y < 500 * g_uiScale) g_panel.expandedSize = ImVec2(1150 * g_uiScale, 670 * g_uiScale);
        ImGui::SetNextWindowSize(g_panel.expandedSize, ImGuiCond_Always);
    }
    else                  ImGui::SetNextWindowSize(g_panel.expandedSize, ImGuiCond_FirstUseEver);
    // 移动模式自动半透明（能看到被面板挡住的房间）；平时用可调不透明度
    ImGui::SetNextWindowBgAlpha(g_moveMode ? 0.35f : g_panelAlpha);
    ImGui::Begin(T("Mewobs 家园筛选 — P4d"), nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        // 顶部拖动条（宽度与底部一致）：左端放展开/收起按钮，右端是关闭叉（= F8 隐藏，再按 F8 唤出）
    {
        ImVec2 wp = ImGui::GetWindowPos();
        float bw = ImGui::GetWindowWidth() - 16;
        if (bw < 50) bw = 50;
        ImVec2 dp = ImVec2(wp.x + 8, wp.y + 8);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(dp, ImVec2(dp.x + bw, dp.y + 32), IM_COL32(90, 90, 90, 210));
        ImGui::SetCursorScreenPos(ImVec2(dp.x + 4, dp.y + 4));
        if (ImGui::Button(g_panel.collapsed ? T("展开") : T("收起"))) { g_panel.collapsed = !g_panel.collapsed; g_panel.expanding = g_panel.collapsed == false; }
        ImGui::SameLine();
        if (ImGui::Button(T("设置"))) g_settingsOpen = true;
        ImGui::SetCursorScreenPos(ImVec2(dp.x + 140, dp.y));
        ImGui::InvisibleButton("##paneltopdrag", ImVec2(bw - 140 - 34, 32));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemActive()) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            ImVec2 wp2 = ImGui::GetWindowPos();
            ImGui::SetWindowPos(ImVec2(wp2.x + d.x, wp2.y + d.y));
        }
        ImGui::SetCursorScreenPos(ImVec2(dp.x + bw - 30, dp.y + 4));
        if (ImGui::Button("X##panelclose", ImVec2(26, 24))) g_visible = false;
    }
    {
        static int lastCol = -1;
        int c = g_panel.collapsed ? 1 : 0;
        if (c != lastCol) {
            lastCol = c;
            ImVec2 ws = ImGui::GetWindowSize();
            logf("panel: collapsed=%d size=%.0fx%.0f", c, ws.x, ws.y);
        }
    }
    if (g_panel.collapsed) {
        ImGui::End();
        return;
    }
    {   // 记录用户调整后的展开尺寸（收起再展开时恢复）
        ImVec2 cur = ImGui::GetWindowSize();
        if (cur.x > 800 && cur.y > 500) g_panel.expandedSize = cur;
    }
    if (wasExpanding) g_panel.expanding = false;   // 尺寸已应用后才清，避免点击展开当帧被清掉
    collect_rooms(rows, count);
    collect_enums(rows, count);
    compute_filter(rows, count);
    if (g_frn > 1) std::stable_sort(g_fr, g_fr + g_frn, fr_less);   // 2026-12-04：多键排序（表头点击切换）
    // 自动存档：每 4 秒存一次当前筛选组（崩溃/关游戏后下次启动恢复）
    static DWORD lastAuto = 0;
    DWORD nowTick = GetTickCount();
    if (nowTick - lastAuto > 4000) { lastAuto = nowTick; save_presets_to(kAutoPath); }
    ImGui::Checkbox(T("隐藏 0 分"), &g_panel.hideZero);
    ImGui::PushClipRect(ImGui::GetWindowPos(),
        ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(), ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - 40), true);
    draw_conds_panel();
    ImGui::PopClipRect();
    ImGui::SameLine();
    {   // 2026-12-08：左右分界线可拖（左栏宽 g_leftWidth，字体缩放时同步）
        ImGui::InvisibleButton("##splitter", ImVec2(6 * g_uiScale, ImGui::GetContentRegionAvail().y));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsItemActive()) g_leftWidth += ImGui::GetIO().MouseDelta.x;
        if (g_leftWidth < 260 * g_uiScale) g_leftWidth = 260 * g_uiScale;
        float maxw = ImGui::GetWindowWidth() - 320 * g_uiScale;
        if (g_leftWidth > maxw) g_leftWidth = maxw;
        ImGui::SameLine();
    }
    // 移动模式：点游戏画面里的房间（纯 hook：只信 hHU 的 House+0x88）。
    // 2026-12-13：点击瞬间 0x88 可能被清 0（实测），每帧缓存最近一次有效悬停房间，点击时用缓存。
    if (g_moveMode) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        { void* hv = house_hover_room(); if (hv) { g_moveHoverCache = hv; g_moveHoverTick = GetTickCount(); } }
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(g_hwnd, &pt);
        float sx = (float)pt.x, sy = (float)pt.y;
        RECT rc{};
        GetClientRect(g_hwnd, &rc);
        bool outside = sx < 0 || sy < 0 || sx > (float)rc.right || sy > (float)rc.bottom;
        draw_dashed_line(g_moveBtnPos, ImVec2(sx, sy), IM_COL32(255, 120, 120, 230), 3.0f, 12.0f);
        bool ldown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        bool rdown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        bool lclick = ldown && !g_moveWasDown;
        bool rclick = rdown && !g_moveWasRDown;
        g_moveWasDown = ldown;
        g_moveWasRDown = rdown;
        if (rclick) {
            g_moveMode = false;
        } else if (lclick) {
            if (outside) {
                g_moveMode = false;   // 窗口外点击 = 取消
            } else if (ImGui::GetIO().WantCaptureMouse) {
                g_moveMode = false;   // 点在面板上 = 取消
            } else {
                // 纯 hook：hHU 的 House+0x88。用 2 秒内缓存（点击瞬间可能被清 0）。
                void* hov = g_moveHoverCache;
                if (hov && (DWORD)(GetTickCount() - g_moveHoverTick) > 2000) hov = nullptr;
                if (!hov) hov = house_hover_room();
                logf("move_click: hov=%p cache=%p", hov, g_moveHoverCache);
                if (hov) {
                    char csv[2048] = {0};
                    size_t off = 0;
                    for (int i = 0; i < g_frn; i++) {
                        if (!row_selected(i)) continue;
                        off += _snprintf_s(csv + off, sizeof(csv) - off, _TRUNCATE, "%s%d",
                                           off ? "," : "", g_fr[i].key);
                        if (off >= sizeof(csv) - 16) break;
                    }
                    if (off > 0) house_move_request(csv, 0, hov);
                } else {
                    logf("move_click: no hover room (cursor not over a room right now)");
                }
                g_moveMode = false;   // 左键一次就退出
            }
        }
    }
    ImGui::BeginChild("results_child", ImVec2(0, -40), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    draw_results_table();
    ImGui::EndChild();
    // 底部拖动条（贴窗口底，宽度=窗口宽）
    {
        ImVec2 wp = ImGui::GetWindowPos();
        float bw = ImGui::GetWindowWidth() - 16;
        if (bw < 50) bw = 50;
        ImGui::SetCursorScreenPos(ImVec2(wp.x + 8, wp.y + ImGui::GetWindowHeight() - 32));
        ImVec2 dp = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##dragbottom", ImVec2(bw, 32));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemActive()) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            ImVec2 wp2 = ImGui::GetWindowPos();
            ImGui::SetWindowPos(ImVec2(wp2.x + d.x, wp2.y + d.y));
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(dp, ImVec2(dp.x + bw, dp.y + 32), IM_COL32(80, 80, 80, 120));
    }
    ImGui::End();
    draw_set_picker();
}


// 2026-12-04：draw_settings_window 移到 ui_settings.cpp（声明见 overlay_state.h）。

// --- 每帧渲染 -----------------------------------------------------------------

// 2026-12-11：probe.cpp 的托管状态机接口（战斗托管面板用；快照由游戏线程维护）
extern int  host_ui_count();
extern int  host_ui_get(int i, char* name, int cap, int* hp, int* mhp, int* hosted, int* inlist);
extern int  host_ui_get_auto();
extern void host_ui_set_auto(int on);
extern void host_ui_toggle_name(const char* name);

// 战斗托管面板（简化版）：一个总开关 + 每只猫一个勾选（= 名单，勾上即托管）。
static void draw_host_panel() {
    int n = host_ui_count();
    if (n <= 0) return;
    ImGui::SetNextWindowPos(ImVec2(30, 430), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(T("战斗托管"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) { ImGui::End(); return; }
    bool autoOn = host_ui_get_auto() != 0;
    if (ImGui::Checkbox(T("开启托管"), &autoOn)) host_ui_set_auto(autoOn ? 1 : 0);
    ImGui::Separator();
    for (int i = 0; i < n; ++i) {
        char nm[64] = {0};
        int hp = 0, mhp = 0, hosted = 0, inlist = 0;
        if (!host_ui_get(i, nm, sizeof(nm), &hp, &mhp, &hosted, &inlist)) continue;
        ImGui::PushID(i);
        bool l = inlist != 0;
        if (ImGui::Checkbox(nm, &l)) host_ui_toggle_name(nm);
        ImGui::SameLine();
        ImGui::TextDisabled("%d/%d", hp, mhp);
        ImGui::PopID();
    }
    ImGui::End();
}

static void render_frame() {
    // 2026-12-08：字体缩放请求在帧边界应用（上一帧已 Render 完，NewFrame 之前是安全点）。
    if (InterlockedExchange(&g_pendingScaleSet, 0)) apply_ui_scale(g_pendingScale);
    ++g_frames;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // 2026-12-04（带鱼）：面板内显示 ImGui 软件光标；面板外不画 ImGui 光标，让游戏自绘的 SDL 光标露出来。
    // 设置里可切换为「始终游戏光标」。
    ImGui::GetIO().MouseDrawCursor = (g_cursorMode == 1) && ImGui::GetIO().WantCaptureMouse;
    // 一次性诊断：客户区/窗口/GL 视口/ImGui 鼠标坐标，用来直接对齐坐标系
    if (g_frames < 900 && (g_frames % 240) == 0) {
        RECT cr{}, wr{};
        GetClientRect(g_hwnd, &cr);
        GetWindowRect(g_hwnd, &wr);
        POINT cp{}; GetCursorPos(&cp); ScreenToClient(g_hwnd, &cp);
        int vp[4] = {0,0,0,0};
        if (p_glGetIntegerv) p_glGetIntegerv(GL_VIEWPORT_BINDING, vp);
        ImGuiIO& dio = ImGui::GetIO();
        logf("diag: client=%ldx%ld win=(%ld,%ld)-(%ld,%ld) glvp=%d,%d,%dx%d disp=%.0fx%.0f mouse=%.0f,%.0f cpos=%ld,%ld",
             (long)cr.right, (long)cr.bottom, (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom,
             vp[0], vp[1], vp[2], vp[3], dio.DisplaySize.x, dio.DisplaySize.y,
             dio.MousePos.x, dio.MousePos.y, (long)cp.x, (long)cp.y);
    }
    ImGui::NewFrame();
    // 2026-12-09：F8 改用 GetAsyncKeyState 边沿检测，不再依赖 ImGui 消息路径
    //（社区反馈：注入成功但 F8 没反应——按键可能没进 ImGui 的输入链）。
    {
        static bool f8_prev = false;
        bool f8_now = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8_now && !f8_prev) {
            g_visible = !g_visible;
            logf("overlay: F8 (async) toggled visible=%d", (int)g_visible);
        }
        f8_prev = f8_now;
    }
    if ((g_frames % 120) == 1) house_view_refresh();   // 每 2 秒请求一次数据刷新（游戏线程重建）
    if (g_visible) { draw_test_panel(); draw_settings_window(); draw_host_panel(); } else g_panelShown = false;
    // 2026-12-13：面板捕获鼠标（软件光标模式）时隐藏系统光标；面板外/关闭时恢复游戏光标。
    set_sys_cursor_hidden(g_visible && g_panelShown && g_cursorMode == 1 && ImGui::GetIO().WantCaptureMouse);
    ImGui::Render();

    int vp[4] = {0, 0, 0, 0};
    int fbo = 0;
    int pbo = 0;
    if (p_glGetIntegerv) {
        p_glGetIntegerv(GL_VIEWPORT_BINDING, vp);
        p_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
        p_glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    }
    if (p_glBindFramebuffer) p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (p_glBindBuffer) p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    if (p_glBindFramebuffer) p_glBindFramebuffer(GL_FRAMEBUFFER, (unsigned)fbo);
    if (p_glBindBuffer) p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (unsigned)pbo);
    if (p_glViewport && vp[2] > 0 && vp[3] > 0) p_glViewport(vp[0], vp[1], vp[2], vp[3]);
}

// SEH 过滤器：记录崩溃代码与地址（__except 表达式里可以安全调 GetExceptionInformation）。
static int overlay_seh_filter(EXCEPTION_POINTERS* ep) {
    logf("overlay: exception code=0x%08X addr=%p", ep->ExceptionRecord->ExceptionCode,
         (void*)ep->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}

// --- SwapBuffers hook ---------------------------------------------------------
static BOOL WINAPI h_swap(HDC hdc) {
    if (!g_failed) {
        __try {
            if (!g_imgui_ready) {
                ++g_init_tries;
                HWND h = WindowFromDC(hdc);
                if (h && IsWindow(h)) {
                    g_hwnd = h;
                    if (!init_imgui()) {
                        if (g_init_tries >= 3) { g_failed = true; logf("overlay: init failed 3x, disabled"); }
                        __try { ImGui::DestroyContext(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    }
                }
            }
            if (g_imgui_ready) render_frame();
        } __except (overlay_seh_filter(GetExceptionInformation())) {
            g_failed = true;
            logf("overlay: disabled for session");
        }
    }
    return ((fn_swap)g_orig_swap)(hdc);
}

// --- 入口 ---------------------------------------------------------------------
void overlay_init() {
    if (g_iat_hooked) return;
    HMODULE exe = GetModuleHandleA(nullptr);
    void** slot = find_iat_slot(exe, "GDI32.dll", "SwapBuffers");
    if (!slot) {
        logf("overlay: Gdi32!SwapBuffers IAT entry not found (unexpected)");
        return;
    }
    g_orig_swap = (void*)*slot;
    if (!g_orig_swap) {
        logf("overlay: SwapBuffers IAT is null (delay-load?)");
        return;
    }
    DWORD old_prot = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_prot)) {
        logf("overlay: VirtualProtect(slot) failed err=%lu", GetLastError());
        return;
    }
    *slot = (void*)&h_swap;
    DWORD tmp = 0;
    VirtualProtect(slot, sizeof(void*), old_prot, &tmp);
    g_iat_hooked = true;
    logf("overlay: Gdi32!SwapBuffers IAT hooked slot=%p orig=%p", slot, g_orig_swap);
}
