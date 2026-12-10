# Draws the 256x256 IMZ Map Editor icon: a dark rounded tile, a teal grid floor with a placed box and its axis arrows,
# and "IMZ" across the top. Usage: powershell -File make_icon.ps1 <out.png>
param([string]$Out)
Add-Type -AssemblyName System.Drawing
$S = 256
$bmp = New-Object System.Drawing.Bitmap $S, $S
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = 'AntiAlias'
$g.TextRenderingHint = 'AntiAliasGridFit'
$g.Clear([System.Drawing.Color]::Transparent)

$teal = [System.Drawing.Color]::FromArgb(255, 30, 200, 180)
$dark = [System.Drawing.Color]::FromArgb(255, 11, 15, 20)
$mid = [System.Drawing.Color]::FromArgb(255, 22, 30, 38)

# tile with ~10% padding
$pad = 24; $r = 36; $w = $S - 2 * $pad
$path = New-Object System.Drawing.Drawing2D.GraphicsPath
$path.AddArc($pad, $pad, $r, $r, 180, 90)
$path.AddArc($pad + $w - $r, $pad, $r, $r, 270, 90)
$path.AddArc($pad + $w - $r, $pad + $w - $r, $r, $r, 0, 90)
$path.AddArc($pad, $pad + $w - $r, $r, $r, 90, 90)
$path.CloseFigure()
$brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.Point 0, $pad), (New-Object System.Drawing.Point 0, ($pad + $w)), $mid, $dark
$g.FillPath($brush, $path)
$g.SetClip($path)

# perspective grid floor
$gridPen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(90, 30, 200, 180)), 1.5
$hy = 150; $by = $pad + $w; $cx = 128
for ($i = -6; $i -le 6; $i++) { $g.DrawLine($gridPen, $cx + $i * 9, $hy, $cx + $i * 40, $by) }
foreach ($t in 0.0, 0.12, 0.28, 0.5, 0.8) { $y = $hy + ($by - $hy) * $t; $g.DrawLine($gridPen, $pad, $y, $pad + $w, $y) }

# box (isometric cube) on the floor
$c = 128; $base = 196; $e = 34
$top = @((New-Object System.Drawing.PointF ($c), ($base - 2*$e - 18)), (New-Object System.Drawing.PointF ($c + $e*1.3), ($base - 2*$e - 2)),
         (New-Object System.Drawing.PointF ($c), ($base - 2*$e + 14)), (New-Object System.Drawing.PointF ($c - $e*1.3), ($base - 2*$e - 2)))
$left = @($top[3], $top[2], (New-Object System.Drawing.PointF ($c), ($base + 14 - 18)), (New-Object System.Drawing.PointF ($c - $e*1.3), ($base - 2 - 18)))
$right = @($top[2], $top[1], (New-Object System.Drawing.PointF ($c + $e*1.3), ($base - 2 - 18)), (New-Object System.Drawing.PointF ($c), ($base + 14 - 18)))
$g.FillPolygon((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 60, 230, 210))), $top)
$g.FillPolygon((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 24, 150, 136))), $left)
$g.FillPolygon((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 16, 110, 100))), $right)

# axis arrows from the box's top corner
$o = $top[2]
function Arrow($col, $x2, $y2) {
  $p = New-Object System.Drawing.Pen $col, 5
  $p.CustomEndCap = New-Object System.Drawing.Drawing2D.AdjustableArrowCap 3, 3
  $g.DrawLine($p, $o.X, $o.Y - 20, $x2, $y2)
}
Arrow ([System.Drawing.Color]::FromArgb(255, 240, 80, 80)) ($o.X + 62) ($o.Y - 4)
Arrow ([System.Drawing.Color]::FromArgb(255, 90, 220, 90)) ($o.X - 62) ($o.Y - 4)
Arrow ([System.Drawing.Color]::FromArgb(255, 90, 150, 255)) ($o.X) ($o.Y - 62)
$g.ResetClip()

# "IMZ"
$font = New-Object System.Drawing.Font 'Segoe UI Black', 40, ([System.Drawing.FontStyle]::Bold), ([System.Drawing.GraphicsUnit]::Pixel)
$fmt = New-Object System.Drawing.StringFormat; $fmt.Alignment = 'Center'
$g.DrawString('IMZ', $font, (New-Object System.Drawing.SolidBrush $teal), (New-Object System.Drawing.RectangleF 0, ($pad + 4), $S, 52), $fmt)

$g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
