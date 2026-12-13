// house_view.h — P4b：家园猫视图（面板数据桥）。
// 运行时字段来自 HouseCat 表 + CatData；双缓冲供 UI 线程安全读取。
#pragma once

struct HouseViewRow {
    int  key;
    char name[64];
    char room[64];
    char equip[5][48];
    char pas[2][48];
    // 2026-12-04：变异改存 catalog id（如 "mouth:1026"），来自 CatData+0x78 条目组。
    // 以往 mut[2][48] 读的是 0x960 的字符串，恒 None——已证伪，删掉。
    char mut_id[14][20];      // entry 0..13；空 = 该部位无变异（或普通外观 id）
    char mut_tex_id[20];      // 整体毛色（texture）变异；空 = 无
    char class_id[32];        // 职业名（CatData+0xC10）；live 计入职业 stat_mods
    int  p1t, p2t;            // passive1 / passive2 档位（house_abilities.json）；live 计入被动 stats
    char act[10][48];         // 主动技能（run/house_abilities.json，离线从存档导出；全量 10 个）
    char dis[2][48];          // 疾病
    int  level;
    int  age_stage;           // 0 幼（年龄=1）/ 1 成 / 2 老（游戏每猫随机赋予的状态）
    int  stats[7];            // str dex con int spd cha lck（base + lvl + inj）
    int  base[7];             // 原始属性（+0x6F0，不含成长/伤残/变异/装备）
    double libido;
    double sexuality;
    double aggression;
    double coi;
    int  has_data;            // 1 = CatData 读到；0 = 只有 HouseCat 表信息
    int  alive;               // 1 活；0 = 在 run/house_dead_keys.txt（存档 flags.dead）里
    int  age_days;            // 显示年龄（= 存档天数 + 1，1-based；游戏抽屉同值）；0 = 无数据
};

#define HOUSE_VIEW_MAX 1024

// 返回当前只读快照（双缓冲，指针在下次重建后失效）；version 变化 = 有新数据。
const HouseViewRow* house_view_data(int* count, int* version);

// 标记需要重建；游戏线程（家园 UI 活跃时）下一帧重建。
void house_view_refresh();

// 请求打开某只猫的抽屉（UI 线程只记 key；游戏线程下一帧执行 select）。0 = 无。
void house_select_request(int key);

// 请求批量移动（UI 线程记录；游戏线程下一帧执行 move_cats）。
// roomPtr 非空时直接把猫移到该房间（悬停房间指针，来自 hHU 的 House+0x88），refKey 忽略。
void house_move_request(const char* keysCsv, int refKey, void* roomPtr = nullptr);

// 当前鼠标悬停的 FurnitureGrid*（House+0x88）；nullptr = 没悬停任何房间。
void* house_hover_room();
