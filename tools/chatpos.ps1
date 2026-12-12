param([string]$ProcName = "pigui", [int]$CX = 835, [int]$CY = 360)
# 开发用：找 piGui 主窗口（按进程找可见顶层窗口），把客户区原点换算成屏幕坐标，
# 打印「聊天区中心」的屏幕坐标，给 wheel.ps1 / 点击脚本用。
# 注意：param 必须放在第一行，且文件要存成 UTF-8 带 BOM（否则 PowerShell 5.1 按 GBK
# 读中文注释，会把下一行拼掉，param 就没了）。
Add-Type -TypeDefinition @'
using System;using System.Text;using System.Runtime.InteropServices;
public class P{
 public delegate bool EnumProc(IntPtr h, IntPtr l);
 [StructLayout(LayoutKind.Sequential)] public struct R { public int l,t,r,b; }
 [StructLayout(LayoutKind.Sequential)] public struct PT { public int x,y; }
 [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
 [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
 [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
 [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out R r);
 [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref PT p);
 [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
 public static IntPtr Find(uint pid) {
  IntPtr found = IntPtr.Zero;
  EnumWindows(delegate(IntPtr h, IntPtr l) {
    uint wp; GetWindowThreadProcessId(h, out wp);
    if (wp == pid && IsWindowVisible(h)) {
      StringBuilder sb = new StringBuilder(256);
      GetClassName(h, sb, 256);
      if (sb.ToString() != "ConsoleWindowClass") { found = h; return false; }
    }
    return true;
  }, IntPtr.Zero);
  return found;
 }
}
'@
$p = Get-Process -Name $ProcName -ErrorAction SilentlyContinue | Select-Object -First 1
if ($null -eq $p) { Write-Output "no process"; exit 1 }
$h = [P]::Find([uint32]$p.Id)
if ($h -eq [IntPtr]::Zero) { Write-Output "no window for pid $($p.Id)"; exit 1 }
[void][P]::SetForegroundWindow($h)
$cr = New-Object P+R
[void][P]::GetClientRect($h, [ref]$cr)
$pt = New-Object P+PT
[void][P]::ClientToScreen($h, [ref]$pt)
Write-Output ("pid={0} hwnd={1} client={2}x{3} originScreen={4},{5}" -f $p.Id, $h, $cr.r, $cr.b, $pt.x, $pt.y)
Write-Output ("CHAT={0},{1}" -f ($pt.x + $CX), ($pt.y + $CY))
Write-Output ("SIDE={0},{1}" -f ($pt.x + 120), ($pt.y + 300))
