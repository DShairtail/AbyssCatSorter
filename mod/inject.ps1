# inject.ps1 — 把 mewobs.dll 注入已启动的 Mewgenics 进程（不经过 chainloader/Mewtator）。
# 2026-12-03 建。前提：游戏已启动（Mewgenics.exe 在跑）、mods\mewobs.dll 已移走。
# 原理：OpenProcess -> VirtualAllocEx 写 DLL 路径 -> CreateRemoteThread(LoadLibraryA)。
# 用法：pwsh -File tools\mewgenics-obs\tools\inject.ps1 [-Dll <path>] [-WaitSec 60]
param(
    [string]$Dll = "",
    [int]$WaitSec = 60
)

# 2026-12-09：不再写死旧目录（AbyssCatSorter-0.1）和固定盘符。
# 正常由 sorter.ps1 传 -Dll（安装目录的 dll）；未传时退回包内副本，只作兜底。
if (-not $Dll) {
    $Dll = Join-Path $PSScriptRoot "..\AbyssCatSorter.dll"
    Write-Output "warning: -Dll not provided; using package copy: $Dll"
}

$ErrorActionPreference = 'Stop'
if (-not (Test-Path $Dll)) { throw "missing dll: $Dll" }
$full = (Resolve-Path $Dll).Path

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class Inj {
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr OpenProcess(int access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr VirtualAllocEx(IntPtr h, IntPtr addr, UIntPtr size, uint alloc, uint prot);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern bool WriteProcessMemory(IntPtr h, IntPtr addr, byte[] buf, UIntPtr size, out UIntPtr written);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr GetProcAddress(IntPtr mod, string name);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr GetModuleHandle(string name);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern IntPtr CreateRemoteThread(IntPtr h, IntPtr attr, UIntPtr stack, IntPtr start, IntPtr param, uint flags, out uint tid);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll", SetLastError = true)] public static extern bool CloseHandle(IntPtr h);

    public static int Inject(int pid, string dllPath) {
        IntPtr hProc = OpenProcess(0x1F0FFF, false, pid);   // PROCESS_ALL_ACCESS
        if (hProc == IntPtr.Zero) return -1;
        try {
            byte[] bytes = System.Text.Encoding.Unicode.GetBytes(dllPath + "\0");
            IntPtr mem = VirtualAllocEx(hProc, IntPtr.Zero, (UIntPtr)bytes.Length, 0x3000, 0x04); // COMMIT|RESERVE, RW
            if (mem == IntPtr.Zero) return -2;
            UIntPtr written;
            if (!WriteProcessMemory(hProc, mem, bytes, (UIntPtr)bytes.Length, out written)) return -3;
            IntPtr k32 = GetModuleHandle("kernel32.dll");
            IntPtr load = GetProcAddress(k32, "LoadLibraryW");
            uint tid;
            IntPtr thread = CreateRemoteThread(hProc, IntPtr.Zero, UIntPtr.Zero, load, mem, 0, out tid);
            if (thread == IntPtr.Zero) return -4;
            WaitForSingleObject(thread, 15000);
            CloseHandle(thread);
            return 0;
        } finally {
            CloseHandle(hProc);
        }
    }
}
'@

$deadline = (Get-Date).AddSeconds($WaitSec)
Write-Output "等待游戏窗口（最多 $WaitSec 秒）..."
$proc = $null
while ((Get-Date) -lt $deadline) {
    # 只选「活的、有窗口」的进程；僵尸（HasExited / 0 线程 / 无窗口）一律不选，
    # 否则 OpenProcess 失败（Access denied）或注入到已退出的进程（rc=-2）。
    $proc = Get-Process Mewgenics -ErrorAction SilentlyContinue | Where-Object {
        -not $_.HasExited -and $_.Threads.Count -gt 0 -and $_.MainWindowTitle -ne ''
    } | Select-Object -First 1
    if ($proc) { break }
    Start-Sleep -Milliseconds 500
}
if (-not $proc) { throw "no live Mewgenics window (waited ${WaitSec}s); zombie processes are ignored" }
Start-Sleep -Seconds 2   # 让游戏把主模块/线程起来
$rc = [Inj]::Inject($proc.Id, $full)
if ($rc -ne 0) {
    if ($rc -eq -1) {
        throw "inject failed rc=-1 (OpenProcess): 打不开游戏进程。常见原因：Steam/游戏以管理员运行 → 右键 launch.bat「以管理员身份运行」；或杀毒软件拦截注入 → 把 AbyssCatSorter.dll / inject.ps1 加白名单。(pid=$($proc.Id))"
    }
    throw "inject failed rc=$rc (pid=$($proc.Id))"
}
Write-Output "injected: $full -> pid=$($proc.Id)"
