// house_filter.h — P4c：条件模型与计算引擎（与 cat_filter.py 对齐）。
#pragma once
#include <string>
#include <vector>
#include "house_view.h"
#include "json.h"

struct FilterCond {
    std::string kind;      // range / enum / group / valset
    std::string field;     // live.str / libido / coi / age / room / class ...
    double lo = 0, hi = 0;
    double weight = 0;
    double w_lo = 0, w_hi = 0;         // 双权重：区间低端/高端的权重（缺省 = weight）
    bool only = false;                 // only：区间外剔除（只保留命中）
    std::vector<std::string> values;   // enum
    std::vector<int> vals;             // valset（数值集合）
    std::vector<std::string> members;  // group
    std::vector<double> member_weights; // group：每个成员命中时的分数（与 members 对齐）
    double normal_weight = 0, upgraded_weight = 0;
    bool hidden = false, ignore = false, exclude = false;
};

struct FilterResult {
    int  key;
    char name[64];
    char room[64];
    double score;
    int  age_stage;
    int  stats[7];
    int  base[7];
    double libido;
    double sexuality;
    double aggression;
    double coi;
    int  alive;
    int  age_days;
};

// 从 {"conditions":[...]} 解析；返回解析到的条件数，失败 -1。
int house_filter_parse(const JVal& root, FilterCond* out, int maxc);

// 计算并排序（score 降序，同分 age_stage 升序；无 Active 条件时按 age_stage 升序）。
// 返回输出条数。used_score=false 表示没有任何计分条件（默认年龄排序）。
int house_filter_compute(const HouseViewRow* rows, int n, const FilterCond* conds, int nc,
                         FilterResult* out, int maxout, bool* used_score);
