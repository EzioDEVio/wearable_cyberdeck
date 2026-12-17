# recon_engine. Set RECON_NO_BLE=1 (on-board / esp-hosted C6 build) to drop the
# local NimBLE scanner: there the C6's Bluetooth is the hosted keyboard's HCI
# controller, so BLE scanning + BLE Remote-ID run on the P4 host instead. The
# default (standalone bench build) keeps the local BLE observer.
set(_recon_srcs "recon_engine.c" "recon_wifi.c" "recon_drone.c")
set(_recon_reqs recon_protocol esp_wifi esp_timer)

if(NOT RECON_NO_BLE)
    list(APPEND _recon_srcs "recon_ble.c")
    list(APPEND _recon_reqs bt)
endif()

idf_component_register(
    SRCS ${_recon_srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES ${_recon_reqs}
)

if(RECON_NO_BLE)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RECON_NO_BLE=1)
endif()
