// json.h — 迷你 JSON 解析（P4c/P4f：条件预设与配置）。
// 只支持本工程用到的子集：object/array/string/number/bool/null；不支持转义 Unicode 之外的特性。
#pragma once
#include <string>
#include <vector>
#include <utility>

struct JVal {
    enum T { NUL = 0, BOOL, NUM, STR, ARR, OBJ };
    T t = NUL;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;

    const JVal* get(const char* key) const {
        if (t != OBJ) return nullptr;
        for (auto& kv : o) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    double num(const char* key, double def = 0) const {
        const JVal* v = get(key);
        return (v && v->t == NUM) ? v->n : def;
    }
    const char* str(const char* key, const char* def = "") const {
        const JVal* v = get(key);
        return (v && v->t == STR) ? v->s.c_str() : def;
    }
    bool boolean(const char* key, bool def = false) const {
        const JVal* v = get(key);
        return (v && v->t == BOOL) ? v->b : def;
    }
    int count() const { return t == ARR ? (int)a.size() : 0; }
    const JVal& at(int i) const { return a[(size_t)i]; }
};

// 解析成功返回 true；失败写 err。
bool json_parse(const char* text, JVal& out, char* err, int errcap);
