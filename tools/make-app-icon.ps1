# Sinh src/ui/win32/app.ico: nhiều cỡ, mỗi cỡ một ảnh PNG 32-bit.
# Hình: ô vuông bo góc nền xanh #1F6FEB, khung trắng bo góc chia đôi bởi một vạch dọc ("hai panel").
# Cùng hình với MainWindow::PaintAppIcon (thiết kế trên lưới 20×20).
#   pwsh tools/make-app-icon.ps1

Add-Type -AssemblyName System.Drawing

$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$out = Join-Path $PSScriptRoot '..\src\ui\win32\app.ico'

function New-RoundedPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = 2 * $r
    $p.AddArc($x, $y, $d, $d, 180, 90)
    $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure()
    return $p
}

$images = foreach ($size in $sizes) {
    $u = $size / 20.0
    $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.PixelOffsetMode = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)

    $blue = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 0x1F, 0x6F, 0xEB))
    $bg = New-RoundedPath 0 0 $size $size (4 * $u)
    $g.FillPath($blue, $bg)

    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::White), ([Math]::Max(1.0, 1.5 * $u))
    $fx = 4 * $u; $fy = 5 * $u; $fw = $size - 8 * $u; $fh = $size - 10 * $u
    $half = $pen.Width / 2
    $frame = New-RoundedPath ($fx + $half) ($fy + $half) ($fw - $pen.Width) ($fh - $pen.Width) ([Math]::Max(0.5, 1.5 * $u - $half))
    $g.DrawPath($pen, $frame)
    $mid = $size / 2.0
    $g.DrawLine($pen, $mid, $fy + $half, $mid, $fy + $fh - $half)

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    [pscustomobject]@{ Size = $size; Bytes = $ms.ToArray() }
}

$fs = [System.IO.File]::Create((Resolve-Path -LiteralPath (Split-Path $out)).Path + '\app.ico')
$w = New-Object System.IO.BinaryWriter $fs
$w.Write([UInt16]0); $w.Write([UInt16]1); $w.Write([UInt16]$images.Count)
$offset = 6 + 16 * $images.Count
foreach ($img in $images) {
    $dim = if ($img.Size -ge 256) { 0 } else { $img.Size }
    $w.Write([Byte]$dim); $w.Write([Byte]$dim); $w.Write([Byte]0); $w.Write([Byte]0)
    $w.Write([UInt16]1); $w.Write([UInt16]32)
    $w.Write([UInt32]$img.Bytes.Length); $w.Write([UInt32]$offset)
    $offset += $img.Bytes.Length
}
foreach ($img in $images) { $w.Write($img.Bytes) }
$w.Dispose()
Write-Host "Đã ghi $out ($($images.Count) cỡ)"
