# package.ps1 — 把现有发布树 release\AbyssCatSorter-<版本>\ 打成 zip。
#
# 组装发布树是手工/脚本步骤（dll、run 数据、tools、安装器），这里只做打包。
# Nexus 规则（2026-12-05 查）：用 ZIP（不 RAR）、不嵌套压缩包、exe/自解压要过审。
# 用法：powershell -ExecutionPolicy Bypass -File tools\package.ps1 [-Version 0.1]

param([string]$Version = "0.1")

$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$src = Split-Path -Parent $here
$proj = Split-Path -Parent $src
$name = "AbyssCatSorter"
$pub = Join-Path $proj ("release\$name-$Version")

if (-not (Test-Path (Join-Path $pub $name))) { throw "发布树不完整：$pub\$name 不存在（先组装）" }

# 清掉残留压缩包，避免嵌套归档
foreach ($pat in @('*.rar', '*.zip', '*.7z')) {
    Get-ChildItem $pub -Filter $pat -Recurse -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
}

$out = Join-Path $proj ("release\$name-$Version.zip")
Remove-Item $out -ErrorAction SilentlyContinue
Compress-Archive -Path $pub -DestinationPath $out -CompressionLevel Optimal

$size = [math]::Round((Get-Item $out).Length / 1MB, 1)
Add-Type -AssemblyName System.IO.Compression.FileSystem
$z = [System.IO.Compression.ZipFile]::OpenRead($out)
$entries = $z.Entries.Count
$nested = @($z.Entries | Where-Object { $_.FullName -match '\.(rar|zip|7z)$' -and $_.FullName -notmatch 'base_library' })
$z.Dispose()
Write-Host "已生成: $out ($size MB, $entries entries)"
if ($nested.Count -gt 0) { Write-Host "警告：发现嵌套归档：" ($nested | ForEach-Object { $_.FullName }) } else { Write-Host "OK：无嵌套归档" }
