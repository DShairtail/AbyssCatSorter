// ability_catalog.h — P4f：全部可获得技能/被动/疾病/变异的静态目录（id → 中文名/类型/职业）。
#pragma once
#include <string>
#include <vector>

struct CatalogItem {
    char id[64];
    char zh[160];
    char en[160];     // 英文名（2026-12-05，游戏本地化 en）
    char kind[8];    // act / pas / dis / mut
    char cls[32];    // 首个职业 id；疾病/变异为空
    char part[16];   // 变异：部位；其他空
    int  num;        // 变异：数字 id；其他 0
    char desc[1024];  // 描述性文本（已去零宽字符）
    char desc2[1024]; // 升级后描述（技能 {id}2 / 被动 "2" 子块；无则空）
    char en_desc[1024];  // 英文描述
    char en_desc2[1024]; // 英文升级后描述
    int  defect;      // 1 = 先天缺陷（tag birth_defect / passive_pools.birth_defects）
};

// 读 run/abilities_catalog.json（按 mtime 缓存）。返回加载条数，失败返回 0。
int catalog_load(const char* path);

// 全部项（UI 遍历用）。
const CatalogItem* catalog_items(int* count);

// 按 id 查找；找不到返回 nullptr。
const CatalogItem* catalog_find(const char* id);

// 2026-12-04：按（部位类别, 数字 id）查变异条目。
// part 用 catalog 的复数类别名（body/head/tail/legs/eyes/eyebrows/ears/mouth/texture）。
// 判定真实变异必须走这里，不能用 300..900 区间（1.2 有 1026/1029/1500，外观有 1005/1056/1057）。
const CatalogItem* catalog_find_mut(const char* part, int num);

// 显示名：命中返回中文名，否则回落 id 本身（允许 id 为 nullptr → ""）。
const char* catalog_zh(const char* id);

// 启动时加载一次（probe.cpp 调，路径硬编码到 run/）；已加载则直接返回。
int catalog_ensure_loaded();

// 职业表与职业池（预设「所有战士主动」用池，不按 item.cls 过滤，避免漏共享基础技）。
int catalog_class_count();
const char* catalog_class_id(int i);
const char* catalog_class_zh(int i);
const char* catalog_class_en(int i);
// actives=true 取 ability_pool，否则 passive_pool；i 越界返回 nullptr。
const std::vector<std::string>* catalog_class_pool(int i, bool actives);
