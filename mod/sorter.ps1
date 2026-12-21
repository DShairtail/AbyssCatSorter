# sorter.ps1 — Abyss Cat Sorter launcher: launch / inject / check / reinject / uninstall.
# Usage (usually called by launch.bat or launch_EN.bat):
#   powershell -ExecutionPolicy Bypass -File tools\sorter.ps1 -Action start -Lang zh
#   -Action: start | inject | check | reinject | uninstall | menu (default)
#   -Lang:   zh (default) | en

param([string]$Action = "menu", [string]$Lang = "zh", [switch]$AllowUnknownBuild, [string]$GameDir = "")

# 已知兼容的 1.2 buildid（2026-12-15 更新：beta 分支 27215874 → 27388741）
# 游戏更新后加一行；别退回单值比较——beta 分支 buildid 会变。
$KnownBuilds = @("27136843", "27215874", "27388741", "27561992")

$ErrorActionPreference = "Stop"
$Tools = $PSScriptRoot
$Root  = Split-Path -Parent $Tools
if ($Lang -ne "en") { $Lang = "zh" }

function T([string]$zh, [string]$en) { if ($Lang -eq "en") { $en } else { $zh } }

function Get-GameDir {
    # 覆盖尽可能多的安装情况：注册表 → 全盘常见路径 → libraryfolders.vdf（Steam 库可在任意盘）。
    # 2026-12-09 修复社区 bug：必须命中含 Mewgenics.exe 的目录，否则 C 盘残留空目录会先被选中（D 盘游戏装到 C 盘）。
    if ($GameDir) {
        try {
            $g = (Resolve-Path $GameDir -ErrorAction Stop).Path
            if (Test-Path (Join-Path $g 'Mewgenics.exe')) { return $g }
            Write-Host (T "指定的游戏目录里没有 Mewgenics.exe：$g" "The given game folder has no Mewgenics.exe: $g") -ForegroundColor Yellow
        } catch {
            Write-Host (T "指定的游戏目录不存在：$GameDir" "The given game folder does not exist: $GameDir") -ForegroundColor Yellow
        }
    }
    $cands = New-Object System.Collections.Generic.List[string]
    foreach ($root in @('HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam')) {
        try {
            $sp = (Get-ItemProperty -Path $root -ErrorAction Stop).SteamPath
            if ($sp) { $cands.Add((Join-Path $sp 'steamapps\common\Mewgenics')) }
        } catch { }
    }
    # 2026-12-09 修复 0.3.1 回归：只遍历「存在且就绪」的盘符。
    # 对不存在的 A: 调 Test-Path/Resolve-Path 会在部分机器上抛
    # 「Cannot find drive. A drive with the name 'A' does not exist.」（社区反馈 install.bat 直接崩）。
    $drives = @()
    try {
        $drives = @([System.IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady } | ForEach-Object { $_.Name.Substring(0, 1) })
    } catch { }
    if (-not $drives) { $drives = @('C', 'D', 'E') }
    foreach ($d in $drives) {
        foreach ($rel in @('Steam\steamapps', 'SteamLibrary\steamapps', 'Program Files (x86)\Steam\steamapps', 'Program Files\Steam\steamapps')) {
            $cands.Add($d + ':\' + $rel)
        }
    }
    foreach ($sa in @($cands | Where-Object { $_ -like '*steamapps' })) {
        $vdf = $sa + '\libraryfolders.vdf'
        if (-not (Test-Path $vdf)) { continue }
        try {
            foreach ($line in Get-Content $vdf -ErrorAction Stop) {
                if ($line -notmatch '"path"') { continue }
                foreach ($m in [regex]::Matches($line, '"([A-Za-z]:[^"]*)"')) {
                    $lib = $m.Groups[1].Value -replace '\\\\', '\'
                    if ($lib) { $cands.Add($lib + '\steamapps\common\Mewgenics') }
                }
            }
        } catch { }
    }
    foreach ($c in ($cands | Select-Object -Unique)) {
        if (Test-Path (Join-Path $c 'Mewgenics.exe')) { return (Resolve-Path $c).Path }
    }
    return $null
}

function Get-Game {
    return Get-Process Mewgenics -ErrorAction SilentlyContinue | Where-Object {
        -not $_.HasExited -and $_.Threads.Count -gt 0 -and $_.MainWindowTitle -ne ''
    } | Select-Object -First 1
}

function Test-Injected($proc) {
    if (-not $proc) { return $false }
    try {
        return [bool]($proc.Modules | Where-Object { $_.ModuleName -like "AbyssCatSorter*" })
    } catch { return $false }
}

function Test-GameBuild {
    # Version gate: reads the Steam appmanifest buildid; allowed values come from $KnownBuilds.
    # 2026-12-08: 从单值改成列表——1.2 是 beta 分支，buildid 会变。未知 build 默认拒绝
    #（旧 dll 对新 exe 的 RVA 大概率失效，崩游戏比不注入糟）；-AllowUnknownBuild 可强制。
    $game = Get-GameDir
    if (-not $game) { throw (T "找不到 Mewgenics 游戏目录" "Mewgenics game folder not found") }
    $acf = Join-Path (Split-Path (Split-Path $game -Parent) -Parent) "appmanifest_686060.acf"
    if (-not (Test-Path $acf)) {
        Write-Host (T "版本检查：没有找到 Steam manifest（可能是非 Steam 安装），按 1.2 继续。" "Version check: no Steam manifest found (maybe a non-Steam install); continuing with 1.2.")
        return $true
    }
    $build = $null
    try {
        $m = Select-String -Path $acf -Pattern '"buildid"\s+"(\d+)"' | Select-Object -First 1
        if ($m) { $build = $m.Matches[0].Groups[1].Value }
    } catch { }
    if (-not $build) {
        Write-Host (T "版本检查：读取 buildid 失败，按 1.2 继续。" "Version check: could not read buildid; continuing with 1.2.")
        return $true
    }
    if ($KnownBuilds -contains $build) { return $true }
    if ($AllowUnknownBuild) {
        Write-Host (T "版本警告：buildid=$build 不在已知列表（$($KnownBuilds -join ', ')）——按 -AllowUnknownBuild 继续；dll 可能失效或崩溃。" "Version warning: buildid=$build is not in the known list ($($KnownBuilds -join ', ')); continuing due to -AllowUnknownBuild — the DLL may fail or crash.") -ForegroundColor Yellow
        return $true
    }
    Write-Host ""
    Write-Host (T "版本不对：当前游戏 buildid=$build，本 mod 支持的 1.2 build：$($KnownBuilds -join ', ')。" "Wrong version: game buildid=$build; this mod supports these 1.2 builds: $($KnownBuilds -join ', ').")
    Write-Host (T "注入已取消，游戏没有被动过。请等本 mod 更新，或在 Steam 里回退到 1.2 再试；确定要试可加 -AllowUnknownBuild。" "Injection cancelled; the game was not touched. Wait for a mod update, or roll back to 1.2 on Steam; add -AllowUnknownBuild to force it.")
    return $false
}

function Show-Check {
    Write-Host (T "== 自检 ==" "== Self-check ==")
    $game = Get-GameDir
    if ($game) { Write-Host (T "游戏目录   : $game" "Game folder : $game") }
    else { Write-Host (T "游戏目录   : 未找到（请确认 Steam 安装位置）" "Game folder : not found (check your Steam install)") }

    $proc = Get-Game
    if ($proc) { Write-Host (T "游戏进程   : 运行中 (pid=$($proc.Id))" "Game process: running (pid=$($proc.Id))") }
    else { Write-Host (T "游戏进程   : 未运行" "Game process: not running") }

    if ($proc) {
        if (Test-Injected $proc) { Write-Host (T "面板注入   : 已注入 ✓" "Injection   : injected ✓") }
        else { Write-Host (T "面板注入   : 未注入" "Injection   : not injected") }
    } else {
        Write-Host (T "面板注入   : （游戏未运行，无法判断）" "Injection   : (game not running; unknown)")
    }

    if ($game) {
        $dll = Join-Path $game "mewobs_mod\AbyssCatSorter\AbyssCatSorter.dll"
        if (Test-Path $dll) {
            $len = (Get-Item $dll).Length
            Write-Host (T "dll 文件    : ✓ ($([math]::Round($len/1KB,1)) KB)" "dll file    : ✓ ($([math]::Round($len/1KB,1)) KB)")
        } else {
            Write-Host (T "dll 文件    : ✗ 缺失（运行安装程序）" "dll file    : ✗ missing (run the installer)")
        }
        $run = Join-Path $game "mewobs_mod\AbyssCatSorter\run"
        foreach ($f in @("abilities_catalog.json", "mutation_stats.json", "live_tables.json", "house_abilities.json")) {
            if (Test-Path (Join-Path $run $f)) { Write-Host (T "数据 $f : ✓" "data $f : ✓") }
            else { Write-Host (T "数据 $f : ✗ 缺失" "data $f : ✗ missing") }
        }
        # 2026-12-09：读 mewobs.log 最后几行，告诉玩家 overlay 是否真的挂上（F8 没反应的第一线索）
        $log = Join-Path $run "mewobs.log"
        if (Test-Path $log) {
            $tail = @(Get-Content $log -Tail 40 -ErrorAction SilentlyContinue)
            $errHit = $tail | Select-String 'exception|disabled for session' | Select-Object -First 1
            $initHit = $tail | Select-String 'init failed 3x' | Select-Object -First 1
            $hookHit = $tail | Select-String 'IAT hooked' | Select-Object -First 1
            $f8Hit = $tail | Select-String 'F8' | Select-Object -First 1
            if ($errHit) { Write-Host (T "overlay 日志 : ✗ 有异常/已禁用（看 run\mewobs.log）" "overlay log : ✗ exception/disabled (see run\mewobs.log)") -ForegroundColor Yellow }
            elseif ($initHit) { Write-Host (T "overlay 日志 : ✗ ImGui 初始化失败" "overlay log : ✗ ImGui init failed") -ForegroundColor Yellow }
            elseif (-not $hookHit) { Write-Host (T "overlay 日志 : ✗ 没看到 SwapBuffers hook 成功（游戏版本/加载方式）" "overlay log : ✗ no SwapBuffers hook success line") -ForegroundColor Yellow }
            elseif (-not $f8Hit) { Write-Host (T "overlay 日志 : hook 成功，但还没看到 F8 事件" "overlay log : hook ok, no F8 event yet") -ForegroundColor Yellow }
            else { Write-Host (T "overlay 日志 : ✓ 已 hook 且 F8 有响应" "overlay log : ✓ hooked and F8 handled") -ForegroundColor Green }
        } else {
            Write-Host (T "overlay 日志 : 未找到 run\mewobs.log" "overlay log : run\mewobs.log not found") -ForegroundColor Yellow
        }
    }
}

function Invoke-Inject {
    if (-not (Test-GameBuild)) { return }
    $game = Get-GameDir
    $dll = if ($game) { Join-Path $game "mewobs_mod\AbyssCatSorter\AbyssCatSorter.dll" } else { "" }
    $out = & (Join-Path $Tools "inject.ps1") -Dll $dll 2>&1 | Out-String
    $out = $out.Trim()
    if ($out) { Write-Host $out }
    if ($out -notmatch "injected:") {
        if ($out -match "rc=-1") {
            Write-Host (T "注入失败 rc=-1：OpenProcess 打不开游戏进程。常见原因：① Steam/游戏以管理员运行 → 右键 launch.bat「以管理员身份运行」；② 杀毒软件拦截注入 → 把 AbyssCatSorter.dll / inject.ps1 加白名单。" "Injection failed rc=-1: OpenProcess could not open the game process. Common causes: (1) Steam/game runs as administrator -> right-click launch.bat and Run as administrator; (2) antivirus blocks injection -> allow AbyssCatSorter.dll / inject.ps1.") -ForegroundColor Yellow
        }
        throw (T "注入没有成功（游戏可能还没进主菜单）。稍等几秒再试，或选 3 自检看状态。" "Injection failed (the game may not be at the main menu yet). Wait a few seconds and retry, or choose 3 to check.")
    }
    # 2026-12-08：inject.ps1 报 injected 只代表 CreateRemoteThread 成功，不代表 dll 加载成功；
    # 等 1.5 秒查 Modules，否则玩家会看到「注入成功」但 F8 没反应。
    Start-Sleep -Milliseconds 1500
    $proc2 = Get-Game
    if ($proc2 -and -not (Test-Injected $proc2)) {
        throw (T "注入命令成功，但 dll 没有加载（可能被杀软拦截 / dll 损坏）。看 run\mewobs.log 最后几行。" "inject command succeeded but the DLL did not load (antivirus or a broken DLL). Check the end of run\mewobs.log.")
    }
    Write-Host (T "注入成功。进家园后按 F8 打开面板。" "Injection succeeded. Press F8 in your home screen to open the panel.")
}

function Invoke-Uninstall {
    $game = Get-GameDir
    if (-not $game) { throw (T "找不到 Mewgenics 游戏目录（手动装过的话，请手动删除游戏目录下的 mewobs_mod\AbyssCatSorter 文件夹）" "Mewgenics game folder not found (if you installed manually, delete mewobs_mod\AbyssCatSorter by hand)") }
    $dir = Join-Path $game "mewobs_mod\AbyssCatSorter"
    if (-not (Test-Path $dir)) { Write-Host (T "没有找到 $dir —— 可能已经卸载过了。" "$dir not found - maybe already uninstalled."); return }
    $proc = Get-Game
    if ($proc) { Write-Host (T "游戏正在运行（pid=$($proc.Id)）。请先关闭游戏再卸载，否则 dll 被占用删不掉。" "Game is running (pid=$($proc.Id)). Close it before uninstalling, or the dll stays locked."); return }
    Write-Host (T "将删除: $dir" "Removing: $dir")
    try {
        Remove-Item $dir -Recurse -Force -ErrorAction Stop
        Write-Host (T "已卸载：$dir 已删除。" "Uninstalled: $dir deleted.")
    } catch {
        Write-Host (T "删除失败: $($_.Exception.Message)" "Delete failed: $($_.Exception.Message)")
        Write-Host (T "可能被游戏/杀毒占用：关闭游戏和杀毒后重试；仍不行就手动删掉这个文件夹。" "Maybe locked by the game or antivirus; close them and retry, or delete the folder by hand.")
    }
}

function Invoke-Install {
    $game = Get-GameDir
    if (-not $game) { throw (T "找不到 Mewgenics 游戏目录（目录里要有 Mewgenics.exe）。确认 Steam 安装位置，或加 -GameDir <游戏目录> 指定。" "Mewgenics game folder not found (a folder containing Mewgenics.exe). Check your Steam install, or pass -GameDir <game folder>.") }
    $proc = Get-Game
    if ($proc) { throw (T "游戏正在运行（pid=$($proc.Id)）。请先关闭游戏再安装，否则文件被占用。" "Game is running (pid=$($proc.Id)). Close it before installing, or files stay locked.") }
    $dst = Join-Path $game "mewobs_mod\AbyssCatSorter"
    # 2026-12-08：清掉旧的带版本目录（AbyssCatSorter-<ver>），统一装进不带版本的 AbyssCatSorter
    $legacy = Get-ChildItem (Join-Path $game "mewobs_mod") -Directory -Filter "AbyssCatSorter-*" -ErrorAction SilentlyContinue
    foreach ($d in $legacy) {
        Write-Host (T "清理旧版本目录: $($d.FullName)" "Removing old version dir: $($d.FullName)")
        Remove-Item $d.FullName -Recurse -Force -ErrorAction SilentlyContinue
    }
    Write-Host (T "安装到: $dst" "Installing to: $dst")
    New-Item -ItemType Directory -Force $dst | Out-Null
    Copy-Item (Join-Path $Root "*") $dst -Recurse -Force
    Ensure-Abilities
    Write-Host (T "安装完成。以后双击 launch.bat 启动（每次启动会自动刷新猫数据）。" "Installed. Double-click launch.bat to start (cat data refreshes on every launch).")
}

function Ensure-Abilities {
    # 每次启动前用内置 python 从最新存档重新生成 house_abilities（新猫/新存档自动跟上）
    $game = Get-GameDir
    if (-not $game) { return }
    $dst = Join-Path $game "mewobs_mod\AbyssCatSorter"
    $py = Join-Path $dst "tools\python\python.exe"
    $gen = Join-Path $dst "tools\house_abilities.py"
    $out = Join-Path $dst "run\house_abilities.json"
    if ((Test-Path $py) -and (Test-Path $gen)) {
        try {
            & $py $gen --out $out 2>&1 | Out-Null
            Write-Host (T "猫数据已刷新。" "Cat data refreshed.")
        } catch {
            Write-Host (T "猫数据刷新失败（继续启动）: $_" "Cat data refresh failed (continuing): $_")
        }
    }
}

function Start-GameAndInject {
    if (-not (Test-GameBuild)) { return }
    Ensure-Abilities
    $game = Get-GameDir
    if (-not $game) { throw (T "找不到 Mewgenics 游戏目录（需要先运行安装程序；目录里要有 Mewgenics.exe，或加 -GameDir 指定）" "Mewgenics game folder not found (run the installer first; the folder must contain Mewgenics.exe, or pass -GameDir)") }
    $proc = Get-Game
    if (-not $proc) {
        Write-Host (T "游戏未运行，通过 Steam 启动..." "Game not running; launching through Steam...")
        Start-Process "steam://rungameid/686060"
    } else {
        Write-Host (T "游戏已在运行 (pid=$($proc.Id))" "Game already running (pid=$($proc.Id))")
    }
    Invoke-Inject
}

function Show-Menu {
    while ($true) {
        Write-Host ""
        Write-Host "==== Abyss Cat Sorter ===="
        Write-Host (T "  1. 启动游戏并注入（一键）" "  1. Launch game and inject (one-click)")
        Write-Host (T "  2. 仅注入（游戏已开）" "  2. Inject only (game already running)")
        Write-Host (T "  3. 自检" "  3. Self-check")
        Write-Host (T "  4. 重新注入（已注入会提示）" "  4. Re-inject (tells you if already injected)")
        Write-Host (T "  5. 卸载（删除 mewobs_mod\AbyssCatSorter）" "  5. Uninstall (delete mewobs_mod\AbyssCatSorter)")
        Write-Host (T "  0. 退出" "  0. Exit")
        $c = Read-Host (T "选择" "Select")
        switch ($c) {
            "1" { try { Start-GameAndInject } catch { Write-Host (T "失败: $_" "Failed: $_") } ; break }
            "2" { try { Invoke-Inject } catch { Write-Host (T "失败: $_" "Failed: $_") } ; break }
            "3" { Show-Check ; break }
            "4" {
                $p = Get-Game
                if (-not $p) { Write-Host (T "游戏未运行，先启动游戏。" "Game not running; start it first.") }
                elseif (Test-Injected $p) { Write-Host (T "面板已经注入过了。要重新加载请重启游戏再注入。" "Already injected. Restart the game before injecting again.") }
                else { try { Invoke-Inject } catch { Write-Host (T "失败: $_" "Failed: $_") } }
                break
            }
            "5" { try { Invoke-Uninstall } catch { Write-Host (T "失败: $_" "Failed: $_") }; break }
            "0" { return }
            default { Write-Host (T "无效选择" "Invalid choice") }
        }
    }
}

switch ($Action) {
    "start"    { Start-GameAndInject }
    "inject"   { Invoke-Inject }
    "check"    { Show-Check }
    "reinject" {
        $p = Get-Game
        if (-not $p) { throw (T "游戏未运行" "Game is not running") }
        if (Test-Injected $p) { Write-Host (T "已注入，无需重新注入（重载需重启游戏）。" "Already injected; no need to re-inject (a reload needs a game restart).") }
        else { Invoke-Inject }
    }
    "uninstall" { Invoke-Uninstall }
    "install"  { try { Invoke-Install } catch { Write-Host (T "失败: $_" "Failed: $_") } }
    default    { Show-Menu }
}
