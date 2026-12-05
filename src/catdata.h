// catdata.h -- CatData（猫的持久数据）读取，偏移来自 CombatRoster（MIT）
#pragma once
#include <cstddef>
#include <cstdint>

namespace mc {

struct CatInfo {
    char name[64] = {0};
    int  stats[7] = {0};      // str dex con int spd cha lck（base + lvl + inj）
    int  base[7] = {0};       // 原始属性（+0x6F0，不含成长/伤残/变异/装备）
    int  growth[7] = {0};     // +0x70C 永久成长
    int  inj[7] = {0};        // +0x728 伤残
    int  level = 0;
    char class_name[48] = {0};   // +0xC10 职业名（std::string）
    char equip[5][48] = {{0}};   // head face neck weapon trinket
    char mut[2][48] = {{0}};     // 旧字段（读 0x960 字符串，实测恒 None；保留兼容，真实变异见 mutp）
    char pas[2][48] = {{0}};
    // 2026-12-04：真实变异在 CatData+0x78 身体部件条目组（14 条，步长 0x54，条目 +0x18）。
    // 存原始外观 id；判定「是不是变异」交给上层按 catalog（part,num）查——不能再用 300..900 区间：
    // 1.2 存档里有 1026 spider mouth / 1029 spider eye / 1500 rat ears·mouth·tail，
    // 而 1005/1056/1057 是普通外观 id。mutp[k] = -1 表示该部位无变异。
    int  mutp[14] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int  mut_tex = -1;           // 条目0 +0x00（整体毛色/毛发变异 id）
    // 2026-12-03：personality/genetics（偏移见 G-catdata-fields.md）
    double libido = 0;        // +0xBB8 0..1
    double sexuality = 0;     // +0xBC0 0..1（<0.1 straight / >0.9 gay）
    double aggression = 0;    // +0xBE8 0..1
    double coi = 0;           // +0xC50 0..1（近亲系数）
    int    age_stage = 0;     // +0xC34 0=幼 1=成 2=老（老 = 游戏随机赋予的状态）
    int64_t birthday_day = 0; // +0xC38 出生日（游戏日）；age = current_day - birthday_day
};

// Character 里的 CatData* 不是静态偏移，而是第一次见到单位时扫描发现。
const void* cat_of(const void* ch);
void read_cat(const void* cat, CatInfo& out);

// CatData 的结构判据（catdata.cpp 里原来的静态函数）——给「全内存找猫」用。
bool is_catdata(const void* q);

}  // namespace mc
