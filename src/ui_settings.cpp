// ui_settings.cpp — 设置窗口（2026-12-04 包装化：从 house_overlay.cpp 拆出；2026-12-05 i18n）。
//
// 新设置项统一加在 overlay_state.h 的 g_* 变量 + 这里，不再散落在顶栏/面板里。

#include "overlay_state.h"
#include "imgui.h"
#include <cmath>
#include <string>

// 2026-12-13：数据刷新（probe.cpp 实现）——从最新存档重导 house_abilities.json。
extern void refresh_abilities_from_save();

// 2026-12-04：设置窗口（带鱼：主界面加设置按钮，把不透明度等设置收进来）。
void draw_settings_window() {
    if (!g_settingsOpen) return;
    ImGui::SetNextWindowSize(ImVec2(400, 0), ImGuiCond_FirstUseEver);
    bool open = true;
    std::string title = std::string(T("设置")) + "##mewobs";
    if (ImGui::Begin(title.c_str(), &open)) {
        ImGui::TextDisabled(T("面板"));
        ImGui::SliderFloat(T("不透明度"), &g_panelAlpha, 0.2f, 1.0f, "%.2f");
        ImGui::Separator();
        ImGui::TextDisabled("语言 / Language");
        static int s_lang = 0;
        if (s_lang != g_lang) s_lang = g_lang;
        const char* langs[] = {"中文", "English"};
        if (ImGui::Combo("##lang", &s_lang, langs, 2)) i18n_load(s_lang);
        ImGui::Separator();
        // 2026-12-08：字体大小（带鱼要求）——按档位重建字体，样式与面板尺寸同步缩放。
        ImGui::TextDisabled("字体大小 / Font size");
        static const char* fontLabels[] = {"小 90%", "标准 100%", "大 125%", "特大 150%"};
        static const float fontVals[] = {0.9f, 1.0f, 1.25f, 1.5f};
        int curFont = 1;
        for (int i = 0; i < 4; i++) if (fabsf(g_uiScale - fontVals[i]) < 0.01f) { curFont = i; break; }
        ImGui::SetNextItemWidth(160 * g_uiScale);
        if (ImGui::Combo("##fontsize", &curFont, fontLabels, 4)) request_ui_scale(fontVals[curFont]);
        ImGui::Separator();
        ImGui::TextDisabled(T("光标"));
        bool cursorInPanel = (g_cursorMode == 1);
        if (ImGui::Checkbox(T("面板内显示软件光标"), &cursorInPanel)) g_cursorMode = cursorInPanel ? 1 : 0;
        ImGui::TextDisabled(T("面板外始终显示游戏光标（游戏自绘，不受此开关影响）。"));
        ImGui::Separator();
        ImGui::TextDisabled(T("数据"));
        if (ImGui::Button(T("刷新数据（从存档重读猫数据）"))) refresh_abilities_from_save();
        ImGui::TextDisabled(T("换档或猫学了新技能后点一次；只读存档，不写存档。"));
        ImGui::Separator();
        if (ImGui::Button(T("恢复默认"))) {
            g_panelAlpha = 1.0f;
            g_cursorMode = 1;
        }
    }
    ImGui::End();
    if (!open) g_settingsOpen = false;
}
