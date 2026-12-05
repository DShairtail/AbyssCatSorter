// house_sets.cpp — P4f：命名能力集合。内置预设从 catalog 生成；用户集合读写 run/ability_sets.json。
#include "house_sets.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ability_catalog.h"
#include "json.h"
#include "mod_path.h"

namespace {

// 2026-12-04 mod 化：路径相对 dll 目录（懒初始化，避免 DllMain 前的静态初始化问题）
const char* sets_path() {
    static const char* p = nullptr;
    if (!p) p = mp_dup("run\\ability_sets.json");
    return p;
}

std::vector<AbilitySet> g_sets;
bool g_inited = false;

std::string esc(const std::string& s) {
    std::string o;
    for (char ch : s) {
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (ch == '\n') o += "\\n";
        else o += ch;
    }
    return o;
}

void add_builtin(const char* id, const char* name, const char* kind,
                 const std::vector<std::string>& members) {
    AbilitySet s;
    s.id = id;
    s.name = name;
    s.kind = kind;
    s.members = members;
    s.builtin = true;
    g_sets.push_back(std::move(s));
}

void build_builtin() {
    int n = 0;
    const CatalogItem* items = catalog_items(&n);
    static const char* kKinds[4] = {"act", "pas", "dis", "mut"};
    static const char* kAllNames[4] = {"所有主动技能", "所有被动", "所有疾病", "所有变异"};
    static const char* kAllIds[4] = {"builtin:act_all", "builtin:pas_all", "builtin:dis_all", "builtin:mut_all"};
    for (int k = 0; k < 4; k++) {
        std::vector<std::string> mem;
        for (int i = 0; i < n; i++) if (!strcmp(items[i].kind, kKinds[k])) mem.emplace_back(items[i].id);
        if (!mem.empty()) add_builtin(kAllIds[k], kAllNames[k], kKinds[k], mem);
    }
    for (int ci = 0; ci < catalog_class_count(); ci++) {
        for (int act = 0; act < 2; act++) {
            // act==0 → ability_pool（主动）；act==1 → passive_pool（被动）
            const std::vector<std::string>* pool = catalog_class_pool(ci, act == 0);
            if (!pool || pool->empty()) continue;
            std::string kind = act ? "pas" : "act";
            std::string name = std::string(catalog_class_zh(ci)) + (act ? "被动" : "主动");
            std::string id = std::string("builtin:") + kind + ":" + catalog_class_id(ci);
            add_builtin(id.c_str(), name.c_str(), kind.c_str(), *pool);
        }
    }
}

void load_user() {
    FILE* f = nullptr;
    if (fopen_s(&f, sets_path(), "r") != 0 || !f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (4 << 20)) { fclose(f); return; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    JVal root;
    char err[128] = {0};
    if (json_parse(buf, root, err, sizeof(err))) {
        if (const JVal* arr = root.get("sets")) {
            for (int i = 0; i < arr->count(); i++) {
                const JVal& j = arr->at(i);
                AbilitySet s;
                s.id = j.str("id", "");
                s.name = j.str("name", "");
                s.kind = j.str("kind", "");
                s.builtin = false;
                if (const JVal* m = j.get("members"))
                    for (int k = 0; k < m->count(); k++) if (m->at(k).t == JVal::STR) s.members.push_back(m->at(k).s);
                if (!s.id.empty() && !s.name.empty()) g_sets.push_back(std::move(s));
            }
        }
    }
    free(buf);
}

}  // namespace

void sets_init() {
    if (g_inited) return;
    g_sets.clear();
    build_builtin();
    load_user();
    g_inited = true;
}

int sets_count() { return (int)g_sets.size(); }

const AbilitySet* sets_at(int i) {
    if (i < 0 || i >= (int)g_sets.size()) return nullptr;
    return &g_sets[(size_t)i];
}

const AbilitySet* sets_find(const char* id) {
    if (!id) return nullptr;
    for (auto& s : g_sets) if (s.id == id) return &s;
    return nullptr;
}

int sets_add_user(const char* name, const char* kind, const std::vector<std::string>& members) {
    if (!name || !name[0]) return -1;
    sets_init();
    std::string base = name;
    std::string id = "user:" + base;
    int dup = 2;
    while (sets_find(id.c_str())) {
        id = "user:" + base + " #" + std::to_string(dup);
        dup++;
    }
    AbilitySet s;
    s.id = id;
    s.name = base;
    s.kind = kind ? kind : "";
    s.members = members;
    s.builtin = false;
    g_sets.push_back(std::move(s));
    sets_save();
    return (int)g_sets.size() - 1;
}

bool sets_remove(const char* id) {
    for (auto it = g_sets.begin(); it != g_sets.end(); ++it) {
        if (it->id == id && !it->builtin) {
            g_sets.erase(it);
            sets_save();
            return true;
        }
    }
    return false;
}

void sets_save() {
    std::string out = "{\n \"sets\": [\n";
    bool first = true;
    for (auto& s : g_sets) {
        if (s.builtin) continue;
        if (!first) out += ",\n";
        first = false;
        out += "  {\"id\": \"" + esc(s.id) + "\", \"name\": \"" + esc(s.name) +
               "\", \"kind\": \"" + esc(s.kind) + "\", \"members\": [";
        for (size_t i = 0; i < s.members.size(); i++) {
            if (i) out += ", ";
            out += "\"" + esc(s.members[i]) + "\"";
        }
        out += "]}";
    }
    out += "\n ]\n}\n";
    std::string tmp = std::string(sets_path()) + ".tmp";
    FILE* f = nullptr;
    if (fopen_s(&f, tmp.c_str(), "w") == 0 && f) {
        fwrite(out.data(), 1, out.size(), f);
        fclose(f);
        MoveFileExA(tmp.c_str(), sets_path(), MOVEFILE_REPLACE_EXISTING);
    }
}
