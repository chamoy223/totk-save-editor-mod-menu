# Builds the mod menu's map backgrounds from the game's own map textures (UI/Map/MainField in your romfs):
#   Mod Menu\map_surface.bin  (G_ tiles)   Mod Menu\map_depths.bin  (U_ tiles)   Mod Menu\map_sky.bin  (S_ tiles)
# Each map is a 12 x 10 grid of 1 km tiles (G_<col>-<row>_<level>_<variant>); level 3 tiles are 135 x 135 ASTC 8x8,
# giving 1620 x 1350 maps. A tile has variants per revealed / unrevealed region (T / F letters); the one with the most
# T's (fully revealed) is used; Depths (U_) tiles have just one version, without the suffix. Tiles are deswizzled (tools\MapTiles.cs) and decoded with ARM's astcenc
# (tools\third_party\astcenc). Output: "TMAP", u32 width, u32 height, then RGBA8 rows.
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
Add-Type -Path "$PSScriptRoot\TotkText.cs", "$PSScriptRoot\MapTiles.cs"
Add-Type -AssemblyName System.Drawing
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Get-RomfsFile($p) {
    $m = [regex]::Match($idx, '"path":\s*"(' + [regex]::Escape($p) + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic.pack.zs'))
$astcenc = if ($env:TOTK_ASTCENC) { $env:TOTK_ASTCENC } else { "$PSScriptRoot\third_party\astcenc\bin\astcenc-avx2.exe" }  # set by prepare_data.ps1
$work = Join-Path $env:TEMP 'totk_map_tiles'
New-Item -ItemType Directory -Force $work | Out-Null
$level = 3; $tile = 135; $cols = 12; $rows = 10; $surface = $null

foreach ($layer in @(@('G', 'map_surface.bin'), @('U', 'map_depths.bin'), @('S', 'map_sky.bin'))) {
    $prefix = $layer[0]
    $variants = @{}
    foreach ($m in [regex]::Matches($idx, '"path":\s*"UI/Map/MainField/' + $prefix + '_(\d+)-(\d+)_0' + $level + '(?:_([TF]+))?(?:_([A-Z]))?\.bntx\.zs"')) {
        $key = '{0}-{1}' -f $m.Groups[1].Value, $m.Groups[2].Value
        $t = ($m.Groups[3].Value.ToCharArray() | ? { $_ -eq 'T' }).Count
        $suffix = $m.Groups[4].Value  # a few tiles have story-state versions _A / _B; both are kept and the more solid one is used
        if (-not $variants.ContainsKey($key) -or $t -gt $variants[$key][1]) { $variants[$key] = @($m.Groups[3].Value, $t, @()) }
        if ($variants[$key][0] -eq $m.Groups[3].Value -and $suffix) { $variants[$key][2] += $suffix }
    }
    $bmp = New-Object Drawing.Bitmap ($cols * $tile), ($rows * $tile), ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.Clear([Drawing.Color]::FromArgb(255, 11, 26, 22))
    # Sky tiles are partly transparent (some are just islands on a clear background): like the game's map, they go on
    # top of the surface map rather than on a plain background.
    if ($prefix -eq 'S' -and $surface) { $g.DrawImage($surface, 0, 0, $bmp.Width, $bmp.Height) }
    $done = 0
    foreach ($key in $variants.Keys) {
        $c, $r = $key -split '-'
        $v = $variants[$key][0]
        $suffixes = @($variants[$key][2]); if (-not $suffixes.Count) { $suffixes = @('') }
        # Decode each story version (or the only one) and keep the most opaque: on the sky layer one of them is a
        # mostly transparent overlay, which showed up as odd squares.
        $best = $null; $bestAlpha = -1
        foreach ($s in $suffixes) {
            $tail = ''  # Depths (U_) tiles have no variant
            if ($v) { $tail += '_' + $v }
            if ($s) { $tail += '_' + $s }
            $name = 'UI/Map/MainField/{0}_{1}-{2}_0{3}{4}.bntx.zs' -f $prefix, $c, $r, $level, $tail
            $astc = Join-Path $work 'tile.astc'; $png = Join-Path $work ('tile' + $s + '.png')
            [void][MapTiles]::ToAstc([TotkText]::Zstd((Get-RomfsFile $name)), $astc)
            & $astcenc -ds $astc $png | Out-Null
            if ($LASTEXITCODE) { throw "astcenc failed on $name" }
            $img = New-Object Drawing.Bitmap $png
            $alpha = 0
            if ($suffixes.Count -gt 1) { for ($y = 0; $y -lt $img.Height; $y += 5) { for ($x = 0; $x -lt $img.Width; $x += 5) { $alpha += $img.GetPixel($x, $y).A } } }
            if ($alpha -gt $bestAlpha) { if ($best) { $best.Dispose() }; $best = $img; $bestAlpha = $alpha } else { $img.Dispose() }
        }
        $g.DrawImage($best, [int]$c * $tile, [int]$r * $tile, $tile, $tile)
        $best.Dispose()
        $done++
    }
    $g.Dispose()
    # Raw RGBA for the menu.
    $rect = New-Object Drawing.Rectangle 0, 0, $bmp.Width, $bmp.Height
    $bd = $bmp.LockBits($rect, [Drawing.Imaging.ImageLockMode]::ReadOnly, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $px = New-Object byte[] ($bd.Stride * $bmp.Height)
    [Runtime.InteropServices.Marshal]::Copy($bd.Scan0, $px, 0, $px.Length)
    $bmp.UnlockBits($bd)
    for ($i = 0; $i -lt $px.Length; $i += 4) { $b = $px[$i]; $px[$i] = $px[$i + 2]; $px[$i + 2] = $b }  # BGRA -> RGBA
    $out = Join-Path $game ('Mod Menu\' + $layer[1])
    $fs = [IO.File]::Create($out); $w = New-Object IO.BinaryWriter($fs)
    $w.Write([Text.Encoding]::ASCII.GetBytes('TMAP')); $w.Write([uint32]$bmp.Width); $w.Write([uint32]$bmp.Height); $w.Write($px)
    $w.Close()
    if ($prefix -eq 'G') { $surface = $bmp } else { $bmp.Dispose() }  # kept as the sky map's base
    '{0}: {1} tiles -> {2} ({3} x {4})' -f $prefix, $done, $out, ($cols * $tile), ($rows * $tile)
}
if ($surface) { $surface.Dispose() }
Remove-Item $work -Recurse -Force
