# 打 portable 包：dist\piGui-<版本>-win-x64\ 加同名 zip。
#   powershell -File tools/pack.ps1                 # 版本从 CMakeLists 里读
#   powershell -File tools/pack.ps1 -Version 0.0.2  # 指定版本
# 包里放：pigui.exe + awtk.dll + awtk_be_gl3.dll + awtk_be_soft.dll + SDL2.dll + 递归补齐的 MinGW 运行库 dll（libstdc++-6 / libgcc_s_seh-1 / libwinpthread-1 等）+ res/assets/default + res/i18n + 说明文件（README.md、README.zh-CN.md、THIRD-PARTY.md、LICENSE，以及脚本写的 README.txt）。
# 微软字体一律不带（运行时从系统字体目录读），pi 本体也不带。
# 注意：这个文件必须是带 BOM 的 UTF-8；而且普通字符串里别用弯引号（“ ”）——
# PowerShell 5.1 把它们当引号 token，会解析错误（here-string 里没事）。
param(
  [string]$Version = "",
  [string]$Build = "build_ft",
  [string]$Out = "dist"
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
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

# 找编译器目录里的工具/运行库（w64devkit / MSYS2 mingw64 / PATH）
function Get-ToolDirs {
  $dirs = New-Object System.Collections.ArrayList
  $add = {
    param($d)
    if ($null -ne $d -and $d -ne "") {
      $d = $d.Trim().Trim('"')
      if ($d -ne "" -and (Test-Path -LiteralPath $d)) {
        if (-not ($dirs -contains $d)) { [void]$dirs.Add($d) }
      }
    }
  }
  & $add $Build
  & $add $stage
  # CI 里 pwsh 的 PATH 不一定带着 MSYS2 的 mingw64/bin；从 CMakeCache 找编译器目录
  $cache = Join-Path $Build "CMakeCache.txt"
  if (Test-Path -LiteralPath $cache) {
    foreach ($pat in @('^CMAKE_C_COMPILER:[A-Z]+=(.+)$', '^CMAKE_CXX_COMPILER:[A-Z]+=(.+)$')) {
      $m = Select-String -Path $cache -Pattern $pat | Select-Object -First 1
      if ($null -ne $m) {
        $cc = $m.Matches[0].Groups[1].Value.Trim()
        if ($cc -ne "") { & $add (Split-Path -Parent $cc) }
      }
    }
  }
  foreach ($n in @("gcc.exe", "g++.exe", "objdump.exe", "strip.exe")) {
    $c = Get-Command $n -ErrorAction SilentlyContinue
    if ($null -ne $c -and $null -ne $c.Source) { & $add (Split-Path -Parent $c.Source) }
  }
  foreach ($d in @("D:\w64devkit\bin", "C:\msys64\mingw64\bin", "C:\msys64\ucrt64\bin",
                   "C:\msys64\clang64\bin", "C:\msys64\usr\bin", "C:\mingw64\bin")) {
    & $add $d
  }
  if ($null -ne $env:PATH) {
    foreach ($d in ($env:PATH -split ';')) { & $add $d }
  }
  return $dirs
}

function Find-Tool([string]$Name) {
  $c = Get-Command $Name -ErrorAction SilentlyContinue
  if ($null -ne $c -and $null -ne $c.Source) { return $c.Source }
  foreach ($d in (Get-ToolDirs)) {
    $p = Join-Path $d $Name
    if (Test-Path -LiteralPath $p) { return $p }
  }
  return $null
}

function Find-RuntimeDll([string]$Name) {
  foreach ($d in (Get-ToolDirs)) {
    $p = Join-Path $d $Name
    if (Test-Path -LiteralPath $p) { return $p }
  }
  $gcc = Find-Tool "gcc.exe"
  if ($null -ne $gcc) {
    try {
      $p = & $gcc "-print-file-name=$Name" 2>$null
      if ($null -ne $p -and $p -ne "" -and (Test-Path -LiteralPath $p)) { return $p }
    } catch {}
  }
  return $null
}

function Get-PeImports([string]$File, [string]$Objdump) {
  $out = New-Object System.Collections.ArrayList
  $lines = & $Objdump -p $File 2>$null
  foreach ($ln in $lines) {
    if ($ln -match 'DLL Name:\s*(.+?)\s*$') {
      $n = $Matches[1].Trim()
      if ($n -ne "" -and -not ($out -contains $n)) { [void]$out.Add($n) }
    }
  }
  return $out
}

foreach ($f in @("pigui.exe", "awtk.dll", "SDL2.dll")) {
  $src = Join-Path $Build $f
  if (-not (Test-Path $src)) { throw "缺 $src（AWTK 没编好？）" }
  Copy-Item $src $stage
}
# 渲染后端 dll：gl3 = 有 OpenGL 的机器，soft = 没有 OpenGL 的机器（远程桌面 / 虚拟机 / 没驱动）。
# 缺哪个就少一条路，能跑但要提醒。
foreach ($f in @("awtk_be_gl3.dll", "awtk_be_soft.dll")) {
  $src = Join-Path $Build $f
  if (Test-Path $src) { Copy-Item $src $stage }
  else {
    Write-Warning ("没有 " + $f + "：这一条渲染路没了。软渲染那份在「没 OpenGL 的机器」上是唯一的出路。")
    Write-Warning "  AWTK 要用 -DAWTK_BACKEND_PLUGINS=ON 配，详见 docs/BUILDING.zh-CN.md 的「构建」。"
  }
}

# 递归补齐非系统 DLL 依赖：MinGW 运行库（libstdc++-6.dll / libgcc_s_seh-1.dll /
# libwinpthread-1.dll）默认不在 exe 旁边，不拷的话新电脑会直接弹“找不到 xxx.dll”。
$objdump = Find-Tool "objdump.exe"
if ($null -ne $objdump) {
  $stageMap = @{}
  $sys32 = Join-Path $env:SystemRoot "System32"
  $systemDlls = @(
    "KERNEL32.dll", "USER32.dll", "GDI32.dll", "ADVAPI32.dll", "SHELL32.dll", "OLE32.dll",
    "OLEAUT32.dll", "COMdlg32.dll", "COMCTL32.dll", "WS2_32.dll", "WSOCK32.dll", "IPHLPAPI.DLL",
    "IMM32.dll", "VERSION.dll", "WINMM.dll", "OPENGL32.dll", "GLU32.dll", "UXTHEME.dll",
    "DWMAPI.dll", "DBGHELP.dll", "PSAPI.dll", "SETUPAPI.dll", "SHLWAPI.dll", "RPCRT4.dll",
    "SECUR32.dll", "CRYPT32.dll", "BCRYPT.dll", "msvcrt.dll", "ucrtbase.dll", "WININET.dll",
    "WINHTTP.dll", "WLDAP32.dll", "NETAPI32.dll", "USERENV.dll", "CFGMGR32.dll", "D3D9.dll",
    "D3D11.dll", "DXGI.dll", "DINPUT8.dll", "XINPUT.dll"
  )
  $systemSet = @{}
  foreach ($n in $systemDlls) { $systemSet[$n.ToLowerInvariant()] = $true }
  $queue = New-Object System.Collections.ArrayList
  foreach ($f in (Get-ChildItem -Path $stage -File | Where-Object { $_.Extension -match '^\.(exe|dll)$' })) {
    $stageMap[$f.Name.ToLowerInvariant()] = $f.FullName
    [void]$queue.Add($f.FullName)
  }
  $copiedRuntime = New-Object System.Collections.ArrayList
  for ($qi = 0; $qi -lt $queue.Count; $qi++) {
    $cur = $queue[$qi]
    foreach ($imp in (Get-PeImports $cur $objdump)) {
      $low = $imp.ToLowerInvariant()
      if ($stageMap.ContainsKey($low)) { continue }
      if ($low.StartsWith("api-ms-") -or $low.StartsWith("ext-ms-")) { continue }
      if ($systemSet.ContainsKey($low)) { continue }
      if ($null -ne $sys32 -and (Test-Path -LiteralPath (Join-Path $sys32 $imp))) { continue }
      $found = Find-RuntimeDll $imp
      if ($null -eq $found) {
        throw "依赖 $imp（由 $(Split-Path -Leaf $cur) 引用）找不到：请确认 MinGW 运行库在 PATH 或 C:\msys64\mingw64\bin / D:\w64devkit\bin"
      }
      $dest = Join-Path $stage (Split-Path -Leaf $found)
      Copy-Item -Force $found $dest
      $stageMap[$low] = $dest
      [void]$queue.Add($dest)
      [void]$copiedRuntime.Add((Split-Path -Leaf $found))
    }
  }
  if ($copiedRuntime.Count -gt 0) {
    Write-Output ("补齐运行库 DLL：" + (($copiedRuntime | Sort-Object -Unique) -join ", "))
  }
  # 再扫最后一遍，确认 stage 里所有二进制引用的非系统 DLL 都在包里
  $missing = New-Object System.Collections.ArrayList
  foreach ($f in (Get-ChildItem -Path $stage -File | Where-Object { $_.Extension -match '^\.(exe|dll)$' })) {
    foreach ($imp in (Get-PeImports $f.FullName $objdump)) {
      $low = $imp.ToLowerInvariant()
      if ($stageMap.ContainsKey($low)) { continue }
      if ($low.StartsWith("api-ms-") -or $low.StartsWith("ext-ms-")) { continue }
      if ($systemSet.ContainsKey($low)) { continue }
      if ($null -ne $sys32 -and (Test-Path -LiteralPath (Join-Path $sys32 $imp))) { continue }
      if (-not ($missing -contains $imp)) { [void]$missing.Add($imp) }
    }
  }
  if ($missing.Count -gt 0) {
    throw ("包里仍缺依赖 dll：" + ($missing -join ", "))
  }
} else {
  Write-Warning "找不到 objdump.exe，跳过 DLL 依赖扫描，改为按已知名单补 MinGW 运行库"
  foreach ($f in @("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")) {
    $found = Find-RuntimeDll $f
    if ($null -ne $found) {
      Copy-Item -Force $found $stage
      Write-Output ("补齐运行库 DLL：" + $f)
    } else {
      Write-Warning ("找不到 " + $f + "：请在 MinGW 编译器 bin 目录或 C:\msys64\mingw64\bin 下确认")
    }
  }
}

# 打包目录内的 exe/dll 自动 strip 调试符号（不动 build 目录，保留本地调试符号）
$stripExe = Find-Tool "strip.exe"
if ($null -ne $stripExe) {
  $bins = Get-ChildItem -Path (Join-Path $stage "*") -Include "*.exe","*.dll" -File
  if ($bins.Count -gt 0) {
    Write-Output ("使用 " + $stripExe + " 剥离调试符号...")
    & $stripExe --strip-unneeded ($bins | ForEach-Object { $_.FullName })
  }
} else {
  Write-Warning "未找到 strip.exe，跳过符号剥离"
}
# 资源：只要 default 主题（pis* 是老的缩放主题产物，现在不用了）+ 语言表（res\i18n）
New-Item -ItemType Directory -Force -Path (Join-Path $stage "res\assets") | Out-Null
Copy-Item -Recurse "res\assets\default" (Join-Path $stage "res\assets\default")
Get-ChildItem -Path (Join-Path $stage "res\assets") -Directory | Where-Object { $_.Name -like "pis*" } |
  Remove-Item -Recurse -Force
# 语言表不带就只会显示英文（res\i18n\zh.txt 这种）
if (Test-Path "res\i18n") {
  New-Item -ItemType Directory -Force -Path (Join-Path $stage "res\i18n") | Out-Null
  Copy-Item -Recurse -Force "res\i18n\*" (Join-Path $stage "res\i18n")
} else {
  Write-Warning "没有 res\i18n：包里只有英文界面（跑一下 python tools/gen_i18n.py）"
}
# 远程会话 agent：应用内置在 res\assets\default\raw\agent\pigui-agent.js；
# 另外在包根目录放一份，方便用户在另一台机器上直接 `node pigui-agent.js ...` 启动。
$agentSrc = "res\assets\default\raw\agent\pigui-agent.js"
if (-not (Test-Path $agentSrc)) { throw "找不到 $agentSrc（发布包必须包含远程会话代理）" }
Copy-Item $agentSrc (Join-Path $stage "pigui-agent.js") -Force
# MCP 桥与回源 helper（供“复制 MCP 配置”与远端部署使用）
if (Test-Path "tools\pigui-mcp.js") {
  New-Item -ItemType Directory -Force -Path (Join-Path $stage "tools") | Out-Null
  Copy-Item "tools\pigui-mcp.js" (Join-Path $stage "tools\pigui-mcp.js") -Force
  if (Test-Path "tools\pigui-rt.js") { Copy-Item "tools\pigui-rt.js" (Join-Path $stage "tools\pigui-rt.js") -Force }
}
Copy-Item README.md $stage
if (Test-Path README.zh-CN.md) { Copy-Item README.zh-CN.md $stage } else { Write-Warning "没有 README.zh-CN.md（中文说明没进包）" }
Copy-Item THIRD-PARTY.md $stage
if (-not (Test-Path LICENSE)) { throw "缺 LICENSE" }
Copy-Item LICENSE $stage

# 包里带一份简短说明（含日志位置）：出问题时知道把哪个文件发回来
$readme = @"
piGui $Version（Windows x64 免安装版）

跑法：pigui.exe <项目目录>（或双击打开后点左栏最上面的 📂 图标选项目）
前提：这台机器装了 pi（~\.pi\agent\bin\pi-launcher.js 或 PATH 里有 pi）和 Node.js；
没装也能开界面，但会提示“找不到 pi”。

没有 OpenGL 的机器（没装显卡驱动、远程桌面、只有“基本显示适配器”、虚拟机）：
不用换程序——pigui.exe 启动时自己挑渲染后端 dll：先试 awtk_be_gl3.dll（要 OpenGL >= 3.0），
挑不上就用 awtk_be_soft.dll（CPU 画）。两个后端都有彩色 emoji。
强制走软件渲染：PIGUI_SOFT=1（等价于 AWTK_BACKEND=soft）；
AWTK_BACKEND=gl3|soft|完整 dll 路径，AWTK_BACKEND_DIR=后端 dll 所在目录；
AWTK_GL_MIN=4.5 改 GPU 后端的 OpenGL 版本要求（AWTK_GL_MIN=9.9 能逼自己走软渲染测新路）。
看 pigui.log 里“步骤：渲染后端 = …”那行就知道走的哪条路。

打不开 / 闪退 / 界面空白时：把 pigui.exe 旁边的 pigui.log 整个发给开发者。
里面记了命令行、系统版本、资源目录、字体来源、会话目录、pi 找没找到；
崩了还会记异常代码和“模块 + 偏移”。日志路径在程序“关于”页顶部也写着。
（不想写日志：PIGUI_NOLOG=1；想换个位置：PIGUI_LOG=完整路径）

彩色 emoji 图形：Twemoji © X Inc.，CC-BY 4.0（github.com/mozilla/twemoji-colr）
内置回退字体：AWTK default.ttf / default_full.ttf（不打包微软字体，运行时读系统的）
运行库：包里已带 MinGW 运行库 dll（libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll），不需要另装
"@
Set-Content -Path (Join-Path $stage "README.txt") -Value $readme -Encoding UTF8

# exe 属性里的版本号（version.rc）——打出来的包要能看见版本，不然标 0.0.1 是空口白话
$vi = (Get-Item $exe).VersionInfo
Write-Output ("pigui.exe 文件版本 = " + $vi.FileVersion + "  产品版本 = " + $vi.ProductVersion)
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
