# Regenerates the LVGL fonts in firmware/main/fonts from Montserrat (SIL OFL 1.1).
# Requires Node.js (uses npx lv_font_conv). Usage: .\tools\make_fonts.ps1
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root "firmware\main\fonts"
$src = Join-Path $env:TEMP "ocfonts"
New-Item -ItemType Directory -Force $src, $out | Out-Null

foreach ($w in "Bold", "SemiBold", "Medium") {
    $ttf = Join-Path $src "Montserrat-$w.ttf"
    if (-not (Test-Path $ttf)) {
        curl.exe -sL -o $ttf "https://github.com/JulietaUla/Montserrat/raw/master/fonts/ttf/Montserrat-$w.ttf"
    }
}

# ASCII, Latin-1 Supplement, Latin Extended-A, common punctuation (dashes, quotes, bullet, ellipsis, euro)
$range = "0x20-0x7E,0xA0-0x17F,0x2013-0x2014,0x2018-0x201E,0x2022,0x2026,0x20AC"

$fonts = @(
    @{ Name = "oc_font_title"; Weight = "Bold";     Size = 30 },
    @{ Name = "oc_font_body";  Weight = "SemiBold"; Size = 22 },
    @{ Name = "oc_font_small"; Weight = "Medium";   Size = 18 }
)

$fonts += @{ Name = "oc_font_clock"; Weight = "SemiBold"; Size = 100; Range = "0x20,0x2D,0x30-0x3A" }

foreach ($f in $fonts) {
    $ttf = Join-Path $src "Montserrat-$($f.Weight).ttf"
    $file = Join-Path $out "$($f.Name).c"
    $r = if ($f.Range) { $f.Range } else { $range }
    Write-Host "Generating $($f.Name) ($($f.Weight) $($f.Size)px)"
    # --no-compress: LVGL is built without LV_USE_FONT_COMPRESSED (compressed glyphs render as boxes).
    npx --yes lv_font_conv@1.5.3 --font $ttf -r $r --size $f.Size --bpp 4 --no-compress `
        --format lvgl --lv-include "lvgl.h" --lv-font-name $f.Name -o $file
    if ($LASTEXITCODE -ne 0) { throw "lv_font_conv failed for $($f.Name)" }
}
