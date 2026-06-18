# reflash.ps1 — compile + upload the Sensor HUD sketch to the ESP32-S3.
#
# Usage (from the esp32/ folder):
#   .\reflash.ps1            # auto-detects the board's USB serial port
#   .\reflash.ps1 -Port COM6 # force a specific port
#   .\reflash.ps1 -Monitor   # after flashing, open the serial monitor (Ctrl+C to exit)
#
# Edit GiroscopioOcio_ESP32/GiroscopioOcio_ESP32.ino first to change SIMULATE,
# WiFi, pins, etc. — this script just builds whatever is currently in the sketch.

param(
  [string]$Port,
  [switch]$Monitor
)

$ErrorActionPreference = "Stop"

# Locate arduino-cli (installed path first, then PATH).
$cli = "C:\Program Files\Arduino CLI\arduino-cli.exe"
if (-not (Test-Path $cli)) {
  $cmd = Get-Command arduino-cli -ErrorAction SilentlyContinue
  if ($cmd) { $cli = $cmd.Source } else { Write-Host "arduino-cli not found."; exit 1 }
}

$sketch = Join-Path $PSScriptRoot "GiroscopioOcio_ESP32"
$fqbn   = "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default"

# Auto-detect the board's USB serial port if not given.
if (-not $Port) {
  $json = & $cli board list --format json | ConvertFrom-Json
  $usb  = $json.detected_ports | Where-Object { $_.port.protocol_label -eq "Serial Port (USB)" } | Select-Object -First 1
  if ($usb) {
    $Port = $usb.port.address
    Write-Host "Auto-detected board on $Port"
  } else {
    Write-Host "No USB serial port found. Plug in the board, or pass -Port COMx."
    exit 1
  }
}

Write-Host "Flashing $sketch  ->  $Port"
& $cli compile --upload -p $Port --fqbn $fqbn $sketch

if ($Monitor) {
  Write-Host "`nOpening serial monitor on $Port (Ctrl+C to exit)..."
  & $cli monitor -p $Port -c baudrate=115200
}
