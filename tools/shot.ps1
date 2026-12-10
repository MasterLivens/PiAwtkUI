param(
  [string]$Out = "D:\Work\piGui\shot.png",
  [string]$ProcName = "pigui",
  [string]$Title = "",
  [switch]$Full,
  [switch]$NoRaise
)

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class Win32 {
  [StructLayout(LayoutKind.Sequential)]
  public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
}
"@

if ($Full) {
  # whole virtual screen: use this when a native dialog (folder picker) is open,
  # because the dialog is a separate window and raising the main window can hide it
  $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
  $bmp = New-Object System.Drawing.Bitmap($b.Width, $b.Height)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
  $bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
  $g.Dispose()
  $bmp.Dispose()
  Write-Output "saved $Out (screen $($b.Width)x$($b.Height))"
  exit 0
}

$p = $null
if ($Title -ne "") {
  $p = Get-Process | Where-Object { $_.MainWindowTitle -like "*$Title*" } | Select-Object -First 1
} else {
  $p = Get-Process -Name $ProcName -ErrorAction SilentlyContinue | Select-Object -First 1
}
if ($null -eq $p -or $p.MainWindowHandle -eq [IntPtr]::Zero) {
  Write-Error "window not found"
  exit 1
}
if (-not $NoRaise) {
  [void][Win32]::ShowWindow($p.MainWindowHandle, 5)
  [void][Win32]::SetForegroundWindow($p.MainWindowHandle)
  Start-Sleep -Milliseconds 400
}

$rect = New-Object Win32+RECT
[void][Win32]::GetWindowRect($p.MainWindowHandle, [ref]$rect)
$w = $rect.Right - $rect.Left
$h = $rect.Bottom - $rect.Top
if ($w -le 0 -or $h -le 0) { Write-Error "bad rect"; exit 1 }

$bmp = New-Object System.Drawing.Bitmap($w, $h)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($rect.Left, $rect.Top, 0, 0, (New-Object System.Drawing.Size($w, $h)))
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$g.Dispose()
$bmp.Dispose()
Write-Output "saved $Out (${w}x${h})"
