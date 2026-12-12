param([int]$X1 = 100, [int]$Y1 = 100, [int]$X2 = 100, [int]$Y2 = 300, [int]$Steps = 20, [int]$PauseMs = 25)
# 开发用：真鼠标拖拽（SendInput）：从 X1,Y1 按住左键挪到 X2,Y2。
# 测滚动条滑块、拖窗口里的东西用。param 必须第一行、文件存 UTF-8 带 BOM。
$src = @'
using System;using System.Runtime.InteropServices;
public class D {
  [StructLayout(LayoutKind.Sequential)] public struct MI {
    public int dx; public int dy; public int mouseData; public uint dwFlags; public uint time; public UIntPtr dwExtraInfo;
  }
  [StructLayout(LayoutKind.Sequential)] public struct KI { public ushort vk; public ushort scan; public uint flags; public uint time; public UIntPtr extra; }
  [StructLayout(LayoutKind.Explicit)] public struct INPUT {
    [FieldOffset(0)] public int type; [FieldOffset(8)] public KI ki; [FieldOffset(8)] public MI mi; }
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] p, int cbSize);
  static int W { get { return System.Windows.Forms.Screen.PrimaryScreen.Bounds.Width; } }
  static int H { get { return System.Windows.Forms.Screen.PrimaryScreen.Bounds.Height; } }
  static INPUT Move(int x, int y) {
    INPUT i = new INPUT(); i.type = 0; i.mi.dwFlags = 0x8000 | 0x0001;
    i.mi.dx = (int)((x * 65535.0) / (W - 1)); i.mi.dy = (int)((y * 65535.0) / (H - 1));
    return i;
  }
  static INPUT Btn(uint f) { INPUT i = new INPUT(); i.type = 0; i.mi.dwFlags = f; return i; }
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  public static void Down(int x, int y) {
    SetCursorPos(x, y);
    System.Threading.Thread.Sleep(120);
    INPUT[] a = new INPUT[]{ Btn(0x0002u) };
    Console.WriteLine("down=" + SendInput(1, a, System.Runtime.InteropServices.Marshal.SizeOf(typeof(INPUT))));
  }
  public static void Go(int x, int y) { SetCursorPos(x, y); }
  public static void Up() {
    INPUT[] a = new INPUT[]{ Btn(0x0004u) };
    Console.WriteLine("up=" + SendInput(1, a, System.Runtime.InteropServices.Marshal.SizeOf(typeof(INPUT))));
  }
}
'@
Add-Type -TypeDefinition $src -ReferencedAssemblies System.Windows.Forms, System.Drawing
Add-Type -AssemblyName System.Windows.Forms
[D]::Down($X1, $Y1)
for ($i = 1; $i -le $Steps; $i++) {
  $x = [int]($X1 + ($X2 - $X1) * $i / $Steps)
  $y = [int]($Y1 + ($Y2 - $Y1) * $i / $Steps)
  [D]::Go($x, $y)
  Start-Sleep -Milliseconds $PauseMs
}
[D]::Up()
Write-Output ("drag {0},{1} -> {2},{3}" -f $X1, $Y1, $X2, $Y2)
