param([string]$Keys = "^=", [string]$Proc = "pigui", [int]$Repeat = 1)
Add-Type -AssemblyName System.Windows.Forms
Add-Type -Name K -Namespace KK -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
[DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr hWnd);
'@
$p = Get-Process -Name $Proc -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if ($null -eq $p) { Write-Output "no process"; exit 1 }
[void][KK.K]::BringWindowToTop($p.MainWindowHandle)
[void][KK.K]::SetForegroundWindow($p.MainWindowHandle)
Start-Sleep -Milliseconds 400
for ($i = 0; $i -lt $Repeat; $i++) {
  [System.Windows.Forms.SendKeys]::SendWait($Keys)
  Start-Sleep -Milliseconds 250
}
Write-Output "sent=$Keys repeat=$Repeat"
