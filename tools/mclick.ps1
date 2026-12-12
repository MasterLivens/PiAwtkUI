param([int]$X = -1, [int]$Y = -1, [string]$Mods = "", [switch]$Right, [int]$PauseMs = 120)
# 开发用：往 piGui 发一发真鼠标点击（SendInput），可带 Ctrl/Shift/Alt（$Mods 例："ctrl"、"ctrl+shift"）。
# 多选那条路靠窗口层镜像的修饰键状态（app.c 的 on_key_mod），所以必须先把修饰键按下去。
# 注意：param 放第一行、文件存 UTF-8 带 BOM，否则 PowerShell 5.1 会把中文注释和 param 粘一行。
$src = @'
using System;using System.Runtime.InteropServices;
public class C {
  [StructLayout(LayoutKind.Sequential)] public struct MI {
    public int dx; public int dy; public int mouseData; public uint dwFlags; public uint time; public UIntPtr dwExtraInfo;
  }
  [StructLayout(LayoutKind.Sequential)] public struct KI { public ushort vk; public ushort scan; public uint flags; public uint time; public UIntPtr extra; }
  [StructLayout(LayoutKind.Explicit)] public struct INPUT {
    [FieldOffset(0)] public int type; [FieldOffset(8)] public KI ki; [FieldOffset(8)] public MI mi; }
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] p, int cbSize);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  static INPUT Move(int x, int y) {
    INPUT i = new INPUT(); i.type = 0;
    i.mi.dx = x; i.mi.dy = y; i.mi.dwFlags = 0x8000 | 0x0001; // ABSOLUTE | MOVE
    i.mi.dx = (int)((x * 65535.0) / (System.Windows.Forms.Screen.PrimaryScreen.Bounds.Width - 1));
    i.mi.dy = (int)((y * 65535.0) / (System.Windows.Forms.Screen.PrimaryScreen.Bounds.Height - 1));
    return i;
  }
  static INPUT Btn(uint f, int data) { INPUT i = new INPUT(); i.type = 0; i.mi.dwFlags = f; i.mi.mouseData = data; return i; }
  static INPUT Key(ushort vk, uint f) { INPUT i = new INPUT(); i.type = 1; i.ki.vk = vk; i.ki.flags = f; return i; }
  static ushort Vk(string k) {
    if (k == "ctrl") return 0x11; if (k == "shift") return 0x10; if (k == "alt") return 0x12; return 0;
  }
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  public static int Click(int x, int y, string mods, bool right) {
    System.Collections.Generic.List<INPUT> list = new System.Collections.Generic.List<INPUT>();
    foreach (string m in mods.Split(new char[]{'+',' ',','})) {
      ushort vk = Vk(m.Trim());
      if (vk != 0) list.Add(Key(vk, 0));
    }
    SetCursorPos(x, y);
    System.Threading.Thread.Sleep(80);
    uint down = right ? 0x0008u : 0x0002u;  // RIGHTDOWN / LEFTDOWN
    uint up   = right ? 0x0010u : 0x0004u;  // RIGHTUP / LEFTUP
    list.Add(Btn(down, 0));
    list.Add(Btn(up, 0));
    foreach (string m in mods.Split(new char[]{'+',' ',','})) {
      ushort vk = Vk(m.Trim());
      if (vk != 0) list.Add(Key(vk, 2)); // KEYUP
    }
    INPUT[] arr = list.ToArray();
    return (int)SendInput((uint)arr.Length, arr, System.Runtime.InteropServices.Marshal.SizeOf(typeof(INPUT)));
  }
}
'@
Add-Type -TypeDefinition $src -ReferencedAssemblies System.Windows.Forms, System.Drawing
Add-Type -AssemblyName System.Windows.Forms
$p = Get-Process -Name pigui -ErrorAction SilentlyContinue | Select-Object -First 1
if ($null -eq $p) { Write-Output "no pigui"; exit 1 }
$scr = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
Write-Output ("click x={0} y={1} mods={2} right={3}" -f $X, $Y, $Mods, $Right.IsPresent)
$rv = [C]::Click($X, $Y, $Mods, $Right.IsPresent)
Write-Output ("SendInput 进了 " + $rv + " 条事件")
