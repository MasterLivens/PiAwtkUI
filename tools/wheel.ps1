param([int]$Notches = 3, [int]$Direction = -1, [int]$X = -1, [int]$Y = -1, [string]$Proc = "pigui", [int]$DelayMs = 130)
# 往 piGui 窗口里发鼠标滚轮：Direction=-1 向上（看历史），+1 向下。用 SendInput（mouse_event 有时被系统吞掉）
$src = @'
using System;
using System.Runtime.InteropServices;
public class W {
  [StructLayout(LayoutKind.Sequential)] public struct PPOINT { public int X; public int Y; }
  [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT {
    public int dx; public int dy; public int mouseData; public int dwFlags; public int time; public UIntPtr dwExtraInfo;
  }
  [StructLayout(LayoutKind.Sequential)] public struct INPUT {
    public int type; public MOUSEINPUT mi;
  }
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool GetCursorPos(out PPOINT p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] p, int cbSize);
  public static int Wheel(int delta) {
    INPUT[] inps = new INPUT[1];
    inps[0].type = 0; // INPUT_MOUSE
    inps[0].mi.dx = 0; inps[0].mi.dy = 0;
    inps[0].mi.mouseData = delta;
    inps[0].mi.dwFlags = 0x0800; // MOUSEEVENTF_WHEEL
    inps[0].mi.time = 0; inps[0].mi.dwExtraInfo = UIntPtr.Zero;
    return (int)SendInput(1, inps, Marshal.SizeOf(typeof(INPUT)));
  }
  public static int Jiggle(int x, int y) {
    SetCursorPos(x, y);
    System.Threading.Thread.Sleep(60);
    SetCursorPos(x + 1, y);
    return 1;
  }
}
'@
Add-Type -TypeDefinition $src
$p = Get-Process -Name $Proc -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if ($null -eq $p) { Write-Output "no process"; exit 1 }
[void][W]::SetForegroundWindow($p.MainWindowHandle)
Start-Sleep -Milliseconds 300
$rc = New-Object W+PPOINT
[void][W]::GetCursorPos([ref]$rc)
$cx = if ($X -ge 0) { $X } else { $rc.X }
$cy = if ($Y -ge 0) { $Y } else { $rc.Y }
[void][W]::Jiggle($cx, $cy)
Start-Sleep -Milliseconds 200
$delta = 120 * $Direction
for ($i = 0; $i -lt $Notches; $i++) {
  [void][W]::Wheel($delta)
  Start-Sleep -Milliseconds $DelayMs
}
Write-Output "wheel at $cx,$cy notches=$Notches dir=$Direction"
