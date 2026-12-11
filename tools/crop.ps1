<#
  截图上抠一块放大看（shot.ps1 出来的是整块屏幕，菜单/对话框那点东西看不清）。
  例： powershell -NoProfile -ExecutionPolicy Bypass -File tools/crop.ps1 `
         -In .tmptest/dlgfit/de_menu.png -Out .tmptest/dlgfit/menu.png -X 100 -Y 90 -W 470 -H 330 -Scale 2
  注：以前用 $src.Clone(rect, PixelFormat)，某些 PNG（调色板/16 位）会抛异常；改成 DrawImage 抠块就没事。
#>
param(
  [Parameter(Mandatory = $true)][string]$In,
  [Parameter(Mandatory = $true)][string]$Out,
  [Parameter(Mandatory = $true)][int]$X,
  [Parameter(Mandatory = $true)][int]$Y,
  [Parameter(Mandatory = $true)][int]$W,
  [Parameter(Mandatory = $true)][int]$H,
  [Alias("K")][int]$Scale = 2
)
Add-Type -AssemblyName System.Drawing
$src = [System.Drawing.Image]::FromFile($In)
$bmp = New-Object System.Drawing.Bitmap $W, $H
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.DrawImage($src, (New-Object System.Drawing.Rectangle 0, 0, $W, $H),
             (New-Object System.Drawing.Rectangle $X, $Y, $W, $H),
             ([System.Drawing.GraphicsUnit]::Pixel))
$g.Dispose()
$bw = [int]($W * $Scale); $bh = [int]($H * $Scale)
$dst = New-Object System.Drawing.Bitmap $bw, $bh
$g2 = [System.Drawing.Graphics]::FromImage($dst)
$g2.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
$g2.DrawImage($bmp, 0, 0, $bw, $bh)
$g2.Dispose()
$dst.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
Write-Output "src=$($src.Width)x$($src.Height) crop=$W x $H @$X,$Y -> $Out"
