idf_component_register(
    SRCS "recon_engine.c" "recon_wifi.c" "recon_ble.c" "recon_drone.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES recon_protocol esp_wifi esp_timer bt
)
