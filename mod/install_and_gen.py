# install_and_gen.py — 一键安装 + 生成猫数据（打包成 exe 给普通玩家双击用）。
#
# 做四件事：
#   1. 检查游戏是否在运行（在运行 → 提示关闭）
#   2. 找 Mewgenics 游戏目录（Steam 注册表 / 全盘常见路径 / libraryfolders.vdf）
#   3. 把发布包里的 AbyssCatSorter\ 内容复制到 游戏目录\mewobs_mod\AbyssCatSorter-0.1\
#   4. 运行 house_abilities 生成 mewobs_mod\AbyssCatSorter-0.1\run\house_abilities.json（自动找存档）
#
# 双击运行即可（打包后无 Python 依赖）。调试参数：--dest <目录> / --dry-run。

import os
import shutil
import sys

_FROZEN = getattr(sys, "frozen", False)
HERE = os.path.dirname(os.path.abspath(sys.executable if _FROZEN else __file__))
ROOT = os.path.dirname(HERE)   # 发布包根（exe 在 AbyssCatSorter-install/ 子目录；脚本在 tools/）

MOD_NAME = "AbyssCatSorter"


def _steam_roots():
    """Steam 安装根 + 库目录（注册表 / 全盘常见路径 / libraryfolders.vdf），返回 steamapps 目录列表。"""
    roots = []

    def add(p):
        try:
            if p and os.path.isdir(p) and p not in roots:
                roots.append(p)
        except Exception:
            pass

    # 1) 注册表（HKCU / HKLM，含 32/64 位视图）
    try:
        import winreg
        for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
            for sub in (r"Software\Valve\Steam", r"SOFTWARE\Valve\Steam", r"SOFTWARE\WOW6432Node\Valve\Steam"):
                try:
                    with winreg.OpenKey(hive, sub) as k:
                        v = winreg.QueryValueEx(k, "SteamPath")[0]
                        add(os.path.join(v, "steamapps"))
                except Exception:
                    pass
    except Exception:
        pass

    # 2) 所有盘符的常见 Steam 路径
    for drive in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
        for rel in (r"Steam\steamapps", r"SteamLibrary\steamapps",
                    r"Program Files (x86)\Steam\steamapps", r"Program Files\Steam\steamapps"):
            add(drive + ":\\" + rel)

    # 3) 每个 steamapps 下的 libraryfolders.vdf 指向的库
    libs = []
    for sa in list(roots):
        vdf = os.path.join(sa, "libraryfolders.vdf")
        if not os.path.isfile(vdf):
            continue
        try:
            with open(vdf, encoding="utf-8", errors="ignore") as f:
                for line in f:
                    if '"path"' not in line:
                        continue
                    parts = [x.strip() for x in line.split('"') if x.strip()]
                    for part in parts:
                        part = part.replace("\\\\", "\\")
                        if ":" in part:
                            libs.append(os.path.join(part, "steamapps"))
        except Exception:
            pass
    return roots + libs


def find_game_dir():
    """找 Mewgenics 游戏目录：先 Steam 库，再全盘常见路径。找不到返回 None。"""
    cands = []
    try:
        for sa in _steam_roots():
            cands.append(os.path.join(sa, "common", "Mewgenics"))
    except Exception:
        pass
    for drive in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
        cands.append(drive + ":\\Steam\\steamapps\\common\\Mewgenics")
        cands.append(drive + ":\\SteamLibrary\\steamapps\\common\\Mewgenics")
    seen = set()
    for c in cands:
        c = os.path.normpath(c)
        if c in seen:
            continue
        seen.add(c)
        if os.path.isdir(c):
            return c
    return None


def _game_running():
    """用 Toolhelp 快照枚举进程（不用 subprocess——沙箱/管道环境下 tasklist 不可靠）。"""
    try:
        import ctypes
        from ctypes import wintypes
        k32 = ctypes.windll.kernel32
        TH32CS_SNAPPROCESS = 0x2

        class PROCESSENTRY32(ctypes.Structure):
            _fields_ = [
                ("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
                ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
                ("dwFlags", wintypes.DWORD), ("szExeFile", ctypes.c_char * 260),
            ]

        snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
        if snap in (-1, 0xFFFFFFFF):
            return False
        pe = PROCESSENTRY32()
        pe.dwSize = ctypes.sizeof(PROCESSENTRY32)
        found = False
        ok = k32.Process32First(snap, ctypes.byref(pe))
        while ok:
            name = bytes(pe.szExeFile).decode("mbcs", "ignore").lower()
            if name == "mewgenics.exe":
                found = True
                break
            ok = k32.Process32Next(snap, ctypes.byref(pe))
        k32.CloseHandle(snap)
        return found
    except Exception:
        return False


def _pause():
    try:
        if sys.stdin.isatty():
            input("按回车退出...")
    except EOFError:
        pass


def _copy_tree(src, dst, skip=None):
    os.makedirs(dst, exist_ok=True)
    skip_norm = os.path.abspath(skip).lower() if skip else None
    for name in os.listdir(src):
        s = os.path.join(src, name)
        d = os.path.join(dst, name)
        if skip_norm and os.path.abspath(s).lower() == skip_norm:
            continue  # 不复制正在运行的安装器自己（exe/_internal 被锁；游戏目录也不需要它）
        if os.path.isdir(s):
            shutil.copytree(s, d, dirs_exist_ok=True)
        else:
            shutil.copy2(s, d)


def main():
    import argparse
    ap = argparse.ArgumentParser(description="Abyss Cat Sorter 安装器")
    ap.add_argument("--dest", default="", help="手动指定游戏目录（默认自动查找）")
    ap.add_argument("--dry-run", action="store_true", help="只检查路径，不复制不生成")
    a = ap.parse_args()

    if _game_running():
        print("游戏正在运行。请先关闭游戏再安装（生成数据需要读存档）。")
        _pause()
        return 1

    game = a.dest or find_game_dir()
    if not game:
        print("找不到 Mewgenics 游戏目录。")
        print("请确认 Steam 里装了 Mewgenics；或手动把 AbyssCatSorter 文件夹复制到 游戏目录\\mewobs_mod\\AbyssCatSorter\\。")
        _pause()
        return 1

    print("游戏目录:", game)

    # 发布包根（AbyssCatSorter\，exe 在 AbyssCatSorter\AbyssCatSorter-install\ 里）→ 游戏目录\mewobs_mod\AbyssCatSorter-0.1\
    src = ROOT
    dst = os.path.join(game, "mewobs_mod", "AbyssCatSorter-0.1")
    if a.dry_run:
        print("dry-run: 将复制", src, "->", dst)
        print("dry-run: 将生成", os.path.join(dst, "run", "house_abilities.json"))
        _pause()
        return 0
    if os.path.isdir(src):
        print("安装到:", dst)
        try:
            installer_dir = os.path.dirname(os.path.abspath(sys.executable)) if _FROZEN else None
            _copy_tree(src, dst, skip=installer_dir)
            print("已复制。")
        except PermissionError:
            print("复制失败：游戏可能还开着（文件被占用）。")
            print("请关闭游戏后重新双击；如果还是失败，手动把 AbyssCatSorter 文件夹内容复制到 游戏目录\\mewobs_mod\\AbyssCatSorter-0.1\\。")
    else:
        print("警告：找不到 AbyssCatSorter 内容（请把本程序放在 AbyssCatSorter 文件夹内）")

    print("生成猫数据（读你最新的存档）...")
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import house_abilities as HA
        os.makedirs(os.path.join(dst, "run"), exist_ok=True)
        HA.OUT = os.path.join(dst, "run", "house_abilities.json")
        HA.main()
    except Exception as e:
        print("生成失败:", e)
        print("请确认游戏存档存在，且游戏已关闭（存档被占用时无法读取）。")
        print("也可以用 python tools\\house_abilities.py 手动生成。")
        _pause()
        return 1

    print()
    print("安装完成：", dst)
    print("以后每次启动游戏：双击 mewobs_mod\\AbyssCatSorter-0.1\\launch.bat → 选 1。")
    _pause()
    return 0


if __name__ == "__main__":
    sys.exit(main())
