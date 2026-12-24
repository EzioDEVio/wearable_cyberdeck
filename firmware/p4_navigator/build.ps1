# Build (and optionally flash) the Cyberdeck P4 Navigator
#   .\build.ps1                 build only
#   .\build.ps1 -Flash COM5     build, flash and open the serial monitor
param([string]$Flash = "")
$ErrorActionPreference = 'Stop'
# IDF needs a supported Python; use PlatformIO's copy when it is there
$pioPy = Join-Path $env:USERPROFILE ".platformio\python3"
if (Test-Path $pioPy) { $env:PATH = "$pioPy;" + $env:PATH }
. C:\Espressif\esp-idf-v5.5.4\export.ps1 | Out-Null
Set-Location $PSScriptRoot
if (-not (Test-Path "sdkconfig")) { idf.py set-target esp32p4 }
idf.py build
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if ($Flash) { idf.py -p $Flash flash monitor }
