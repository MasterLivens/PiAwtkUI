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
# 软件渲染版（没显卡驱动 / 远程桌面 / 虚拟机的机器用）：没编就只发 GPU 版，但要提醒
foreach ($f in @("pigui-soft.exe", "awtk_soft.dll")) {
  $src = Join-Path $Build $f
  if (Test-Path $src) { Copy-Item $src $stage }
  else { Write-Warning ("没有 " + $f + "：这个包在没有 OpenGL 的机器上只能弹提示，跑不起来") }
}
# 资源：只要 default 主题（pis* 是老的缩放主题产物，现在不用了）
New-Item -ItemType Directory -Force -Path (Join-Path $stage "res\assets") | Out-Null
Copy-Item -Recurse "res\assets\default" (Join-Path $stage "res\assets\default")
Get-ChildItem -Path (Join-Path $stage "res\assets") -Directory | Where-Object { $_.Name -like "pis*" } |
  Remove-Item -Recurse -Force
Copy-Item README.md $stage
Copy-Item THIRD-PARTY.md $stage
if (Test-Path LICENSE) { Copy-Item LICENSE $stage }

# 包里带一份简短说明（含日志位置）：出问题时知道把哪个文件发回来
$readme = @"
piGui $Version（Windows x64 免安装版）

跑法：pigui.exe <项目目录>（或双击打开后在左边点“打开”选项目）
前提：这台机器装了 pi（~\.pi\agent\bin\pi-launcher.js 或 PATH 里有 pi）和 Node.js；
没装也能开界面，但会提示“找不到 pi”。

没有 OpenGL 的机器（没装显卡驱动、远程桌面、只有“基本显示适配器”、虚拟机）：
pigui.exe 会先探一下 OpenGL，不够就自动换成同目录的 pigui-soft.exe（软件渲染，CPU 画）。
两个进程写同一份 pigui.log，看“步骤：”那几行就知道走的哪条路。
软件渲染这条路没有真彩色 emoji（emoji 是黑白的）。
想强制走软件渲染：设环境变量 PIGUI_SOFT=1；只想试 GPU：PIGUI_FORCE_GL=1。

打不开 / 闪退 / 界面空白时：把 pigui.exe 旁边的 pigui.log 整个发给开发者。
里面记了命令行、系统版本、资源目录、字体来源、会话目录、pi 找没找到；
崩了还会记异常代码和“模块 + 偏移”。日志路径在程序“关于”页顶部也写着。
（不想写日志：PIGUI_NOLOG=1；想换个位置：PIGUI_LOG=完整路径）

彩色 emoji 图形：Twemoji © X Inc.，CC-BY 4.0（github.com/mozilla/twemoji-colr）
内置回退字体：AWTK default.ttf / default_full.ttf（不打包微软字体，运行时读系统的）
"@
Set-Content -Path (Join-Path $stage "README.txt") -Value $readme -Encoding UTF8

# exe 属性里的版本号（version.rc）——打出来的包要能看见版本，不然标 0.0.1 是空口白话
$vi = (Get-Item $exe).VersionInfo
Write-Output ("pigui.exe 文件版本 = " + $vi.FileVersion + "  产品版本 = " + $vi.ProductVersion)
$vi2 = (Get-Item (Join-Path $stage "pigui-soft.exe") -ErrorAction SilentlyContinue).VersionInfo
if ($null -ne $vi2 -and $vi2.FileVersion -notlike "$Version*") {
  Write-Warning ("pigui-soft.exe 里的版本(" + $vi2.FileVersion + ") 和包名(" + $Version + ") 对不上")
}
if ($vi.FileVersion -notlike "$Version*") {
  $w = "exe 里的版本(" + $vi.FileVersion + ") 和包名(" + $Version + ") 对不上。"
  $w = $w + "CACHE 里会留着旧版本号：cmake -S . -B build_ft -DPIGUI_VERSION=" + $Version + " 然后重新 build。"
  Write-Warning $w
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
