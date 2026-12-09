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

NEXUS_README = """# Abyss Cat Sorter — Nexus shell package

This archive contains the in-game data tables and docs only.
The native DLL and the portable Python runtime are distributed on GitHub
(link on the mod page). Download the full package there, then follow its
install instructions. This shell keeps the Nexus page downloadable while
the executable bits stay off Nexus.

# Abyss Cat Sorter — Nexus 壳包

本包只含游戏内数据表与说明。DLL 与便携 Python 运行时在 GitHub 发布
（链接见 mod 页）。请到 GitHub 下载完整包并按其中说明安装。
"""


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

    with open(os.path.join(out, 'NEXUS_README.md'), 'w', encoding='utf-8') as fp:
        fp.write(NEXUS_README)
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
