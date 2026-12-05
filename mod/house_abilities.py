#!/usr/bin/env python3
"""house_abilities.py -- 从存档生成 run/house_abilities.json（每只存活猫的主动技能/被动/疾病）。

离线（游戏不用开），与 house_dead_keys/house_age_keys 同一套「存档导出」模式：
  { "<sqlkey>": { "act": ["DefaultMove", ...], "pas": ["Harpooner"], "dis": ["WilliamsSyndrome"] } }

用法: python house_abilities.py [存档路径] [--json]
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import house_cats as HC
import sav_blob as SB

BASE = HC.BASE
_ROOT = os.path.dirname(BASE)   # 发布包根（tools/ 上一级）
OUT = os.path.join(_ROOT, "mewobs_mod", "run", "house_abilities.json")


def clean_name(x):
    if isinstance(x, dict):
        x = x.get("id")
    if not isinstance(x, str) or not x or x.lower() == "none":
        return None
    return x


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sav", nargs="?", default=HC.DEFAULT_SAV)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    sav = a.sav
    house, names, blobs = HC.read_sav(sav)
    out = {}
    for key, room, *_ in house:
        b = blobs.get(key)
        if not b:
            continue
        try:
            dec, _ = SB.unwrap(b)
            c = SB.parse_cat(dec)
        except Exception as e:
            print("parse fail key=%s: %s" % (key, e), file=sys.stderr)
            continue
        ab = c.get("abilities") or {}
        act = [x for x in (ab.get("actives") or []) if clean_name(x)]
        pas = [x for x in (clean_name(ab.get("passive1")), clean_name(ab.get("passive2"))) if x]
        dis = [x for x in (clean_name(ab.get("disorder1")), clean_name(ab.get("disorder2"))) if x]
        # 2026-12-04：被动档位（live 计算要按 tier 取 stats；游戏 CatData 只存名字不存档位）
        p2 = ab.get("passive2") or {}
        out[str(key)] = {
            "act": act,
            "pas": pas,
            "dis": dis,
            "p1t": int(ab.get("passive1_tier") or 0),
            "p2t": int((p2.get("tier") if isinstance(p2, dict) else 0) or 0),
        }
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False)
    print("wrote %s: %d cats" % (a.out, len(out)))
    # 汇总一下类别集合，方便看
    acts = sorted({x for v in out.values() for x in v["act"]})
    pas = sorted({x for v in out.values() for x in v["pas"]})
    dis = sorted({x for v in out.values() for x in v["dis"]})
    print("actives(%d): %s" % (len(acts), ", ".join(acts[:20])))
    print("passives(%d): %s" % (len(pas), ", ".join(pas[:20])))
    print("disorders(%d): %s" % (len(dis), ", ".join(dis[:20])))


if __name__ == "__main__":
    main()
