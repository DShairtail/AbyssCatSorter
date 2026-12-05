#!/usr/bin/env python3
"""house_alive.py -- 从存档区分「家园里活着的猫」和「只留在记录池里的猫」。

2026-11-26 探明：`files.house_state` 是一个记录表——

    [u32 0][u32 N]  然后 N 条：
      u64 cat_key | u32 strlen | u32 0 | str room | 3 x f64 (x, y, 朝向)

N 就是当时家园里的猫数；每条的第一个字段是 `cats` 表的 key（不是房间 id：
四个存档里 N 个 key 全部能在 cats 表里查到，rogue 档的 5 个还和运行时读到的
5 只家园猫（饭墩墩/催化剂/黑恋漆/三花/发条）逐一对上）。
room 是猫在家园的摆放位置（Attic / Floor1_Large / …）；肉鸽档这一栏为空。

用法：
    python tools/house_alive.py [存档路径] [--all] [--json]

默认读 rogue_save/rogue_experiment04.sav 的副本（不锁原文件）。
--all  连"只存在于记录池里的猫"一起列（默认只列家园猫）。
"""
import argparse
import json
import os
import shutil
import sqlite3
import struct

BASE = os.path.dirname(os.path.abspath(__file__))  # 发布包：tools/ 目录
DEFAULT_SAV = None  # 发布包：存档由 house_cats.find_latest_sav() 自动找
TMP = os.path.join(BASE, "tmp", "house_copy.sav")


def _is_name_char(c):
    o = ord(c)
    return (0x20 <= o < 0x7F) or (0xA0 <= o <= 0x24F) or (0x4E00 <= o <= 0x9FFF)


def _ut16_run(b, off):
    """从 off 起读一个 UTF-16LE 名字。

    英文名的**末字符会省略 UTF-16 高位的 0x00**（"Kiefer" 存成 ...69 00 65 00 66
    然后单字节 72），所以末尾只剩 1 字节时按 ASCII 收尾——这是旧实现少读一个字符的根因。
    """
    n = len(b)
    j = off
    ch = []
    while j < n:
        if j + 1 >= n:
            if 0x20 <= b[j] < 0x7F:
                ch.append(chr(b[j]))
            break
        c = int.from_bytes(b[j:j + 2], "little")
        if _is_name_char(chr(c)):
            ch.append(chr(c))
            j += 2
            continue
        if 0x20 <= b[j] < 0x7F:
            ch.append(chr(b[j]))
        break
    return "".join(ch)


def cat_name(b):
    """从 cat blob 里取名字。

    布局（2026-11-26 由 pro 子智能体在 16917 只正常猫上验证 100%）：
        [偏移 4] u32 魔数 0x13E2 · [随机 id 区] · [00][01][00] 名字前导
        · [tag] 高 4 位 = 名字字节数（中文=2×字数；英文末字符省 0x00 故=2×字数-1）
        · tag 高 4 位 == 0xF 时 tag 后还有 1 个扩展字节（名字再 +1 起）
        · 名字 UTF-16LE
    低 4 位（1/2/3/5）不影响长度，不用管。
    """
    pos, limit = 8, min(len(b), 0x80)
    while True:
        a = b.find(b"\x00\x01\x00", pos, limit)
        if a < 0:
            return ""
        tag = b[a + 3] if a + 3 < len(b) else 0
        start = a + 4
        if (tag >> 4) == 0xF:
            start += 1
        s = _ut16_run(b, start)
        if len(s) >= 2:
            return s
        pos = a + 1


def parse_house_state(blob):
    """house_state blob -> [(key, room, x, y, rot)]。格式见文件头注释。"""
    if len(blob) < 8:
        return []
    n = struct.unpack_from("<I", blob, 4)[0]
    off = 8
    rows = []
    for _ in range(n):
        if off + 16 > len(blob):
            break
        key = struct.unpack_from("<Q", blob, off)[0]
        ln = struct.unpack_from("<I", blob, off + 8)[0]
        pad = struct.unpack_from("<I", blob, off + 12)[0]
        off += 16
        room = ""
        if 0 < ln <= 64 and pad == 0 and off + ln <= len(blob):
            raw = blob[off:off + ln]
            if all(0x20 <= c <= 0x7E for c in raw):
                room = raw.decode()
                off += ln
        x = y = rot = 0.0
        if off + 24 <= len(blob):
            x, y, rot = struct.unpack_from("<3d", blob, off)
        off += 24
        rows.append((key, room, round(x, 3), round(y, 3), round(rot, 3)))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sav", nargs="?", default=DEFAULT_SAV)
    ap.add_argument("--all", action="store_true", help="连记录池里的猫一起列")
    ap.add_argument("--json", action="store_true", help="只输出 JSON")
    args = ap.parse_args()

    if not os.path.exists(args.sav):
        raise SystemExit("sav not found: " + args.sav)

    os.makedirs(os.path.dirname(TMP), exist_ok=True)
    shutil.copyfile(args.sav, TMP)
    con = sqlite3.connect(TMP)
    cur = con.cursor()

    blob = None
    try:
        row = cur.execute("select data from files where key='house_state'").fetchone()
        blob = row[0] if row else None
    except sqlite3.Error:
        blob = None
    if blob is None:
        raise SystemExit("no files.house_state in " + args.sav)

    house = parse_house_state(blob)
    alive_keys = {k for k, *_ in house}
    all_cats = [r[0] for r in cur.execute("select key from cats order by key")]
    names = {}
    desc = {}
    for k in all_cats:
        d = cur.execute("select data from cats where key=?", (k,)).fetchone()[0]
        nm = cat_name(d)
        names[k] = nm
        desc[k] = len(d)

    out = {
        "sav": os.path.basename(args.sav),
        "house_state_bytes": len(blob),
        "alive": len(alive_keys),
        "record_pool": len(all_cats),
        "cats": [
            {"key": k, "name": names.get(k, "?"), "room": r, "x": x, "y": y, "rot": rot}
            for (k, r, x, y, rot) in sorted(house)
        ],
        "orphan_room_records": [k for k in alive_keys if k not in names],
    }
    if args.all:
        out["pool_only"] = [
            {"key": k, "name": names[k], "blob_len": desc[k]}
            for k in all_cats if k not in alive_keys
        ]
    if args.json:
        print(json.dumps(out, ensure_ascii=False, indent=1))
        return
    print("# %s" % out["sav"])
    print("存活(house_state) %d / 记录池 %d" % (out["alive"], out["record_pool"]))
    for c in out["cats"]:
        print("  %-6s %-24s %s" % (c["key"], c["room"] or "-", c["name"]))
    if args.all:
        print("— 只在记录池（家谱用） —")
        for c in out["pool_only"]:
            print("  %-6s %-6d %s" % (c["key"], c["blob_len"], c["name"]))


if __name__ == "__main__":
    main()
