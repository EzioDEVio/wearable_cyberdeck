# Over-the-air update for the Cyberdeck P4 Navigator (no USB cable).
#
#   .\ota.ps1                      build the P4 app, then send it to the deck over WiFi
#   .\ota.ps1 -NoBuild             send the existing build\p4_navigator.bin
#   .\ota.ps1 -Target c6 -File C:\path\network_adapter.bin    update the C6 radio
#   .\ota.ps1 -Info                show what the deck is running
#   .\ota.ps1 -Ip 192.168.1.50     set the deck's IP (remembered in .ota_ip)
#   .\ota.ps1 -Sd E:\              copy the image to an SD card instead (update/p4.bin or update/c6.bin)
#
# The deck's IP is on its Net tab. The shared key lives in ota_key.txt (made by the first build).
param(
    [ValidateSet("p4", "c6")][string]$Target = "p4",
    [string]$File = "",
    [string]$Ip = "",
    [string]$Sd = "",
    [switch]$NoBuild,
    [switch]$Info
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$port = 8032

if ($Ip) { Set-Content -Path ".ota_ip" -Value $Ip -NoNewline }
elseif (Test-Path ".ota_ip") { $Ip = (Get-Content ".ota_ip" -Raw).Trim() }
if (-not (Test-Path "ota_key.txt")) { throw "ota_key.txt missing - run .\build.ps1 once first" }
$key = (Get-Content "ota_key.txt" -Raw).Trim()
$hdr = @{ "X-OTA-Key" = $key }

if ($Info) {
    if (-not $Ip) { throw "give the deck's IP once with -Ip (see its Net tab)" }
    Invoke-RestMethod -Uri "http://${Ip}:$port/ota" -Headers $hdr -TimeoutSec 10 | Format-List
    exit 0
}

if (-not $File) {
    if ($Target -ne "p4") { throw "-File is required for the C6 (path to its network_adapter.bin)" }
    if (-not $NoBuild) {
        & "$PSScriptRoot\build.ps1"
        if ($LASTEXITCODE -ne 0) { throw "build failed" }
    }
    $File = Join-Path $PSScriptRoot "build\p4_navigator.bin"
}
if (-not (Test-Path $File)) { throw "image not found: $File" }
$size = (Get-Item $File).Length

if ($Sd) {
    $dir = Join-Path $Sd "update"
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item $File (Join-Path $dir "$Target.bin") -Force
    Write-Host "Copied to $dir\$Target.bin. Put the card back in the deck and power it on."
    exit 0
}

if (-not $Ip) { throw "give the deck's IP once with -Ip (see its Net tab)" }
Write-Host ("Sending {0} ({1:N1} MB) to {2} ..." -f (Split-Path $File -Leaf), ($size / 1MB), $Ip)
$r = Invoke-WebRequest -Uri "http://${Ip}:$port/ota/$Target" -Method Post -InFile $File `
        -ContentType "application/octet-stream" -Headers $hdr -TimeoutSec 300 -UseBasicParsing
Write-Host $r.Content
