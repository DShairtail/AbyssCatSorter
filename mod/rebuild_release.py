import os
import shutil
import sys
import zipfile

# 版本号：命令行第一个参数，默认 0.1（2026-12-05 加，避免每次升版本改脚本）
VERSION = sys.argv[1] if len(sys.argv) > 1 else '0.1'

MOD = r'E:\dsh\common_work\mewgenics\mod\AbyssCatSorter'
SRC = os.path.join(MOD, 'AbyssCatSorter')
PROBE = r'E:\dsh\common_work\mewgenics\code\probe'
OUT = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}')
MAIN = os.path.join(OUT, 'AbyssCatSorter')

py_exe = os.path.join(SRC, 'tools', 'python', 'python.exe')
if not os.path.exists(py_exe):
    raise SystemExit('内置 python 不存在: ' + py_exe)

shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(MAIN, exist_ok=True)

# dll
shutil.copy(os.path.join(PROBE, 'build', 'mewobs.dll'), os.path.join(MAIN, 'AbyssCatSorter.dll'))

# run 数据
run = os.path.join(MAIN, 'run')
os.makedirs(run, exist_ok=True)
for f in ['abilities_catalog.json', 'live_tables.json', 'mutation_stats.json']:
    shutil.copy(os.path.join(PROBE, 'run', f), os.path.join(run, f))
shutil.copytree(os.path.join(PROBE, 'run', 'i18n'), os.path.join(run, 'i18n'))

# 脚本（含内置 python）
tdst = os.path.join(MAIN, 'tools')
os.makedirs(tdst, exist_ok=True)
for f in os.listdir(os.path.join(SRC, 'tools')):
    if f.endswith(('.py', '.ps1')) and f not in ('package.ps1', 'rebuild_release.py'):
        shutil.copy(os.path.join(SRC, 'tools', f), os.path.join(tdst, f))
shutil.copytree(os.path.join(SRC, 'tools', 'python'), os.path.join(tdst, 'python'))

# 入口与说明
for f in ['README.md', 'README_EN.md', 'install.bat', 'launch.bat', 'launch_EN.bat', 'uninstall.bat']:
    shutil.copy(os.path.join(SRC, f), os.path.join(MAIN, f))

# 发布根：首次使用说明
for f in ['QuickStart.txt', 'QuickStart_EN.txt']:
    shutil.copy(os.path.join(SRC, f), os.path.join(OUT, f))

# zip
zip_path = os.path.join(MOD, 'release', f'AbyssCatSorter-{VERSION}.zip')
if os.path.exists(zip_path):
    os.remove(zip_path)
with zipfile.ZipFile(zip_path, 'w', zipfile.ZIP_DEFLATED) as z:
    for root, _dirs, files in os.walk(OUT):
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
