# 打 portable 包：dist\piGui-<版本>-win-x64\ 加同名 zip。
#   powershell -File tools/pack.ps1                 # 版本从 CMakeLists 里读
#   powershell -File tools/pack.ps1 -Version 0.0.2  # 指定版本
# 包里只放：pigui.exe + awtk.dll + SDL2.dll + res/assets/default + 说明文件。
# 微软字体一律不带（运行时从系统字体目录读），pi 本体也不带。
param(
  [string]$Version = "",
  [string]$Build = "build_ft",
  [string]$Out = "dist"
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

if ($Version -eq "") {
  $line = Select-String -Path CMakeLists.txt -Pattern 'set\(PIGUI_VERSION "([^"]+)"' | Select-Object -First 1
  if ($null -eq $line) { throw "CMakeLists.txt 里找不到 PIGUI_VERSION" }
  $Version = $line.Matches[0].Groups[1].Value
}

$exe = Join-Path $Build "pigui.exe"
if (-not (Test-Path $exe)) { throw "找不到 $exe，先 cmake --build $Build" }

$name = "piGui-$Version-win-x64"
$stage = Join-Path $Out $name
$zip = Join-Path $Out "$name.zip"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
if (Test-Path $zip) { Remove-Item -Force $zip }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

foreach ($f in @("pigui.exe", "awtk.dll", "SDL2.dll")) {
  $src = Join-Path $Build $f
  if (-not (Test-Path $src)) { throw "缺 $src（AWTK 没编好？）" }
  Copy-Item $src $stage
}
# 资源：只要 default 主题（pis* 是老的缩放主题产物，现在不用了）
New-Item -ItemType Directory -Force -Path (Join-Path $stage "res\assets") | Out-Null
Copy-Item -Recurse "res\assets\default" (Join-Path $stage "res\assets\default")
Get-ChildItem -Path (Join-Path $stage "res\assets") -Directory | Where-Object { $_.Name -like "pis*" } |
  Remove-Item -Recurse -Force
Copy-Item README.md $stage
Copy-Item THIRD-PARTY.md $stage
if (Test-Path LICENSE) { Copy-Item LICENSE $stage }

# exe 属性里的版本号（version.rc）——打出来的包要能看见版本，不然标 0.0.1 是空口白话
$vi = (Get-Item $exe).VersionInfo
Write-Output ("pigui.exe 文件版本 = " + $vi.FileVersion + "  产品版本 = " + $vi.ProductVersion)
if ($vi.FileVersion -notlike "$Version*") {
  Write-Warning "exe 里的版本($($vi.FileVersion))和包名($Version)对不上：CMakeLists 里改了版本要重新 configure+build"
}

Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

$z = Get-Item $zip
$sha = (Get-FileHash -Algorithm SHA256 $zip).Hash
Write-Output ("包目录 = " + $stage)
Write-Output ("包文件 = " + $zip + "  " + [math]::Round($z.Length / 1MB, 2) + " MB")
Write-Output ("SHA256 = " + $sha)
Write-Output ("内容：")
$stageFull = (Resolve-Path $stage).Path
Get-ChildItem -Recurse $stage | ForEach-Object {
  $rel = $_.FullName.Substring($stageFull.Length + 1)
  if ($_.PSIsContainer) { Write-Output ("  [dir ] " + $rel) }
  else { Write-Output ("  [file] " + $rel + "  " + [math]::Round($_.Length / 1KB, 1) + " KB") }
}
