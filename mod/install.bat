@echo off
pushd "%~dp0."
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\sorter.ps1" -Action install -Lang zh
pause
popd
