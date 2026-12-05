// house_filter.cpp — P4c：条件模型与计算引擎（规则见 features/house/FEATURES.md v2）。
#include "house_filter.h"
#include <cstring>
#include <cstdlib>

namespace {

// 2026-12-04：变异按「部位组」计分（游戏里一只猫的变异数 = 9 个部位 + 毛发 = 10）。
// 14 个槽 → 10 组：0 body / 1 head / 2 tail / 3 后腿 / 4 前腿 / 5 眼 / 6 眉 / 7 耳 / 8 嘴 / 9 毛发(texture)。
// 为什么不是按 catalog id 命中一次：catalog 里腿是合并类别（legs），后腿和前腿都落 "legs:322"，
// 但游戏把它们算两个变异；之前命中一次就 break，后腿+前腿只记 1 分（Agony 就是这样少 1 分）。
static const int kMutGroupOfEntry[14] = {0, 1, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8};

// 某个 catalog id 在这只猫上命中的部位组数（毛发算第 9 组；之前 texture 完全没查，每只带毛发变异的猫少 1 分）。
static int mut_hit_groups(const HouseViewRow& r, const char* id) {
    if (!id || !id[0]) return 0;
    bool hit[10] = {};
    for (int k = 0; k < 14; k++)
        if (!strcmp(id, r.mut_id[k])) hit[kMutGroupOfEntry[k]] = true;
    if (!strcmp(id, r.mut_tex_id)) hit[9] = true;
    int n = 0;
    for (int g = 0; g < 10; g++) if (hit[g]) n++;
    return n;
}

// 2026-12-04：catalog id 带类型前缀（act:/pas:/dis:），匹配时去掉前缀再比名字。
// （同名实体在主动/被动下都存在：Shadow / Protection / PowerUp / Smash。）
static const char* strip_kind(const char* id) {
    if (!id) return "";
    const char* c = strchr(id, ':');
    return c ? c + 1 : id;
}

// 2026-12-04：主动技能名匹配。游戏里升级技能名带尾 2（Spin2/BlackMagic2），catalog 只有一级条目，
// 所以 "Xxx2" 视为 "Xxx"（同一技能）。基础攻击（BasicMelee 等）已由 export_catalog.py 补进 catalog。
static bool act_match(const char* had, const char* sel) {
    if (!had || !had[0] || !sel || !sel[0]) return false;
    sel = strip_kind(sel);
    if (!sel[0]) return false;
    if (!strcmp(had, sel)) return true;
    size_t n = strlen(had);
    if (n > 1 && had[n - 1] == '2' && !strncmp(had, sel, n - 1) && !sel[n - 1]) return true;
    return false;
}

bool field_num(const HouseViewRow& r, const char* field, double& out) {
    const char* f = field;
    static const char* names[7] = {"str", "dex", "con", "int", "spd", "cha", "lck"};
    // 原始属性（+0x6F0，不含成长/伤残/变异/装备）
    if (!strncmp(f, "raw.", 4)) {
        const char* g = f + 4;
        for (int i = 0; i < 7; i++)
            if (!strcmp(g, names[i])) { out = (double)r.base[i]; return true; }
        if (!strcmp(g, "all")) {
            double s = 0; for (int i = 0; i < 7; i++) s += r.base[i]; out = s; return true;
        }
        return false;
    }
    if (!strncmp(f, "live.", 5)) f += 5;
    for (int i = 0; i < 7; i++)
        if (!strcmp(f, names[i])) { out = (double)r.stats[i]; return true; }
    if (!strcmp(f, "all") || !strcmp(f, "live.all")) {
        double s = 0; for (int i = 0; i < 7; i++) s += r.stats[i]; out = s; return true;
    }
    if (!strcmp(f, "libido")) { out = r.libido; return true; }
    if (!strcmp(f, "sexuality")) { out = r.sexuality; return true; }
    if (!strcmp(f, "aggression")) { out = r.aggression; return true; }
    if (!strcmp(f, "coi")) { out = r.coi; return true; }
    if (!strcmp(f, "age_stage") || !strcmp(f, "age")) { out = (double)r.age_stage; return true; }
    if (!strcmp(f, "age_days")) { out = (double)r.age_days; return true; }
    if (!strcmp(f, "level")) { out = (double)r.level; return true; }
    if (!strcmp(f, "alive")) { out = (double)r.alive; return true; }
    return false;
}

bool field_str(const HouseViewRow& r, const char* field, std::string& out) {
    if (!strcmp(field, "room")) { out = r.room; return true; }
    if (!strcmp(field, "class")) { out = r.class_id; return true; }   // 2026-12-04：职业已接（CatData+0xC10）
    if (!strcmp(field, "sex")) { out.clear(); return true; }
    if (!strcmp(field, "mark")) { out.clear(); return true; }
    return false;
}

}  // namespace

int house_filter_parse(const JVal& root, FilterCond* out, int maxc) {
    const JVal* conds = root.get("conditions");
    if (!conds || conds->t != JVal::ARR) return -1;
    int n = 0;
    for (int i = 0; i < conds->count() && n < maxc; i++) {
        const JVal& c = conds->at(i);
        if (c.t != JVal::OBJ) return -1;
        FilterCond& fc = out[n];
        fc = FilterCond{};
        fc.kind = c.str("kind");
        fc.field = c.str("field");
        fc.lo = c.num("lo", 0.0);
        fc.hi = c.num("hi", 0.0);
        fc.weight = c.num("weight", 0.0);
        fc.w_lo = c.num("w_lo", fc.weight);
        fc.w_hi = c.num("w_hi", fc.weight);
        fc.only = c.boolean("only", false);
        fc.hidden = c.boolean("hidden", false);
        fc.ignore = c.boolean("ignore", false);
        fc.exclude = !strcmp(c.str("mode", "include"), "exclude");
        if (const JVal* vals = c.get("values")) {
            for (int k = 0; k < vals->count(); k++)
                if (vals->at(k).t == JVal::STR) fc.values.push_back(vals->at(k).s);
        }
        if (const JVal* vals = c.get("vals")) {
            for (int k = 0; k < vals->count(); k++)
                if (vals->at(k).t == JVal::NUM) fc.vals.push_back((int)vals->at(k).n);
        }
        if (const JVal* mem = c.get("members")) {
            for (int k = 0; k < mem->count(); k++)
                if (mem->at(k).t == JVal::STR) fc.members.push_back(mem->at(k).s);
        }
        fc.normal_weight = c.num("normal_weight", fc.weight);
        fc.upgraded_weight = c.num("upgraded_weight", fc.normal_weight);
        n++;
    }
    return n;
}

int house_filter_compute(const HouseViewRow* rows, int n, const FilterCond* conds, int nc,
                         FilterResult* out, int maxout, bool* used_score) {
    // 计分条件 = 非 hidden/ignore/exclude 的条件；只有排除条件时按年龄升序。
    bool any_active = false;
    for (int i = 0; i < nc; i++)
        if (!conds[i].hidden && !conds[i].ignore && !conds[i].exclude) any_active = true;
    if (used_score) *used_score = any_active;

    int outn = 0;
    for (int i = 0; i < n && outn < maxout; i++) {
        const HouseViewRow& r = rows[i];
        double score = 0.0;
        bool excluded = false;
        for (int c = 0; c < nc && !excluded; c++) {
            const FilterCond& fc = conds[c];
            if (fc.hidden || fc.ignore) continue;
            if (fc.kind == "range") {
                double v = 0;
                if (!field_num(r, fc.field.c_str(), v)) continue;
                double lo = fc.lo, hi = fc.hi;
                if (lo > hi) { double t = lo; lo = hi; hi = t; }
                bool in = (v >= lo && v <= hi);
                if (fc.only && !in) { excluded = true; break; }
                if (!in) continue;                         // 区间外 0
                if (fc.exclude) { excluded = true; break; }
                double t = (hi > lo) ? (v - lo) / (hi - lo) : 1.0;
                double w = fc.w_lo + (fc.w_hi - fc.w_lo) * t;   // 双权重线性插值
                score += w;                                // 权重即分数（不乘值）
            } else if (fc.kind == "enum") {
                bool hit = false;
                if (fc.field == "pas") {
                    for (auto& x : fc.values) {
                        if (x.empty()) continue;
                        const char* nm = strip_kind(x.c_str());
                        if (!strcmp(nm, r.pas[0]) || !strcmp(nm, r.pas[1])) { hit = true; break; }
                    }
                } else if (fc.field == "mut") {
                    // 变异：命中 10 个部位组里任意一组即可（含毛发 texture）
                    for (auto& x : fc.values) {
                        if (x.empty()) continue;
                        if (mut_hit_groups(r, x.c_str()) > 0) { hit = true; break; }
                    }
                } else if (fc.field == "act" || fc.field == "dis") {
                    for (auto& x : fc.values) {
                        if (x.empty()) continue;
                        if (fc.field == "act") { for (int k = 0; k < 10; k++) if (act_match(r.act[k], x.c_str())) { hit = true; break; } }
                        else {
                            const char* nm = strip_kind(x.c_str());
                            for (int k = 0; k < 2; k++) if (!strcmp(nm, r.dis[k])) { hit = true; break; }
                        }
                        if (hit) break;
                    }
                } else {
                    std::string v;
                    if (!field_str(r, fc.field.c_str(), v)) continue;
                    for (auto& x : fc.values) if (x == v) { hit = true; break; }
                }
                if (fc.only && !hit) { excluded = true; break; }   // only：只保留命中
                if (!hit) continue;
                if (fc.exclude) { excluded = true; break; }
                score += fc.weight;
            } else if (fc.kind == "valset") {
                double v = 0;
                if (!field_num(r, fc.field.c_str(), v)) continue;
                bool hit = false;
                for (int x : fc.vals) if ((int)v == x) { hit = true; break; }
                if (!hit) continue;
                if (fc.exclude) { excluded = true; break; }
                score += fc.weight;
            } else if (fc.kind == "group") {
                // 集合条件：命中 members 中的任意成员 → 加该成员的权重。
                // 变异按部位组计分：同一 id 命中后腿+前腿两组 = 2 分（游戏里算两个变异）；毛发算第 9 组。
                for (int k = 0; k < (int)fc.members.size(); k++) {
                    const std::string& m = fc.members[k];
                    double w = (k < (int)fc.member_weights.size()) ? fc.member_weights[k] : fc.weight;
                    if (fc.field == "pas") {
                        const char* nm = strip_kind(m.c_str());
                        if (!strcmp(nm, r.pas[0]) || !strcmp(nm, r.pas[1])) score += w;
                    } else if (fc.field == "mut") {
                        score += w * mut_hit_groups(r, m.c_str());
                    } else if (fc.field == "act") {
                        // 同一技能只算 1 分：基础版+升级版（PowerUp/PowerUp2）是同一技能两条槽，
                        // 游戏技能栏合并显示一个。act_match 已做 Xxx2→Xxx 归一化。
                        for (int t = 0; t < 10; t++) if (act_match(r.act[t], m.c_str())) { score += w; break; }
                    } else if (fc.field == "dis") {
                        const char* nm = strip_kind(m.c_str());
                        for (int t = 0; t < 2; t++) if (!strcmp(nm, r.dis[t])) { score += w; break; }
                    }
                }
            }
        }
        if (excluded) continue;
        FilterResult& fr = out[outn++];
        fr.key = r.key;
        strncpy_s(fr.name, r.name, _TRUNCATE);
        strncpy_s(fr.room, r.room, _TRUNCATE);
        fr.score = score;
        fr.age_stage = r.age_stage;
        for (int k = 0; k < 7; k++) fr.stats[k] = r.stats[k];
        for (int k = 0; k < 7; k++) fr.base[k] = r.base[k];
        fr.libido = r.libido;
        fr.sexuality = r.sexuality;
        fr.aggression = r.aggression;
        fr.coi = r.coi;
        fr.alive = r.alive;
        fr.age_days = r.age_days;
    }

    // 排序：有计分条件 → score 降序；同分（或无条件）→ 年龄升序（age_days，缺数据用 age_stage），再按名字。
    auto age_cmp = [](const FilterResult& a, const FilterResult& b) {
        int aa = a.age_days > 0 ? a.age_days : 100000;
        int bb = b.age_days > 0 ? b.age_days : 100000;
        if (aa != bb) return aa < bb;
        if (a.age_stage != b.age_stage) return a.age_stage < b.age_stage;
        return strcmp(a.name, b.name) < 0;
    };
    auto before = [&](const FilterResult& a, const FilterResult& b) {
        if (a.score != b.score) return a.score > b.score;
        return age_cmp(a, b);
    };
    for (int i = 1; i < outn; i++) {
        FilterResult cur = out[i];
        int j = i - 1;
        while (j >= 0 && before(cur, out[j])) {
            out[j + 1] = out[j];
            --j;
        }
        out[j + 1] = cur;
    }
    return outn;
}
