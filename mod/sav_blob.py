#!/usr/bin/env python3
"""sav_blob.py — 离线读 Mewgenics 存档里的 cats blob（不依赖游戏运行、不依赖 lz4 包）。

来源：2026-12-02 读 `Mewgenics_Patcher_Nexus`（Nexus mod）的 `mewgenics_patcher.py`，
格式与偏移在该文件里逐段有注释（行号见 notes/mewgenics/mewgenics-mod-new-20261202.md §2）。
本机实测（steamcampaign03.sav）：[u32 解压后长度][LZ4 block] 解压后，名字 @0x14、属性 @0x1C8 命中。

用法：
  python sav_blob.py                 # 最新存档，所有猫，人读
  python sav_blob.py --json          # 机器读
  python sav_blob.py --sav <路径>
  python sav_blob.py --selftest      # 不依赖游戏/存档：LZ4 解压器往返 + 若默认存档存在则解析校验
  python sav_blob.py --head          # 只列前 3 只

结构（解压后，byte offset）：
  0x00 u32（0x13，含义待核） / 0x04 u64 随机 id / 0x0C u32 名字长度（旧版可能在 0x10）
  0x14 名字 UTF-16LE
  名字末尾 +8/+12 两个 u16 性别（0=Male,1=Female,2=Ditto）
  name_end+0x10 u16 flags（retired 0x2 / dead 0x20 / donated 0x4000）；+0x20E 死亡标记
  7×i32 属性：期望 0x1CC，±0x140 窗口内搜（值 1..7，离期望越近越优）
  装备：块头 u32=1,u32=5；5 槽 [Hat,Glasses,Necklace,Weapon,Trinket]；空槽 00 05 00 00 00
  能力：DefaultMove 开头的 u64 字符串 run（≥11 条）+ u32 Passive1 档位 + 3 条 [u64 len][id][u32 tier]
  变异：16B 表头 + 14×20B（u32 slot_id @+0, u32 coat_id_or_0 @+4）；<300 = 未变异
  生日/职业：blob 末段 <u64 len><ASCII> 职业名，其后 +12B i64 birthday，再后 i64=-1
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sqlite3
import struct
import sys
from pathlib import Path

SEX_MAP = {0: "Male", 1: "Female", 2: "Ditto"}
EQUIP_SLOTS = ["Hat", "Glasses", "Necklace", "Weapon", "Trinket"]
STAT_NAMES = ["STR", "DEX", "CON", "INT", "SPD", "CHA", "LUCK"]
MUT_SLOT_NAMES = {
    1: "Body", 2: "Head", 3: "Tail", 4: "RearLeg_L", 5: "RearLeg_R",
    6: "FrontLeg_L", 7: "FrontLeg_R", 8: "Eye_L", 9: "Eye_R",
    10: "Brow_L", 11: "Brow_R", 12: "Ear_L", 13: "Ear_R", 14: "Mouth",
}
EMPTY_SLOT = b"\x00\x05\x00\x00\x00"
EQUIP_HDR = b"\x01\x00\x00\x00\x05\x00\x00\x00"


# ------------------------- LZ4 block（纯 Python，无依赖） -------------------------

def lz4_decompress(src: bytes, out_len: int | None = None) -> bytes:
    """LZ4 block 格式解压。out_len 给定时校验长度（Mewgenics 的 blob 带 uncompress_len）。"""
    dst = bytearray()
    i, n = 0, len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                if i >= n:
                    raise ValueError("truncated literal length")
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        if i + lit > n:
            raise ValueError("truncated literals")
        dst += src[i:i + lit]
        i += lit
        if i >= n:
            break
        if i + 2 > n:
            raise ValueError("truncated match offset")
        off = src[i] | (src[i + 1] << 8)
        i += 2
        if off == 0 or off > len(dst):
            raise ValueError("bad match offset")
        mlen = token & 0xF
        if mlen == 15:
            while True:
                if i >= n:
                    raise ValueError("truncated match length")
                b = src[i]
                i += 1
                mlen += b
                if b != 255:
                    break
        mlen += 4
        start = len(dst) - off
        for _ in range(mlen):
            dst.append(dst[start])
            start += 1
    if out_len is not None and len(dst) != out_len:
        raise ValueError(f"len {len(dst)} != {out_len}")
    return bytes(dst)


def unwrap(data: bytes) -> tuple[bytes, str]:
    """存档 blob 封装 → (解压后 bytes, variant)。变体 A：u32 长度 + stream；B：u32 长度 + u32 压缩长 + stream。"""
    if len(data) < 4:
        raise ValueError("blob too small")
    uncomp = struct.unpack_from("<I", data, 0)[0]
    if len(data) >= 8:
        comp = struct.unpack_from("<I", data, 4)[0]
        if 0 < comp <= len(data) - 8:
            try:
                return lz4_decompress(data[8:8 + comp], uncomp), "B"
            except Exception:
                pass
    return lz4_decompress(data[4:], uncomp), "A"


# ------------------------- 小工具 -------------------------

def _u16(b: bytes, o: int) -> int:
    return struct.unpack_from("<H", b, o)[0]


def _u32(b: bytes, o: int) -> int:
    return struct.unpack_from("<I", b, o)[0]


def _u64(b: bytes, o: int) -> int:
    return struct.unpack_from("<Q", b, o)[0]


def _i64(b: bytes, o: int) -> int:
    return struct.unpack_from("<q", b, o)[0]


def _ascii_ident(sb: bytes) -> bool:
    return bool(sb) and bool(re.fullmatch(rb"[A-Za-z_][A-Za-z0-9_]*", sb))


# ------------------------- 字段解析 -------------------------

def detect_name_sex(dec: bytes):
    """返回 (name, sex, name_end_raw)。name_len 在 0x0C 或 0x10（两处都试，取分高）。"""
    best = None
    for off_len in (0x0C, 0x10):
        if off_len + 4 > len(dec):
            continue
        nl = _u32(dec, off_len)
        if not (0 <= nl <= 128):
            continue
        end = 0x14 + nl * 2
        if end > len(dec):
            continue
        name = dec[0x14:end].decode("utf-16le", errors="replace").rstrip("\x00")
        sex, score = "Unknown", 0
        a_off, b_off = end + 8, end + 12
        if b_off + 2 <= len(dec):
            a, b = _u16(dec, a_off), _u16(dec, b_off)
            if a == b and a in SEX_MAP:
                sex, score = SEX_MAP[a], 4
            elif a in SEX_MAP or b in SEX_MAP:
                sex = SEX_MAP.get(a, SEX_MAP.get(b, "Unknown"))
                score = 2
        if name:
            score += 1
        cand = (score + (100 if name else 0), nl, end, name, sex)
        if best is None or cand[0] > best[0]:
            best = cand
    if best is None:
        return "", "Unknown", 0x14
    _, _, end, name, sex = best
    return name, sex, end


def read_mark(dec: bytes, name: str) -> str:
    """名字后紧跟的「标记」字符串（u64 len | mark ASCII）。

    按名字自己定位（不依赖 detect_name_sex 的 end——它对短名会给成名字开始）。
    例：star2 / circle / triangle / …；没有标记返回 ""。
    """
    if not name:
        return ""
    nb = name.encode("utf-16le")
    i = dec.find(nb, 0x10)
    if i < 0:
        return ""
    end = i + len(nb)
    if end + 8 > len(dec):
        return ""
    ln = _u64(dec, end)
    if not (0 < ln <= 32) or end + 8 + ln > len(dec):
        return ""
    raw = dec[end + 8:end + 8 + ln]
    if not _ascii_ident(raw):
        return ""
    return raw.decode("ascii")


def read_flags(dec: bytes, name_end: int) -> dict:
    # 2026-12-03 修正（踩过的坑）：name_end 后是 u64 mark_len + mark ASCII，再跟两个 u32，
    # 然后才是 flags。没有 mark（mark_len=0）时 flags 恰好在 name_end+0x10；
    # 有 mark 时在 name_end+0x10+mark_len——旧版把 mark 字节当 flags，带标记的猫会被误判 dead。
    mark_len = 0
    if name_end + 8 <= len(dec):
        n = _u64(dec, name_end)
        if 0 < n <= 64 and name_end + 8 + n <= len(dec):
            mark_len = int(n)
    fo = name_end + 0x10 + mark_len
    if fo + 2 > len(dec):
        return {"raw": -1, "retired": False, "donated": False, "dead": False}
    f = _u16(dec, fo)
    return {
        "raw": f,
        "retired": bool(f & 0x0002),
        "donated": bool(f & 0x4000),
        "dead": bool(f & 0x0020),
    }


def find_stats(dec: bytes, expected: int = 0x1CC, window: int = 0x140):
    """在窗口内找 7×i32 都在 1..7 且离 expected 最近的偏移。返回 (stats, off) 或 (None, None)。"""
    lo = max(0, expected - window)
    hi = min(len(dec) - 28, expected + window)
    best = None
    for off in range(lo, hi + 1):
        vals = struct.unpack_from("<7i", dec, off)
        if any(v < 1 or v > 7 for v in vals):
            continue
        dist = abs(off - expected)
        score = (1000 - dist) + sum(vals) * 0.1
        if best is None or score > best[0]:
            best = (score, off, vals)
    if best is None:
        return None, None
    return list(best[2]), best[1]


def _next_slot_boundary(dec: bytes, start: int, max_search: int = 800):
    end = min(len(dec) - 6, start + max_search)
    for p in range(start, end):
        if dec[p] == 0xFF and dec[p + 2:p + 6] == b"\x05\x00\x00\x00":
            return p + 6
    return None


def _next_ident_record(dec: bytes, start: int, max_search: int = 1400, max_len: int = 64):
    """找下一个 <u8 tag 0..3><u64 len><ASCII> 记录起点（用于最后一槽之后是职业串的情况）。"""
    end = min(len(dec) - 10, start + max_search)
    for p in range(start, end):
        if dec[p] == 0xFF and dec[p + 1] in (0, 1, 2, 3):
            ln = _u64(dec, p + 2)
            if 0 < ln <= max_len and p + 10 + ln <= len(dec) and _ascii_ident(dec[p + 10:p + 10 + ln]):
                return p + 1
    return None


def find_equipment(dec: bytes):
    """返回 {slot: item_id|None} 或 None。"""
    hdr = dec.find(EQUIP_HDR)
    if hdr < 0:
        return None
    pos = hdr + 8
    out = {}
    for bslot in range(4):
        if dec[pos:pos + 5] == EMPTY_SLOT:
            out[EQUIP_SLOTS[bslot]] = None
            pos += 5
            continue
        if pos >= len(dec) or dec[pos] != 1:
            return None
        ln = _u64(dec, pos + 1)
        if not (0 < ln <= 128) or pos + 9 + ln > len(dec):
            return None
        item = dec[pos + 9:pos + 9 + ln].decode("ascii", errors="strict")
        nxt = _next_slot_boundary(dec, pos + 9 + ln)
        if nxt is None:
            return None
        out[EQUIP_SLOTS[bslot]] = item
        pos = nxt
    # 第 5 槽：trinket
    if dec[pos:pos + 5] == EMPTY_SLOT:
        out[EQUIP_SLOTS[4]] = None
        return out
    if pos < len(dec) and dec[pos] == 1:
        ln = _u64(dec, pos + 1)
        if not (0 < ln <= 128) or pos + 9 + ln > len(dec):
            return None
        out[EQUIP_SLOTS[4]] = dec[pos + 9:pos + 9 + ln].decode("ascii", errors="strict")
        return out
    if pos + 9 <= len(dec) and dec[pos] in (0, 1, 2, 3):
        ln = _u64(dec, pos + 1)
        if 0 < ln <= 32 and pos + 9 + ln <= len(dec) and _ascii_ident(dec[pos + 9:pos + 9 + ln]):
            out[EQUIP_SLOTS[4]] = None
            return out
    return None


def _parse_u64_run(dec: bytes, start: int, max_len: int = 96, max_items: int = 64):
    items, i = [], start
    for _ in range(max_items):
        if i + 8 > len(dec):
            break
        ln = _u64(dec, i)
        if not (0 < ln <= max_len) or i + 8 + ln > len(dec):
            break
        sb = dec[i + 8:i + 8 + ln]
        if not _ascii_ident(sb):
            break
        items.append((i, sb.decode("ascii")))
        i += 8 + ln
    return items, i


def find_abilities(dec: bytes):
    """找 DefaultMove 开头的 u64 run（≥11 条）+ Passive1 tier + 3 条 tail。

    tail 语义（2026-12-02 由 Meowdalene/小永喵/Louie 确认）：
      [0] passive2  —— 第二个被动槽（如 TinkerersSoul 工匠之魂；None = 空）
      [1] disorder1 —— 疾病（如 WilliamsSyndrome / Tachysensia）
      [2] disorder2 —— 第二疾病（通常 None）
    注：没有独立的「soul 槽」——「之魂」只是被动名字，占的是 passive2。
    """
    n = len(dec)
    for start in range(0, max(0, n - 32)):
        items, end = _parse_u64_run(dec, start)
        if len(items) < 11 or items[0][1] != "DefaultMove":
            continue
        if end + 4 > n:
            continue
        p1_tier = _u32(dec, end)
        if not (0 < p1_tier <= 50):
            continue
        o = end + 4
        tail = []
        ok = True
        for _ in range(3):
            if o + 12 > n:
                ok = False
                break
            ln = _u64(dec, o)
            if not (0 < ln <= 96) or o + 12 + ln > n:
                ok = False
                break
            sb = dec[o + 8:o + 8 + ln]
            if not _ascii_ident(sb):
                ok = False
                break
            tail.append({"id": sb.decode("ascii"), "tier": _u32(dec, o + 8 + ln)})
            o += 12 + ln
        if not ok or len(tail) != 3:
            continue
        return {
            "run_start": start,
            # 2026-12-04 修正（9015 只猫统计 + Shubshub 游戏 UI 对照）：
            #   [0] DefaultMove（移动）  [1] 基础攻击（BasicMelee 等）
            #   [2..5] = 技能栏（4 个槽，UI 显示的就是这 4 个）
            #   [6..9] = 技能池/未装备记录（[6] 多数是 [2] 的降级镜像；[7] 1007 只非空，
            #            内容不在技能栏——Shubshub 的 WitchHunt 就在这里，UI 里没有这个技能）
            #   [10] passive1
            "actives": [s for (_, s) in items[2:6]],
            "passive1": items[10][1] if len(items) > 10 else None,
            "passive1_tier": p1_tier,
            "passive2": tail[0],
            "disorder1": tail[1],
            "disorder2": tail[2],
        }
    return None


def find_mutations(dec: bytes):
    """扫描 296B 固定表（16 + 14×20）。返回 {base, coat, slots:{1..14: id}} 或 None。"""
    n = len(dec)
    if n < 296:
        return None
    best = None
    for base in range(0, n - 296):
        try:
            s = struct.unpack_from("<f", dec, base)[0]
            coat = _u32(dec, base + 4)
            t1 = _u32(dec, base + 8)
            t2 = _u32(dec, base + 12)
        except Exception:
            continue
        if not (0.05 <= s <= 20.0):
            continue
        if coat == 0 or coat > 20000 or t1 > 500:
            continue
        if not (t2 == 0xFFFFFFFF or t2 <= 5000):
            continue
        ok = 0
        for i in range(14):
            c = _u32(dec, base + 16 + i * 20 + 4)
            if c == coat or c == 0:
                ok += 1
        if ok < 10:
            continue
        score = ok * 1000 + base
        if best is None or score > best[0]:
            best = (score, base)
    if best is None:
        return None
    base = best[1]
    slots = {}
    for i in range(14):
        slots[i + 1] = _u32(dec, base + 16 + i * 20)
    return {"base": base, "coat": _u32(dec, base + 4), "slots": slots}


def find_class_birthday(dec: bytes):
    """blob 末段 <u64 len><ASCII 职业> +4B 等级 +8B double 生日 + i64=-1 哨兵。

    2026-12-02 补：职业名后 4 字节是 u32 等级（Meowdalene 19 级验证）。
    返回 (class, bday, level) 或 (None, None, None)。
    """
    n = len(dec)
    for off in range(max(0, n - 400), n - 8):
        ln = _u64(dec, off)
        if not (3 <= ln <= 64):
            continue
        sb = dec[off + 8:off + 8 + ln]
        if not _ascii_ident(sb):
            continue
        b = off + 8 + ln + 12
        if b + 16 > n:
            continue
        bday = _i64(dec, b)
        if _i64(dec, b + 8) == -1 and 0 <= bday <= 500000:
            level = _u32(dec, off + 8 + ln)  # class 末尾紧跟 u32 等级
            if level > 999:
                level = None
            return sb.decode("ascii"), bday, level
    return None, None, None


def parse_cat(dec: bytes) -> dict:
    name, sex, name_end = detect_name_sex(dec)
    stats, stats_off = find_stats(dec)
    cls, bday, level = find_class_birthday(dec)
    return {
        "name": name,
        "sex": sex,
        "sex_raw": {"Male": 0, "Female": 1, "Ditto": 2}.get(sex),
        "mark": read_mark(dec, name),
        "flags": read_flags(dec, name_end),
        "stats": dict(zip(STAT_NAMES, stats)) if stats else None,
        "stats_off": stats_off,
        "equipment": find_equipment(dec),
        "abilities": find_abilities(dec),
        "mutations": find_mutations(dec),
        "class": cls,
        "level": level,
        "birthday_day": bday,
        "dec_len": len(dec),
    }


# ------------------------- 存档读取 -------------------------

def default_saves_dir() -> Path:
    root = Path(os.environ.get("APPDATA", "")) / "Glaiel Games" / "Mewgenics"
    if (root / "saves").is_dir():
        return root / "saves"
    for child in root.glob("*/saves"):
        return child
    return root / "saves"


def latest_sav() -> Path | None:
    d = default_saves_dir()
    saves = sorted(d.glob("steamcampaign*.sav"), key=lambda p: p.stat().st_mtime, reverse=True)
    return saves[0] if saves else None


def read_save(sav: Path, head: int | None = None) -> dict:
    con = sqlite3.connect(f"file:{sav}?mode=ro", uri=True)
    try:
        total = con.execute("SELECT COUNT(*) FROM cats").fetchone()[0]
        cur = con.execute("SELECT key, data FROM cats ORDER BY key")
        cats = []
        for key, data in cur:
            if data is None:
                continue
            dec, variant = unwrap(bytes(data))
            entry = parse_cat(dec)
            entry["key"] = int(key)
            entry["blob_variant"] = variant
            cats.append(entry)
            if head and len(cats) >= head:
                break
        try:
            row = con.execute("SELECT data FROM properties WHERE key='current_day'").fetchone()
            current_day = int(row[0]) if row and row[0] is not None else None
        except Exception:
            current_day = None
        return {"sav": str(sav), "current_day": current_day, "total": int(total), "cats": cats}
    finally:
        con.close()


# ------------------------- CLI -------------------------

def _fmt_cat(c: dict) -> str:
    st = " ".join(f"{k}{v}" for k, v in (c["stats"] or {}).items())
    eq = ", ".join(f"{k}={v}" for k, v in (c["equipment"] or {}).items() if v) or "-"
    ab = c["abilities"] or {}
    mut = c["mutations"] or {}
    muts = [f"{MUT_SLOT_NAMES[i]}={v}" for i, v in (mut.get("slots") or {}).items() if v >= 300]
    return (f"{c['key']:>5} {c['name']:<12} {c['sex']:<7} {st}\n"
            f"       装备: {eq}\n"
            f"       能力: {ab.get('actives', [])} p1={ab.get('passive1')}({ab.get('passive1_tier')}) "
            f"p2={ab.get('passive2')} d={ab.get('disorder1'), ab.get('disorder2')}\n"
            f"       变异: coat={mut.get('coat')} {muts or '无'}")


def selftest() -> int:
    """不依赖游戏/存档：LZ4 解压器往返 + 若默认存档存在则做一次真实解析。"""
    ok = True
    # 1) 纯 literal
    try:
        assert lz4_decompress(bytes([0x10]) + b"A", 1) == b"A"
    except Exception as e:
        print(f"FAIL literal: {e}")
        ok = False
    # 2) 带 match：1 个 A + offset1 复制 6 → 7 个 A
    try:
        assert lz4_decompress(bytes([0x12, ord("A"), 0x01, 0x00]), 7) == b"A" * 7
    except Exception as e:
        print(f"FAIL match: {e}")
        ok = False
    # 3) 长度不符必须报错
    try:
        lz4_decompress(bytes([0x10]) + b"A", 2)
        print("FAIL length-check: expected exception")
        ok = False
    except ValueError:
        pass
    # 4) 有存档就真解析一只
    sav = latest_sav()
    if sav and sav.exists():
        try:
            out = read_save(sav, head=1)
            c = out["cats"][0]
            assert c["name"] and c["stats"] and len(c["stats"]) == 7
            assert all(1 <= v <= 7 for v in c["stats"].values())
            print(f"OK sav: {sav.name} key={c['key']} name={c['name']} stats={c['stats']}")
        except Exception as e:
            print(f"FAIL sav parse: {e}")
            ok = False
    else:
        print("OK（无默认存档，跳过真实解析）")
    print("selftest PASS" if ok else "selftest FAIL")
    return 0 if ok else 1


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="离线读 Mewgenics cats blob（LZ4 解压 + 字段解析）")
    ap.add_argument("--sav", help="存档路径；省略则用最新 steamcampaign*.sav")
    ap.add_argument("--json", action="store_true", help="机器可读 JSON")
    ap.add_argument("--head", type=int, default=None, help="只列前 N 只")
    ap.add_argument("--selftest", action="store_true", help="不依赖游戏/存档的自检")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()

    sav = Path(args.sav) if args.sav else latest_sav()
    if not sav or not sav.exists():
        print(f"找不到存档：{sav}；用 --sav 指定", file=sys.stderr)
        return 1
    try:
        out = read_save(sav, head=args.head)
    except Exception as e:
        print(f"解析失败：{e}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(out, ensure_ascii=False, indent=2))
    else:
        print(f"{sav.name}  current_day={out['current_day']}  cats={len(out['cats'])}/{out['total']}")
        for c in out["cats"]:
            print(_fmt_cat(c))
    return 0


if __name__ == "__main__":
    sys.exit(main())
