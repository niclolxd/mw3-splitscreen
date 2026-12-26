# make-xbox-dpad.ps1: makes the neutral Xbox D-pad picture (assets\glyphs\xbox\hud_dpad.png) out of the four
# direction pictures dpad_up/down/left/right.png of the same folder. Each of them is the same pad with one arm lit;
# for every pixel the middle brightness of the four wins, so the lit arm is gone and the plain pad stays.
# Run it after changing those four pictures. Windows PowerShell:
#   powershell -ExecutionPolicy Bypass -File tools\make-xbox-dpad.ps1
Add-Type -AssemblyName System.Drawing
$base = Join-Path $PSScriptRoot '..\assets\glyphs\xbox'
$names = 'dpad_up', 'dpad_down', 'dpad_left', 'dpad_right'
$imgs = @{}
foreach ($n in $names) { $imgs[$n] = New-Object System.Drawing.Bitmap (Join-Path $base "$n.png") }
$w = $imgs['dpad_up'].Width; $h = $imgs['dpad_up'].Height
$out = New-Object System.Drawing.Bitmap $w, $h
for ($y = 0; $y -lt $h; $y++) {
  for ($x = 0; $x -lt $w; $x++) {
    $a = 0; $list = @()
    foreach ($n in $names) {
      $c = $imgs[$n].GetPixel($x, $y)
      if ($c.A -gt $a) { $a = $c.A }
      $l = 0.299 * $c.R + 0.587 * $c.G + 0.114 * $c.B
      if ($c.A -gt 8) { $list += , @($l, $c) }
    }
    if ($list.Count -gt 0 -and $a -gt 8) {
      $s = $list | Sort-Object { $_[0] }
      $pick = $s[[int][math]::Floor($s.Count / 2)][1]
      $out.SetPixel($x, $y, [System.Drawing.Color]::FromArgb($a, $pick.R, $pick.G, $pick.B))
    } else {
      $out.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(0, 0, 0, 0))
    }
  }
}
$out.Save((Join-Path $base 'hud_dpad.png'), [System.Drawing.Imaging.ImageFormat]::Png)
foreach ($n in $names) { $imgs[$n].Dispose() }
$out.Dispose()
"wrote assets\glyphs\xbox\hud_dpad.png"
