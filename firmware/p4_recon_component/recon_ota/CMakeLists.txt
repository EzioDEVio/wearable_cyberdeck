# P4 host-side C6 OTA pusher (no-adapter flashing over ESP-Hosted SDIO).
# recon_ota.c defaults to the real API (RECON_OTA_STUB=0) and includes
# esp_hosted.h, so the esp_hosted managed component is required. On the P4
# Navigator it resolves as "espressif__esp_hosted" (verified building there);
# for a differently-named install, adjust the name.
idf_component_register(
    SRCS "recon_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES fatfs espressif__esp_hosted
)
