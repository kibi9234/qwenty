# qwenty.ico を生成する (PNG 圧縮の 16/32/48/256 px)
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot "..\ime\qwenty.ico"
$sizes = 16,32,48,256
$pngs = @()
foreach ($s in $sizes) {
  $bmp = New-Object System.Drawing.Bitmap $s,$s,([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'
  $g.Clear([System.Drawing.Color]::Transparent)
  $r = [int]($s * 0.22)
  $path = New-Object System.Drawing.Drawing2D.GraphicsPath
  $d = $r * 2
  $path.AddArc(0,0,$d,$d,180,90); $path.AddArc($s-$d-1,0,$d,$d,270,90)
  $path.AddArc($s-$d-1,$s-$d-1,$d,$d,0,90); $path.AddArc(0,$s-$d-1,$d,$d,90,90); $path.CloseFigure()
  # PV のマークと同じ: 黒に近い角丸の地 (#14161A)、白い輪、朱色 (228,87,46) の尾
  $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255,20,22,26))),$path)
  $rw = [single]([Math]::Max(1.6, $s * 0.12))          # 輪の太さ
  $cx = [single]($s * 0.5); $cy = [single]($s * 0.5); $rr = [single]($s * 0.23)   # 輪をちょうど真ん中に
  $ring = New-Object System.Drawing.Pen ([System.Drawing.Color]::White), $rw
  $g.DrawEllipse($ring, $cx - $rr, $cy - $rr, 2 * $rr, 2 * $rr)
  $tail = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255,228,87,46)), ([single]($rw * 0.95))
  $tail.StartCap = 'Round'; $tail.EndCap = 'Round'
  $g.DrawLine($tail, [single]($cx + $rr * 0.45), [single]($cy + $rr * 0.45), [single]($s * 0.77), [single]($s * 0.77))
  $g.Dispose()
  $ms = New-Object System.IO.MemoryStream
  $bmp.Save($ms,[System.Drawing.Imaging.ImageFormat]::Png)
  $pngs += ,($ms.ToArray()); $bmp.Dispose()
}
$fs = [System.IO.File]::Create($out); $bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$off = 6 + 16*$sizes.Count
for ($i=0; $i -lt $sizes.Count; $i++) {
  $s = $sizes[$i]; $wb = if ($s -ge 256) {0} else {$s}
  $bw.Write([byte]$wb); $bw.Write([byte]$wb); $bw.Write([byte]0); $bw.Write([byte]0)
  $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$off)
  $off += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write($p) }
$bw.Close(); $fs.Close()
Write-Host "wrote $out"
