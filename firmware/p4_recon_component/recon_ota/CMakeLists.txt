# P4 host-side C6 OTA pusher (no-adapter flashing over ESP-Hosted SDIO).
# For the real flash path, build the P4 app WITH esp_hosted and add
# -DRECON_OTA_STUB=0 (and `esp_hosted` to REQUIRES below).
idf_component_register(
    SRCS "recon_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES fatfs
    # REQUIRES fatfs esp_hosted      # <- for the real (RECON_OTA_STUB=0) build
)
