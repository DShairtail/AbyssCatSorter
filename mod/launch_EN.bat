@echo off
pushd "%~dp0."
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\sorter.ps1" -Lang en
popd
pause
