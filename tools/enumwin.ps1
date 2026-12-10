# 开发用：列出某个进程的所有顶层窗口（含类名）。
# 用来看“程序除了主窗口还偷偷开了什么窗口”（比如那个黑底控制台 ConsoleWindowClass）。
# 跑法：powershell -NoProfile -ExecutionPolicy Bypass -File tools/enumwin.ps1 -ProcName pigui
param([string]$ProcName = "pigui")
Add-Type -TypeDefinition @"
using System;using System.Text;using System.Runtime.InteropServices;
public class W{
 [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
 public delegate bool EnumProc(IntPtr h, IntPtr l);
 [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
 [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
}
"@
$pids = @(Get-Process $ProcName -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
if ($pids.Count -eq 0) { Write-Output "no process named $ProcName"; exit 1 }
$lines = New-Object System.Collections.ArrayList
[void][W]::EnumWindows({
  param($h, $l)
  $wpid = [uint32]0
  [void][W]::GetWindowThreadProcessId($h, [ref]$wpid)
  if ($pids -contains [int]$wpid) {
    $sb = New-Object System.Text.StringBuilder 256
    [void][W]::GetClassName($h, $sb, 256)
    [void]$lines.Add(("pid={0} vis={1} cls={2}" -f $wpid, [W]::IsWindowVisible($h), $sb.ToString()))
  }
  return $true
}, [IntPtr]::Zero)
$lines | ForEach-Object { Write-Output $_ }
