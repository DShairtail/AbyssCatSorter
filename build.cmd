@echo off
:: Abyss Cat Sorter - DLL build script (MSVC x64)
:: Run from any shell; requires Visual Studio 2022 with the C++ toolchain.
:: Adjust the vcvars64.bat path if your VS edition/location differs.

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
if not exist build mkdir build

cl /nologo /O2 /LD /EHa /utf-8 src\probe.cpp src\hook_compat.cpp src\roster_core.cpp src\catdata.cpp src\house_overlay.cpp src\overlay_presets.cpp src\ui_settings.cpp src\json.cpp src\house_filter.cpp src\ability_catalog.cpp src\house_sets.cpp ^
  third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp ^
  third_party\imgui\backends\imgui_impl_win32.cpp third_party\imgui\backends\imgui_impl_opengl3.cpp ^
  third_party\minhook\src\hook.c third_party\minhook\src\trampoline.c third_party\minhook\src\buffer.c third_party\minhook\src\hde\hde64.c ^
  /I third_party /I third_party\imgui /I third_party\imgui\backends /I third_party\minhook\include ^
  /Fe:build\mewobs.dll /link user32.lib gdi32.lib
