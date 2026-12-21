# Draws the program icon (a yellow folder) at each size Windows uses, and writes src\app.ico.
# Each size is drawn for itself, so that the edges fall on whole pixels.
# Usage: powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
$sizes = 16, 20, 24, 32, 40, 48, 64, 96, 128, 256
$outline = [Drawing.Color]::FromArgb(255, 122, 78, 10)
$back = [Drawing.Color]::FromArgb(255, 214, 148, 28)
$frontTop = [Drawing.Color]::FromArgb(255, 255, 214, 92)
$frontBottom = [Drawing.Color]::FromArgb(255, 240, 176, 46)
$shine = [Drawing.Color]::FromArgb(255, 255, 236, 170)

function Round-Path([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    if ($r -lt 1) { $p.AddRectangle((New-Object Drawing.RectangleF $x, $y, $w, $h)); return $p }
    $d = 2 * $r
    $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure(); return $p
}

function Draw-Folder([int]$s) {
    $b = New-Object Drawing.Bitmap $s, $s, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([Drawing.Color]::Transparent)
    $line = [math]::Max(1, [math]::Round($s / 32))           # outline width, in whole pixels
    $half = $line / 2
    $m = [math]::Max(1, [math]::Round($s / 16))              # margin
    $r = if ($s -ge 32) { [math]::Round($s / 20) } else { 0 }  # rounded corners
    $left = $m; $right = $s - $m
    $bottom = $s - [math]::Round($s * 0.14)
    $tabTop = [math]::Round($s * 0.14)
    $backTop = [math]::Round($s * 0.24)
    $tabEnd = [math]::Round($s * 0.44)
    $frontTop = [math]::Round($s * 0.38)
    if ($s -ge 24) {  # soft shadow under the folder
        $shadow = $b.Clone(); $g2 = [Drawing.Graphics]::FromImage($shadow); $g2.Clear([Drawing.Color]::Transparent); $g2.Dispose()
        for ($i = 3; $i -ge 1; $i--) {
            $e = $s * 0.03 * $i
            $brush = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(22, 0, 0, 0))
            $g.FillEllipse($brush, [float]($left - $e + $s * 0.04), [float]($bottom - $s * 0.05 - $e / 2), [float]($right - $left + 2 * $e - $s * 0.08), [float]($s * 0.12 + $e))
            $brush.Dispose()
        }
        $shadow.Dispose()
    }
    # Back, with its tab.
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    $slope = [math]::Max(1, [math]::Round($s * 0.06))
    $p.AddLine([float]($left + $half), [float]($bottom - $half), [float]($left + $half), [float]($tabTop + $half))
    $p.AddLine([float]($left + $half), [float]($tabTop + $half), [float]($tabEnd), [float]($tabTop + $half))
    $p.AddLine([float]($tabEnd), [float]($tabTop + $half), [float]($tabEnd + $slope), [float]($backTop + $half))
    $p.AddLine([float]($tabEnd + $slope), [float]($backTop + $half), [float]($right - $half), [float]($backTop + $half))
    $p.AddLine([float]($right - $half), [float]($backTop + $half), [float]($right - $half), [float]($bottom - $half))
    $p.CloseFigure()
    $fill = New-Object Drawing.SolidBrush $back; $g.FillPath($fill, $p); $fill.Dispose()
    $pen = New-Object Drawing.Pen $outline, $line; $pen.LineJoin = 'Round'; $g.DrawPath($pen, $p)
    # Front.
    $front = Round-Path ($left + $half) ($frontTop + $half) ($right - $left - $line) ($bottom - $frontTop - $line) $r
    $rect = New-Object Drawing.RectangleF $left, $frontTop, ($right - $left), ($bottom - $frontTop)
    $grad = New-Object Drawing.Drawing2D.LinearGradientBrush $rect, $frontTop, $frontBottom, 90
    $g.FillPath($grad, $front); $grad.Dispose()
    $g.DrawPath($pen, $front)
    if ($s -ge 24) {  # light along the top edge of the front
        $y = $frontTop + $line + [math]::Max(0.5, $line / 2)
        $light = New-Object Drawing.Pen $shine, ([math]::Max(1, $line))
        $g.DrawLine($light, [float]($left + $line + $r), [float]$y, [float]($right - $line - $r), [float]$y); $light.Dispose()
    }
    $pen.Dispose(); $g.Dispose()
    return $b
}

$images = foreach ($s in $sizes) {
    $bmp = Draw-Folder $s
    if ($s -eq 256) {
        $ms = New-Object IO.MemoryStream; $bmp.Save($ms, [Drawing.Imaging.ImageFormat]::Png); $data = $ms.ToArray()
    } else {
        # 32-bit bitmap, bottom-up, followed by an empty AND mask (the alpha channel is used).
        $ms = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $ms
        $w.Write([int]40); $w.Write([int]$s); $w.Write([int]($s * 2)); $w.Write([int16]1); $w.Write([int16]32)
        $w.Write([int]0); $w.Write([int]0); $w.Write([int]0); $w.Write([int]0); $w.Write([int]0); $w.Write([int]0)
        for ($y = $s - 1; $y -ge 0; $y--) { for ($x = 0; $x -lt $s; $x++) { $c = $bmp.GetPixel($x, $y); $w.Write([byte]$c.B); $w.Write([byte]$c.G); $w.Write([byte]$c.R); $w.Write([byte]$c.A) } }
        $w.Write((New-Object byte[] ([int]([math]::Ceiling($s / 32) * 4 * $s))))
        $w.Flush(); $data = $ms.ToArray()
    }
    $bmp.Dispose()
    [pscustomobject]@{ Size = $s; Data = $data }
}
$out = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $out
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$images.Count)
$offset = 6 + 16 * $images.Count
foreach ($i in $images) {
    $side = if ($i.Size -ge 256) { 0 } else { $i.Size }
    $w.Write([byte]$side); $w.Write([byte]$side); $w.Write([byte]0); $w.Write([byte]0); $w.Write([int16]1); $w.Write([int16]32)
    $w.Write([int]$i.Data.Length); $w.Write([int]$offset); $offset += $i.Data.Length
}
foreach ($i in $images) { $w.Write($i.Data) }
$w.Flush()
$target = Join-Path (Split-Path $PSScriptRoot -Parent) 'src\app.ico'
[IO.File]::WriteAllBytes($target, $out.ToArray())
"Written: $target ($($out.Length) bytes, sizes $($sizes -join ', '))"
