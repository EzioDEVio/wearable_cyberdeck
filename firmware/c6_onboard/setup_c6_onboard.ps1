<#
  setup_c6_onboard.ps1 — apply the recon overlay onto a freshly generated
  esp-hosted 2.11.7 slave project (see README.md). Idempotent. BUILD-only prep;
  it edits ONLY the generated c6_onboard project, nothing else.

  Usage:
    pwsh setup_c6_onboard.ps1 -RepoFirmware <repo>\firmware -Proj <workdir>\c6_onboard
#>
param(
  [string]$RepoFirmware = "C:\Users\moham\src\wearable_cyberdeck\firmware",
  [string]$Proj         = "C:\Users\moham\src\c6_onboard"
)
$ErrorActionPreference = "Stop"

if(-not (Test-Path (Join-Path $Proj "main\esp_hosted_coprocessor.c"))) {
  throw "Proj '$Proj' doesn't look like the generated esp-hosted slave project."
}

function Copy-Comp($src, $dstName) {
  if(-not (Test-Path $src)) { throw "missing source component: $src" }
  $dst = Join-Path $Proj "components\$dstName"
  New-Item -ItemType Directory -Force (Join-Path $Proj "components") | Out-Null
  if(Test-Path $dst) { Remove-Item -Recurse -Force $dst }
  Copy-Item -Recurse -Force $src $dst
  Write-Host "  component: $dstName"
}

Write-Host "Copying recon components into $Proj\components ..."
Copy-Comp "$RepoFirmware\recon_protocol"                          "recon_protocol"
Copy-Comp "$RepoFirmware\c6_recon\components\recon_engine"        "recon_engine"
Copy-Comp "$RepoFirmware\c6_recon\components\recon_transport"     "recon_transport"
Copy-Comp "$RepoFirmware\c6_onboard\overlay\components\recon_app" "recon_app"

# --- patch the top CMakeLists: cache flags + extend the COMPONENTS whitelist ---
$cmk = Join-Path $Proj "CMakeLists.txt"
$c   = Get-Content -Raw -LiteralPath $cmk
if($c -notmatch "RECON_ONBOARD") {
  $inject = @"
# --- recon overlay flags (read by the recon components' CMakeLists) ---
set(RECON_ONBOARD 1 CACHE INTERNAL "on-board esp-hosted recon build")
set(RECON_NO_BLE  1 CACHE INTERNAL "BLE recon runs on the P4, not the C6")
project(network_adapter)
"@
  $c = $c.Replace("project(network_adapter)", $inject)

  $stock = "set(COMPONENTS esp_timer esptool_py bootloader main nvs_flash esp_rom esp_wifi protocomm driver mqtt wpa_supplicant wifi_provisioning esp_driver_sdio esp_pm)"
  $withRecon = "set(COMPONENTS esp_timer esptool_py bootloader main nvs_flash esp_rom esp_wifi protocomm driver mqtt wpa_supplicant wifi_provisioning esp_driver_sdio esp_pm esp_event recon_protocol recon_engine recon_transport recon_app)"
  if($c -notmatch [regex]::Escape($stock)) { throw "COMPONENTS whitelist line not found as expected — inspect $cmk" }
  $c = $c.Replace($stock, $withRecon)

  Set-Content -LiteralPath $cmk -Value $c -NoNewline
  Write-Host "Patched CMakeLists.txt (flags + COMPONENTS)."
} else { Write-Host "CMakeLists.txt already patched." }

# --- append our sdkconfig defaults ---
$sdk = Join-Path $Proj "sdkconfig.defaults"
$cur = if(Test-Path $sdk) { Get-Content -Raw -LiteralPath $sdk } else { "" }
if($cur -notmatch "COPROCESSOR_APP_MAIN=n") {
  $add = Get-Content -Raw -LiteralPath "$RepoFirmware\c6_onboard\overlay\sdkconfig.defaults.recon"
  Add-Content -LiteralPath $sdk -Value "`r`n# ===== recon overlay =====`r`n$add"
  Write-Host "Appended sdkconfig.defaults.recon."
} else { Write-Host "sdkconfig.defaults already has the recon overlay." }

# --- force the whole esp-hosted slave archive into the image ---
# With CONFIG_ESP_HOSTED_COPROCESSOR_APP_MAIN=n, nothing references the `main`
# component (our app_main lives in recon_app), so static link ordering makes ld
# drop main's objects — taking the slave (sdio_slave_api, slave_control, the
# custom-data API esp_hosted_send_custom_data/_register_custom_callback, and
# esp_hosted_coprocessor_init) with them. WHOLE_ARCHIVE keeps all of main linked.
# This is the same mechanism the esp_hosted component uses for its own sources.
$mainCmk = Join-Path $Proj "main\CMakeLists.txt"
$mc = Get-Content -Raw -LiteralPath $mainCmk
if($mc -notmatch "WHOLE_ARCHIVE") {
  $tail = @"

# ===== recon overlay: keep the whole esp-hosted slave in the image =====
# (main provides no app_main here, so force-link all of it; otherwise ld drops
#  the slave objects and recon's esp_hosted_* references go undefined.)
idf_component_set_property(main WHOLE_ARCHIVE TRUE)
"@
  Add-Content -LiteralPath $mainCmk -Value $tail
  Write-Host "Patched main\CMakeLists.txt (WHOLE_ARCHIVE)."
} else { Write-Host "main\CMakeLists.txt already has WHOLE_ARCHIVE." }

Write-Host "Overlay applied. Next: delete sdkconfig (to pick up new defaults), idf.py set-target esp32c6, idf.py build."
