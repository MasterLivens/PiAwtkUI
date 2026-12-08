param([string]$Action = "restore", [string]$Proc = "pigui")
Add-Type -Name W -Namespace N -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
[DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr hWnd, int x, int y, int w, int h, bool repaint);
[DllImport("user32.dll")] public static extern IntPtr FindWindowW(string c, string title);
'@
$p = Get-Process -Name $Proc -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if ($null -eq $p) { Write-Output "no process"; exit 1 }
$h = $p.MainWindowHandle
switch ($Action) {
  "restore"   { [void][N.W]::ShowWindow($h, 9) }   # SW_RESTORE
  "max"       { [void][N.W]::ShowWindow($h, 3) }   # SW_MAXIMIZE
  "resize"    { [void][N.W]::ShowWindow($h, 9); [void][N.W]::MoveWindow($h, 120, 80, 900, 620, $true) }
}
Write-Output "action=$Action hwnd=$h"
