// ability_catalog.cpp — P4f：abilities_catalog.json 的加载与查询。
#include "ability_catalog.h"
#include "mod_path.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "json.h"

namespace {

std::vector<CatalogItem> g_items;
std::unordered_map<std::string, int> g_index;
std::unordered_map<std::string, int> g_mutIndex;   // part:num → items 下标（变异专用）
std::vector<std::string> g_classIds;
std::vector<std::string> g_classZh;
std::vector<std::string> g_classEn;
std::vector<std::vector<std::string>> g_classAct;
std::vector<std::vector<std::string>> g_classPas;
DWORD g_stamp = 0;
bool  g_loaded = false;

void copy_str(char* dst, size_t cap, const std::string& s) {
    if (!cap) return;
    size_t n = s.size();
    if (n >= cap) n = cap - 1;
    memcpy(dst, s.data(), n);
    dst[n] = 0;
}

}  // namespace

int catalog_load(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return 0;
    DWORD stamp = fad.ftLastWriteTime.dwLowDateTime ^ fad.ftLastWriteTime.dwHighDateTime;
    if (stamp == g_stamp && g_loaded) return (int)g_items.size();

    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (16 << 20)) { fclose(f); return 0; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return 0; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = 0;

    JVal root;
    char err[128] = {0};
    if (!json_parse(buf, root, err, sizeof(err))) {
        free(buf);
        return 0;
    }
    free(buf);

    std::vector<CatalogItem> items;
    std::unordered_map<std::string, int> index;
    std::unordered_map<std::string, int> mutIndex;
    std::vector<std::string> classIds, classZh, classEn;
    std::vector<std::vector<std::string>> classAct, classPas;

    if (const JVal* cls = root.get("classes")) {
        for (int i = 0; i < cls->count(); i++) {
            const JVal& c = cls->at(i);
            classIds.emplace_back(c.str("id", ""));
            classZh.emplace_back(c.str("zh", ""));
            classEn.emplace_back(c.str("en", ""));
            std::vector<std::string> ap, pp;
            if (const JVal* a = c.get("act_pool"))
                for (int k = 0; k < a->count(); k++) if (a->at(k).t == JVal::STR) ap.push_back(a->at(k).s);
            if (const JVal* p = c.get("pas_pool"))
                for (int k = 0; k < p->count(); k++) if (p->at(k).t == JVal::STR) pp.push_back(p->at(k).s);
            classAct.push_back(std::move(ap));
            classPas.push_back(std::move(pp));
        }
    }
    if (const JVal* arr = root.get("items")) {
        items.reserve((size_t)arr->count());
        for (int i = 0; i < arr->count(); i++) {
            const JVal& it = arr->at(i);
            std::string id = it.str("id", "");
            if (id.empty()) continue;
            CatalogItem c{};
            copy_str(c.id, sizeof(c.id), id);
            copy_str(c.zh, sizeof(c.zh), it.str("zh", id.c_str()));
            copy_str(c.en, sizeof(c.en), it.str("en", id.c_str()));
            copy_str(c.kind, sizeof(c.kind), it.str("kind", ""));
            copy_str(c.cls, sizeof(c.cls), it.str("cls", ""));
            copy_str(c.part, sizeof(c.part), it.str("part", ""));
            copy_str(c.desc, sizeof(c.desc), it.str("desc", ""));
            copy_str(c.desc2, sizeof(c.desc2), it.str("desc2", ""));
            copy_str(c.en_desc, sizeof(c.en_desc), it.str("en_desc", ""));
            copy_str(c.en_desc2, sizeof(c.en_desc2), it.str("en_desc2", ""));
            c.num = (int)it.num("num", 0);
            c.defect = (int)it.num("defect", 0);
            index[id] = (int)items.size();
            if (!strcmp(c.kind, "mut") && c.part[0])
                mutIndex[std::string(c.part) + ":" + std::to_string(c.num)] = (int)items.size();
            items.push_back(c);
        }
    }

    g_items.swap(items);
    g_index.swap(index);
    g_mutIndex.swap(mutIndex);
    g_classIds.swap(classIds);
    g_classZh.swap(classZh);
    g_classEn.swap(classEn);
    g_classAct.swap(classAct);
    g_classPas.swap(classPas);
    g_stamp = stamp;
    g_loaded = true;
    return (int)g_items.size();
}

const CatalogItem* catalog_items(int* count) {
    if (count) *count = (int)g_items.size();
    return g_items.empty() ? nullptr : g_items.data();
}

const CatalogItem* catalog_find(const char* id) {
    if (!id || !id[0]) return nullptr;
    auto it = g_index.find(id);
    if (it == g_index.end()) return nullptr;
    return &g_items[(size_t)it->second];
}

const CatalogItem* catalog_find_mut(const char* part, int num) {
    if (!part || !part[0] || num <= 0) return nullptr;
    auto it = g_mutIndex.find(std::string(part) + ":" + std::to_string(num));
    if (it == g_mutIndex.end()) return nullptr;
    return &g_items[(size_t)it->second];
}

const char* catalog_zh(const char* id) {
    if (!id) return "";
    const CatalogItem* it = catalog_find(id);
    return (it && it->zh[0]) ? it->zh : id;
}

int catalog_ensure_loaded() {
    return catalog_load(mp("run\\abilities_catalog.json"));
}

int catalog_class_count() {
    return (int)g_classIds.size();
}

const char* catalog_class_id(int i) {
    if (i < 0 || i >= (int)g_classIds.size()) return "";
    return g_classIds[(size_t)i].c_str();
}

const char* catalog_class_zh(int i) {
    if (i < 0 || i >= (int)g_classZh.size()) return "";
    return g_classZh[(size_t)i].c_str();
}

const char* catalog_class_en(int i) {
    if (i < 0 || i >= (int)g_classEn.size()) return "";
    return g_classEn[(size_t)i].c_str();
}

const std::vector<std::string>* catalog_class_pool(int i, bool actives) {
    if (i < 0 || i >= (int)g_classIds.size()) return nullptr;
    return actives ? &g_classAct[(size_t)i] : &g_classPas[(size_t)i];
}
