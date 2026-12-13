import os
import shutil
import sys
import zipfile

# 版本号：命令行第一个非 --flag 参数，默认 0.1（2026-12-05 加，避免每次升版本改脚本）
# --nexus（2026-12-09）：只生成 Nexus 壳包（run 数据 + 说明，零可执行类型），解压名带 -nexus。
NEXUS = '--nexus' in sys.argv[1:]
_args = [a for a in sys.argv[1:] if not a.startswith('--')]
VERSION = _args[0] if _args else '0.1'

MOD = r'E:\dsh\common_work\mewgenics\mod\AbyssCatSorter'
SRC = os.path.join(MOD, 'AbyssCatSorter')
PROBE = r'E:\dsh\common_work\mewgenics\code\probe'

RUN_FILES = ['abilities_catalog.json', 'live_tables.json', 'mutation_stats.json']

NEXUS_README = r'''# Abyss Cat Sorter — Nexus package (data + docs)

This is the Nexus shell for Abyss Cat Sorter @VERSION@. Nexus' automated scanner
quarantines native DLLs, so the playable package lives on GitHub.
This archive contains only the in-game data tables and this guide — the DLL
and the portable Python runtime are NOT included here.

## 1. Get the full package (@VERSION@)

https://github.com/DShairtail/AbyssCatSorter/releases/latest

Download the latest release. The asset is AbyssCatSorter-@VERSION@.zip
(if the release is newer than this shell, use that one — the shell's data
is a snapshot of the same version).

## 2. Requirements

- Mewgenics on Steam, in the beta branch "1.2":
  Steam -> right-click Mewgenics -> Properties -> Betas -> select 1.2.
- Windows 10/11.

## 3. Install

1. Extract AbyssCatSorter-@VERSION@.zip.
2. Double-click AbyssCatSorter-@VERSION@\AbyssCatSorter\install.bat
   (it copies the mod into <game>\mewobs_mod\AbyssCatSorter and reads your save).
3. Double-click launch.bat (Chinese UI) or launch_EN.bat (English UI), press 1.
4. Enter the house — the panel shows by default (F8 toggles it).

## 4. If install.bat does not run

- Manual: copy everything from the extracted AbyssCatSorter\ folder into
  <game>\mewobs_mod\AbyssCatSorter\, then run
  tools\python\python.exe tools\house_abilities.py,
  then (game running) powershell -ExecutionPolicy Bypass -File tools\inject.ps1.
- Antivirus: allow AbyssCatSorter.dll and inject.ps1, or whitelist the game folder.
- "Windows protected your PC": More info -> Run anyway (SmartScreen, not a virus).
- "Internet security blocked files": right-click the zip -> Properties ->
  Unblock -> Extract again.

## 5. Uninstall

Double-click <game>\mewobs_mod\AbyssCatSorter\uninstall.bat. It removes only
this mod folder.

---

# 中文说明

这是 Nexus 壳包：只含游戏内数据表和说明。Nexus 的自动扫描会隔离 native DLL，
所以 DLL 和便携 Python 放在 GitHub 的完整包里，不在这个压缩包内。

1. 从 https://github.com/DShairtail/AbyssCatSorter/releases/latest 下载最新完整包
   （AbyssCatSorter-@VERSION@.zip；如果 Release 上有更新的版本，用更新的）。
2. Steam 里右键 Mewgenics -> 属性 -> 测试版，切到 1.2。
3. 解压完整包，双击 AbyssCatSorter-@VERSION@\AbyssCatSorter\install.bat。
4. 双击 launch.bat（中文）或 launch_EN.bat（英文），按 1。
5. 进游戏家园，面板默认显示（按 F8 显示/隐藏）。

安装不了：把解压出的 AbyssCatSorter 文件夹全部内容复制到
<游戏目录>\mewobs_mod\AbyssCatSorter\，再跑 tools\python\python.exe tools\house_abilities.py，
然后（游戏开着）跑 tools\inject.ps1。
杀软拦截 / 「已保护你的电脑」是误报或下载标记，选「仍要运行」或加白名单。
卸载：双击 <游戏目录>\mewobs_mod\AbyssCatSorter\uninstall.bat。
'''


def build_nexus():
    """只生成 Nexus 壳包：run 数据 / i18n / 说明 / VERSION，不含任何可执行类型。"""
    out = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}-nexus')
    main = os.path.join(out, 'AbyssCatSorter')
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(main, exist_ok=True)

    run = os.path.join(main, 'run')
    os.makedirs(run, exist_ok=True)
    for f in RUN_FILES:
        shutil.copy(os.path.join(PROBE, 'run', f), os.path.join(run, f))
    shutil.copytree(os.path.join(PROBE, 'run', 'i18n'), os.path.join(run, 'i18n'))

    with open(os.path.join(out, 'INSTALL.txt'), 'w', encoding='utf-8') as fp:
        fp.write(NEXUS_README.replace('@VERSION@', VERSION))
    with open(os.path.join(out, 'VERSION'), 'w', encoding='utf-8') as fp:
        fp.write(VERSION + '\n')

    zip_path = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}-nexus.zip')
    if os.path.exists(zip_path):
        os.remove(zip_path)
    with zipfile.ZipFile(zip_path, 'w', zipfile.ZIP_DEFLATED) as z:
        for root, _dirs, files in os.walk(out):
            for f in files:
                full = os.path.join(root, f)
                rel = os.path.relpath(full, os.path.join(MOD, 'release'))
                z.write(full, rel)

    z = zipfile.ZipFile(zip_path)
    names = z.namelist()
    exts = {}
    for n in names:
        e = os.path.splitext(n)[1].lower() or '(none)'
        exts[e] = exts.get(e, 0) + 1
    print('nexus zip:', zip_path)
    print('size MB:', round(os.path.getsize(zip_path) / 1048576, 2))
    print('entries:', len(names))
    print('types:', dict(sorted(exts.items(), key=lambda kv: -kv[1])))
    print('top:', sorted(set(n.split('/')[0] for n in names)))


def build_full():
    """完整包（含 dll / 内置 python / 脚本）：给 GitHub 发布。"""
    out = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}')
    main = os.path.join(out, 'AbyssCatSorter')

    py_exe = os.path.join(SRC, 'tools', 'python', 'python.exe')
    if not os.path.exists(py_exe):
        raise SystemExit('内置 python 不存在: ' + py_exe)

    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(main, exist_ok=True)

    # dll
    shutil.copy(os.path.join(PROBE, 'build', 'mewobs.dll'), os.path.join(main, 'AbyssCatSorter.dll'))

    # run 数据
    run = os.path.join(main, 'run')
    os.makedirs(run, exist_ok=True)
    for f in RUN_FILES:
        shutil.copy(os.path.join(PROBE, 'run', f), os.path.join(run, f))
    shutil.copytree(os.path.join(PROBE, 'run', 'i18n'), os.path.join(run, 'i18n'))

    # 脚本（含内置 python）
    tdst = os.path.join(main, 'tools')
    os.makedirs(tdst, exist_ok=True)
    for f in os.listdir(os.path.join(SRC, 'tools')):
        if f.endswith(('.py', '.ps1')) and f not in ('package.ps1', 'rebuild_release.py'):
            shutil.copy(os.path.join(SRC, 'tools', f), os.path.join(tdst, f))
    shutil.copytree(os.path.join(SRC, 'tools', 'python'), os.path.join(tdst, 'python'))

    # 入口与说明
    for f in ['README.md', 'README_EN.md', 'install.bat', 'launch.bat', 'launch_EN.bat', 'uninstall.bat']:
        shutil.copy(os.path.join(SRC, f), os.path.join(main, f))

    # 发布根：首次使用说明
    for f in ['QuickStart.txt', 'QuickStart_EN.txt']:
        shutil.copy(os.path.join(SRC, f), os.path.join(out, f))

    # zip
    zip_path = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}.zip')
    if os.path.exists(zip_path):
        os.remove(zip_path)
    with zipfile.ZipFile(zip_path, 'w', zipfile.ZIP_DEFLATED) as z:
        for root, _dirs, files in os.walk(out):
            for f in files:
                full = os.path.join(root, f)
                rel = os.path.relpath(full, os.path.join(MOD, 'release'))
                z.write(full, rel)

    z = zipfile.ZipFile(zip_path)
    names = z.namelist()
    nested = [n for n in names if n.lower().endswith(('.rar', '.zip', '.7z'))]
    exes = [n for n in names if n.lower().endswith(('.exe', '.dll', '.pyd'))]
    print('zip:', zip_path)
    print('size MB:', round(os.path.getsize(zip_path) / 1048576, 1))
    print('entries:', len(names))
    print('nested archives:', nested)
    print('exe/dll/pyd:', exes)
    print('top:', sorted(set(n.split('/')[0] for n in names)))


if NEXUS:
    build_nexus()
else:
    build_full()
