// house_sets.h — P4f：命名能力集合（预设 = builtin，导出/存下的 = user）。
#pragma once
#include <string>
#include <vector>

struct AbilitySet {
    std::string id;       // "builtin:act_all" / "user:测试战士"
    std::string name;     // 显示名
    std::string kind;     // act / pas / dis / mut
    std::vector<std::string> members;
    bool builtin = false;
};

// 生成内置预设并读回用户集合（run/ability_sets.json）。可重复调用，第二次直接返回。
void sets_init();

int sets_count();
const AbilitySet* sets_at(int i);
const AbilitySet* sets_find(const char* id);

// 新增用户集合（重名自动加后缀），写盘并返回索引；失败返回 -1。
int sets_add_user(const char* name, const char* kind, const std::vector<std::string>& members);

// 只写用户集合（内置不落盘）。
void sets_save();

// 删除用户集合（内置拒绝）；成功返回 true。
bool sets_remove(const char* id);
