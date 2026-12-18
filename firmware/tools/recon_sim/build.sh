#!/bin/bash
# PC LVGL render harness for the Recon UI. Renders the actual recon_ui.c the deck
# runs, to a PNG, so a layout can be verified before flashing.
#   1) clone LVGL v9.5 next to this dir:  git clone --depth 1 -b release/v9.5 https://github.com/lvgl/lvgl
#   2) ./build.sh && ./recon_sim <view 0..4> <drones> out.rgb565
#      view: 0 NORMAL 1 WiFi 2 BLE 3 Drone 4 Flock
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
LVGL="${LVGL:-$HERE/lvgl}"
REC="$HERE/../../p4_recon_component/recon_ui"
LV_SRC=$(find "$LVGL/src" -name '*.c' -not -path '*/examples/*' -not -path '*/demos/*' -not -path '*/tests/*')
gcc -O2 -w -std=gnu11 -DLV_CONF_INCLUDE_SIMPLE -DRECON_UI_SIM \
  -I"$HERE" -I"$HERE/stub" -I"$LVGL" -I"$LVGL/src" -I"$REC/include" \
  "$HERE/main.c" "$HERE/recon_client_stub.c" \
  "$REC/recon_ui.c" "$REC/recon_icons.c" "$REC/recon_font_bold.c" \
  $LV_SRC -lm -o "$HERE/recon_sim"
echo "built $HERE/recon_sim"
