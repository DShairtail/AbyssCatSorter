#!/usr/bin/env python3
"""house_cats.py -- 家园猫全景：存档（存活猫 key + 房间 + 名字）⊕ 属性。

两种模式：
  默认（运行时）：存档 house_state + 名字 ⊕ 运行时 CatData（先跑一次 __snap__，游戏要开着）
  --offline    ：纯存档读（sav_blob）：名字/属性/装备/能力/变异/生日都从 cats blob 解，**游戏没开也能跑**

2026-12-01 建；2026-12-02 加 --offline（吸收 Mewgenics_Patcher_Nexus 的 blob 解析）。

桥梁（运行时模式）：运行时 CatData 的 sqlkey（+0xC48）== 存档 cats 表 key。

用法：
    python house_cats.py [存档路径] [--json]                # 运行时模式
    python house_cats.py [存档路径] --offline [--json]      # 离线模式（推荐，无依赖）

产物：每只存活猫的 key / 名字 / 房间 / base（离线还有装备/能力/变异/生日）。
"""
import argparse
import json
import os
import shutil
import sqlite3
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from house_alive import parse_house_state, cat_name
import sav_blob as SB

# 发布包：脚本目录；存档自动找（%APPDATA%\Glaiel Games\Mewgenics\<steamid>\saves\*.sav 最新）
BASE = os.path.dirname(os.path.abspath(__file__))
TMP = os.path.join(BASE, "tmp", "house_copy.sav")


def find_latest_sav():
    root = os.path.expandvars(r"%APPDATA%\Glaiel Games\Mewgenics")
    best = None
    for dirpath, _dirs, files in os.walk(root):
        for fn in files:
            if fn.lower().endswith(".sav") and "campaign" in fn.lower():
                p = os.path.join(dirpath, fn)
                m = os.path.getmtime(p)
                if best is None or m > best[0]:
                    best = (m, p)
    return best[1] if best else None


DEFAULT_SAV = find_latest_sav()


def read_sav(sav):
    """读存档：存活猫 [(key, room, x, y, rot)] + 名字 {key: name} + 原始 blob {key: bytes}。"""
    os.makedirs(os.path.dirname(TMP), exist_ok=True)
    shutil.copyfile(sav, TMP)
    con = sqlite3.connect(TMP)
    cur = con.cursor()
    blob = cur.execute("select data from files where key='house_state'").fetchone()
    if not blob:
        raise SystemExit("no files.house_state in " + sav)
    house = parse_house_state(blob[0])
    alive_keys = [k for k, *_ in house]
    names = {}
    blobs = {}
    for k in alive_keys:
        d = cur.execute("select data from cats where key=?", (k,)).fetchone()
        if d:
            blobs[k] = bytes(d[0])
            names[k] = cat_name(d[0])
        else:
            names[k] = "?"
    con.close()
    return house, names, blobs


def read_runtime():
    """读运行时：__snap__ 产出的 cats.json 里每只猫的 sqlkey + 属性。失败返回 None。"""
    pid, h = CM.find_proc()
    if not h:
        return None
    cats_path = os.path.join(BASE, "run", "cats.json")
    if not os.path.exists(cats_path):
        return None
    data = json.load(open(cats_path, encoding="utf-8"))
    rows = {}
    for c in data.get("cats") or []:
        addr = int(str(c.get("obj") or "0"), 16)
        if not addr:
            continue
        r = CM.read_cat(h, addr)
        if r:
            rows[r["sqlkey"]] = r
    CM.A.kernel32.CloseHandle(h)
    return rows


def offline_rows(house, names, blobs):
    """纯存档：对每只存活猫解 blob 并解析字段；名字以 blob 解析结果为准。"""
    rows = []
    for key, room, x, y, rot in sorted(house):
        row = {"key": key, "name": names.get(key, "?"), "room": room,
               "x": x, "y": y, "rot": rot, "source": "offline"}
        b = blobs.get(key)
        if b:
            try:
                dec, variant = SB.unwrap(b)
                c = SB.parse_cat(dec)
                if c["name"]:
                    row["name"] = c["name"]
                row["base"] = c["stats"]
                row["class"] = c["class"]
                row["birthday_day"] = c["birthday_day"]
                row["equipment"] = c["equipment"]
                row["abilities"] = c["abilities"]
                mut = c["mutations"] or {}
                row["mutations"] = [(SB.MUT_SLOT_NAMES.get(i, str(i)), v, "")
                                    for i, v in (mut.get("slots") or {}).items() if v >= 300]
                row["mut_coat"] = mut.get("coat")
                row["blob_variant"] = variant
            except Exception as e:
                row["error"] = str(e)
        rows.append(row)
    return rows


def main():
    ap = argparse.ArgumentParser(description="家园猫全景（运行时或 --offline 纯存档）")
    ap.add_argument("sav", nargs="?", default=DEFAULT_SAV)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--offline", action="store_true", help="纯存档读（不依赖游戏/__snap__）")
    args = ap.parse_args()

    if not os.path.exists(args.sav):
        raise SystemExit("sav not found: " + args.sav)

    house, names, blobs = read_sav(args.sav)

    if args.offline:
        cats = offline_rows(house, names, blobs)
        out = {
            "sav": os.path.basename(args.sav),
            "alive": len(cats),
            "runtime": "offline",
            "cats": cats,
        }
        if args.json:
            print(json.dumps(out, ensure_ascii=False, indent=1))
        else:
            print("# %s  存活 %d 只  离线模式" % (out["sav"], out["alive"]))
            for c in cats:
                print("  [%s] %-16s %-16s 职=%s" % (c["key"], c["name"], c["room"] or "-", c.get("class") or "-"))
                if c.get("base"):
                    print("        base %s" % " ".join("%s%d" % (k, v) for k, v in c["base"].items()))
                eq = c.get("equipment") or {}
                eqs = [f"{k}={v}" for k, v in eq.items() if v]
                print("        装备 %s" % (", ".join(eqs) or "无"))
                if c.get("mutations"):
                    print("        变异 %s" % ", ".join("%s#%d" % (p, i) for p, i, _ in c["mutations"]))
                ab = c.get("abilities") or {}
                if ab:
                    print("        能力 %s p1=%s" % (ab.get("actives"), ab.get("passive1")))
                if c.get("error"):
                    print("        ERROR %s" % c["error"])
        return

    rt = read_runtime()
    cats = []
    for key, room, x, y, rot in sorted(house):
        row = {"key": key, "name": names.get(key, "?"), "room": room,
               "x": x, "y": y, "rot": rot, "source": "runtime"}
        if rt and key in rt:
            r = rt[key]
            row["base"] = r["base"]
            row["live"] = r["live"]
            row["class"] = r["class"]
            row["mutations"] = [(m["part"], m["id"], m["name"]) for m in r["mutations"]]
            row["equip"] = [e["name"] for e in r["equip"] if e.get("name")]
        cats.append(row)

    out = {
        "sav": os.path.basename(args.sav),
        "alive": len(cats),
        "runtime": "ok" if rt else "missing（游戏未运行 / 未 __snap__；可加 --offline）",
        "cats": cats,
    }
    if args.json:
        print(json.dumps(out, ensure_ascii=False, indent=1))
        return

    print("# %s  存活 %d 只  运行时=%s" % (out["sav"], out["alive"], out["runtime"]))
    for c in cats:
        name = c["name"]
        room = c["room"] or "-"
        if "base" in c:
            base = " ".join("%s%d" % (k, v) for k, v in c["base"].items())
            mut = ", ".join("%s#%d(%s)" % (p, i, n) for p, i, n in c["mutations"]) or "无"
            print("  [%s] %-16s %-16s 职=%s" % (c["key"], name, room, c["class"]))
            print("        base %s" % base)
            if "live" in c:
                print("        live %s" % " ".join("%s%d" % (k, v) for k, v in c["live"].items()))
            print("        变异 %s" % mut)
        else:
            print("  [%s] %-16s %-16s  （属性待运行时，或加 --offline）" % (c["key"], name, room))


if __name__ == "__main__":
    main()
