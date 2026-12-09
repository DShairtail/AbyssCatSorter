// catdata.cpp -- CatData 读取。偏移与发现逻辑来自 CombatRoster（MIT）。
#include "catdata.h"
#include "roster_core.h"
#include <cstring>

namespace mc {

namespace off_cat {
constexpr uintptr_t Cat_Name      = 0x018;  // std::wstring
constexpr uintptr_t Cat_StatsBase = 0x6F0;  // 7 x i32
constexpr uintptr_t Cat_StatsLvl  = 0x70C;
constexpr uintptr_t Cat_StatsInj  = 0x728;
constexpr uintptr_t Cat_Passive0  = 0x910;  // std::string, +0x28 next
constexpr uintptr_t Cat_Mutation0 = 0x960;
constexpr uintptr_t Cat_Equip     = 0x9B0;  // 5 x 0x60
constexpr uintptr_t Equip_Size    = 0x60;
constexpr uintptr_t Equip_Name    = 0x08;
constexpr uintptr_t Cat_Level     = 0xC30;
constexpr uintptr_t Cat_SqlKey    = 0xC48;
constexpr uintptr_t Cat_Coi       = 0xC50;
// 2026-12-03：personality/genetics（G-catdata-fields.md）
constexpr uintptr_t Cat_Libido    = 0xBB8;  // double 0..1
constexpr uintptr_t Cat_Sexuality = 0xBC0;  // double 0..1
constexpr uintptr_t Cat_Aggression= 0xBE8;  // double 0..1
constexpr uintptr_t Cat_AgeStage  = 0xC34;  // int32 0/1/2
constexpr uintptr_t Cat_Birthday  = 0xC38;  // int64 出生日（游戏日）：age = current_day - birthday（2026-12-05 实测）
// 2026-12-04：真实变异在身体部件条目组（mewgenics-mutation.md，2026-11-29 定位；1.2 复验）
constexpr uintptr_t Cat_MutGroup  = 0x78;   // 14 个条目
constexpr uintptr_t Mut_Stride    = 0x54;
constexpr uintptr_t Mut_EntryId   = 0x18;   // 该部位变异/外观 id
constexpr uintptr_t Mut_TexId     = 0x00;   // 条目0 +0x00 = 整体毛色（毛发变异）
constexpr int       Mut_Count     = 14;
}  // namespace off_cat

static int g_catOff = -1;

static bool looks_like_catdata(const void* q) {
    if (!q || ((uintptr_t)q & 7)) return false;
    double coi = -1;
    int64_t key = -1;
    if (!rd(q, off_cat::Cat_Coi, coi) || !(coi >= 0.0 && coi <= 1.0)) return false;
    if (!rd(q, off_cat::Cat_SqlKey, key) || key < 0 || key > (1ll << 40)) return false;
    int32_t base[7];
    if (!rd(q, off_cat::Cat_StatsBase, base)) return false;
    for (int s : base) if (s < 0 || s > 40) return false;
    uint64_t name_size = 0, name_cap = 0;
    if (!rd(q, off_cat::Cat_Name + 0x10, name_size) || !rd(q, off_cat::Cat_Name + 0x18, name_cap)) return false;
    return name_size > 0 && name_size < 64 && name_cap >= 7 && name_cap >= name_size;
}

static void discover(const void* ch) {
    for (uintptr_t o = 0; o < 0x1400; o += 8) {
        if (looks_like_catdata(rdp(ch, o))) {
            g_catOff = (int)o;
            return;
        }
    }
}

const void* cat_of(const void* ch) {
    if (!ch) return nullptr;
    if (g_catOff < 0) discover(ch);
    if (g_catOff < 0) return nullptr;
    const void* q = rdp(ch, (uintptr_t)g_catOff);
    return looks_like_catdata(q) ? q : nullptr;
}

bool is_catdata(const void* q) { return looks_like_catdata(q); }

void read_cat(const void* cat, CatInfo& out) {
    out = CatInfo{};
    read_wstring((const char*)cat + off_cat::Cat_Name, out.name, sizeof(out.name));
    int32_t base[7] = {}, lvl[7] = {}, inj[7] = {};
    rd(cat, off_cat::Cat_StatsBase, base);
    rd(cat, off_cat::Cat_StatsLvl, lvl);
    rd(cat, off_cat::Cat_StatsInj, inj);
    for (int i = 0; i < 7; ++i) out.stats[i] = base[i] + lvl[i] + inj[i];
    for (int i = 0; i < 7; ++i) out.base[i] = base[i];
    for (int i = 0; i < 7; ++i) out.growth[i] = lvl[i];
    for (int i = 0; i < 7; ++i) out.inj[i] = inj[i];
    out.level = (int)rdv<uint32_t>(cat, off_cat::Cat_Level);
    rd(cat, off_cat::Cat_Libido, out.libido);
    rd(cat, off_cat::Cat_Sexuality, out.sexuality);
    rd(cat, off_cat::Cat_Aggression, out.aggression);
    rd(cat, off_cat::Cat_Coi, out.coi);
    // 2026-12-06：NaN/Inf 过滤——面板 Text("%.2f") 遇到非有限浮点会让静态 CRT 的
    // 浮点格式化走 locale 分支并崩（0xc0000005，mewobs.dll movdqa）。先在这里清掉。
    auto sane = [](double v) { return (v == v && v > -1e6 && v < 1e6) ? v : 0.0; };
    out.libido = sane(out.libido);
    out.sexuality = sane(out.sexuality);
    out.aggression = sane(out.aggression);
    out.coi = sane(out.coi);
    rd(cat, off_cat::Cat_AgeStage, out.age_stage);
    rd(cat, off_cat::Cat_Birthday, out.birthday_day);
    for (int i = 0; i < 5; ++i)
        read_string((const char*)cat + off_cat::Cat_Equip + i * off_cat::Equip_Size + off_cat::Equip_Name,
                    out.equip[i], sizeof(out.equip[i]));
    read_string((const char*)cat + off_cat::Cat_Mutation0, out.mut[0], sizeof(out.mut[0]));
    read_string((const char*)cat + off_cat::Cat_Mutation0 + 0x28, out.mut[1], sizeof(out.mut[1]));
    // 2026-12-04：职业名（CatData+0xC10，std::string）——live 计入职业 stat_mods 用。
    read_string((const char*)cat + 0xC10, out.class_name, sizeof(out.class_name));
    read_string((const char*)cat + off_cat::Cat_Passive0, out.pas[0], sizeof(out.pas[0]));
    read_string((const char*)cat + off_cat::Cat_Passive0 + 0x28, out.pas[1], sizeof(out.pas[1]));
    // 2026-12-04：真实变异条目组（14 条）。存原始 id，判定留给上层（catalog 部分+数字查）。
    rd(cat, off_cat::Cat_MutGroup + off_cat::Mut_TexId, out.mut_tex);
    for (int i = 0; i < off_cat::Mut_Count; ++i)
        rd(cat, off_cat::Cat_MutGroup + (uintptr_t)i * off_cat::Mut_Stride + off_cat::Mut_EntryId,
           out.mutp[i]);
    auto clear_none = [](char* s) { if (!strcmp(s, "none") || !strcmp(s, "None")) s[0] = 0; };
    for (auto& e : out.equip) clear_none(e);
    for (auto& m : out.mut) clear_none(m);
    for (auto& p : out.pas) clear_none(p);
}

}  // namespace mc
