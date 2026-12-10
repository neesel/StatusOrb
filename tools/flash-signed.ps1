param(
    [Parameter(Mandatory)][string]$Port,
    [Parameter(Mandatory)][string]$Bundle
)
$ErrorActionPreference = "Stop"
$version = (Get-Content "$PSScriptRoot\..\firmware\version.txt" -Raw).Trim()
$image = Join-Path $Bundle "statusorb-$version.bin"
foreach ($file in @($image, (Join-Path $Bundle "bootloader.bin"), (Join-Path $Bundle "partition-table.bin"))) {
    if (!(Test-Path -LiteralPath $file)) { throw "Missing signed bundle file: $file" }
}
python "$PSScriptRoot\firmware_release.py" verify --bundle $Bundle
if ($LASTEXITCODE -ne 0) { throw "Signed bundle verification failed; device was not modified" }
# The initial migration changes app offsets but preserves NVS and bonded devices.
python -m esptool --chip esp32s3 --port $Port erase_region 0x10000 0x2000
if ($LASTEXITCODE -ne 0) { throw "OTA boot-selection reset failed" }
python -m esptool --chip esp32s3 --port $Port --baud 460800 write_flash `
    --flash_mode dio --flash_size 8MB --flash_freq 80m `
    0x0 "$Bundle\bootloader.bin" 0x8000 "$Bundle\partition-table.bin" 0x20000 $image
if ($LASTEXITCODE -ne 0) { throw "Signed firmware flash failed" }
