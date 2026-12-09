// overlay_state.h — 面板共享状态与接口（2026-12-04 包装化：从 house_overlay.cpp 拆出）。
//
// 分工：
//   house_overlay.cpp   —— 面板绘制（顶栏/底栏/条件面板/结果表/集合选择器/杂项）与渲染挂点
//   overlay_presets.cpp —— 预设/自动存档的 JSON 读写
//   ui_settings.cpp     —— 设置窗口
//
// 状态定义仍留在 house_overlay.cpp（本文件只放类型 + extern），避免拆文件时重复初始化。

#pragma once
#include <string>
#include <vector>
#include "imgui.h"
#include "house_filter.h"   // FilterResult

// 一条筛选条件（数值/枚举/集合/命名集合）。字段语义见 house_overlay.cpp 的 compute_filter。
struct UiCond {
    int field = 0;
    float lo = 0, hi = 40;
    float w_lo = 0.0f, w_hi = 0.0f;   // 双权重：值在区间低端/高端时得到的分数
    int state = 0;            // 0 正常 1 隐藏 2 忽略 3 排除
    int enumKind = 0;         // 0 数值条件 / 1 room / 2 pas / 3 mut / 4 group（集合）/ 5 act / 6 dis / 7 命名集合
    std::string roomValue;    // room；enumKind=7 时存集合名
    std::string setId;        // enumKind=7：引用 house_sets 的集合 id
    std::vector<std::string> picks;   // enum 多选（pas/mut）/ group 成员
    std::vector<float> picks_w;       // group：每个成员的权重
    std::string kind;         // enumKind=4/7：集合条目类型（act/pas/dis/mut；空=按名字猜）
    float wmax = 80.0f;       // 权重滑条的动态上限（自动缩放用）
    bool collapsed = false;
    bool weightsOpen = false; // 集合条件：内层「每项权重」折叠（默认收起）
    float parent_w = 0.0f;    // 集合条件：父级权重（改动覆盖所有子项）
};

// 杂项：固定存在的一组条件（活/死、性欲、近亲、攻击性、生长期、房间、年龄）。
struct MiscEntry {
    int kind;      // 0 alive 1 libido 2 coi 3 aggression 4 stage 5 room 6 age_days
    int state;     // 0 正常 1 隐藏 2 忽略 3 排除
    float lo, hi, w_lo, w_hi;
    int aliveMode; // 0 不变 1 排除死猫 2 只选死猫
    float stage_w[3];   // 生长期：幼/成/老 各自权重
    bool stage[3];
    std::string roomValue;
    bool collapsed;
    float wmax;    // 权重滑条动态上限
};

// 面板状态（折叠/尺寸/排序等，设置窗口和顶栏都从这里读写）。
struct PanelState {
    bool collapsed = true;          // 折叠/展开（进入存档后默认折叠）
    bool autoLoaded = false;        // 是否已读入自动存档
    ImVec2 expandedSize = ImVec2(1150, 670);   // 收起前的展开尺寸（记忆）
    bool expanding = false;         // 展开动画中
    bool hideZero = false;          // 结果表隐藏分数为 0 的猫
};

// 排序键：点击表头切换。默认「分数降 → 年龄升 → 姓名升」，其它键顺延。
enum SortField { SF_SCORE = 0, SF_NAME, SF_ROOM, SF_AGE, SF_AGEDAYS, SF_LIBIDO, SF_SEXUALITY, SF_AGGR, SF_COI, SF_ALIVE };
struct SortKey { int field; bool desc; };

// 全局状态（定义在 house_overlay.cpp）
extern std::vector<UiCond> g_uiConds;
extern std::vector<std::string> g_rooms;
extern std::vector<std::string> g_passives;
extern std::vector<std::string> g_muts;
extern std::vector<std::string> g_actives;
extern std::vector<std::string> g_disorders;
extern MiscEntry g_misc[8];
extern PanelState g_panel;
extern std::vector<SortKey> g_sortKeys;

// 面板设置
extern float g_panelAlpha;   // 不透明度
extern float g_uiScale;      // 字体/UI 缩放（2026-12-08）
extern float g_leftWidth;    // 左栏（条件面板）宽度，可拖分界线（2026-12-08）
void apply_ui_scale(float s);   // 只在帧边界调用（render_frame 开头）
void request_ui_scale(float s); // UI 里请求缩放：下一帧开头应用（避免 draw 中重建字体崩溃）
extern bool g_settingsOpen;  // 设置窗口开关
extern int  g_lang;          // 0=中文（原文） 1=English
void i18n_load(int lang);    // 切换语言并重载翻译表
const char* T(const char* zh);   // 查翻译；中文原文或查不到时返回 zh
extern int g_cursorMode;     // 0=始终游戏光标；1=面板内软件光标（默认）

// 预设路径（定义在 overlay_presets.cpp；DllMain 里 presets_init_paths() 赋值）
extern const char* kPresetPath;   // run/house_presets.json
extern const char* kAutoPath;     // run/house_autosave.json

void presets_init_paths();

// 接口
void save_presets_to(const char* path);
void load_presets_from(const char* path, bool append = false);
void save_presets();
void load_presets();
void draw_settings_window();
