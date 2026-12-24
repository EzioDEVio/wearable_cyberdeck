file(GLOB UI_SRCS "ui/*.c")

# The Stencil font is licensed with Windows and is not in the repo: take the local
# Windows copy, or put any stencil TTF at main/assets/stencil.ttf (see README.md).
set(STENCIL_TTF "${CMAKE_CURRENT_LIST_DIR}/assets/stencil.ttf")
if(NOT EXISTS "${STENCIL_TTF}")
    if(EXISTS "$ENV{WINDIR}/Fonts/STENCIL.TTF")
        configure_file("$ENV{WINDIR}/Fonts/STENCIL.TTF" "${STENCIL_TTF}" COPYONLY)
    else()
        message(FATAL_ERROR "main/assets/stencil.ttf is missing: add a stencil TTF, e.g. Black Ops One (OFL)")
    endif()
endif()

idf_component_register(
    SRCS "main.c" "settings.c" "gps.c" "mesh.c" "pb.c" "net.c" "power.c" "music.c" "geo.c" "ble_kbd.c" "storage.c" "sfx.c" "imgdec.c" "pdftext.c" "maptiles.c" "usbdrive.c" "tracklog.c" "places.c" "sightings.c" "ota_update.c" ${UI_SRCS}
    INCLUDE_DIRS "." "ui"
    REQUIRES espressif__esp_tinyusb esp_http_client mbedtls espressif__esp_jpeg bt esp_hid sdmmc esp_driver_sdmmc bsp_extra espressif__esp32_p4_function_ev_board esp_driver_uart esp_adc nvs_flash esp_timer esp_netif esp_event esp_wifi fatfs vfs app_update esp_http_server bootloader_support
             recon_client recon_ui recon_ota recon_ble_p4 recon_c6flash
    EMBED_FILES "assets/wallpaper.rgb565" "assets/stencil.ttf"
)

idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
target_compile_options(${LVGL_LIB} PRIVATE -DLV_LVGL_H_INCLUDE_SIMPLE)

# OTA shared key: generated once into <project>/ota_key.txt, used by the board's
# OTA server and by ota.ps1 on the PC. Keep it private.
set(OTA_KEY_FILE "${CMAKE_SOURCE_DIR}/ota_key.txt")
if(NOT EXISTS "${OTA_KEY_FILE}")
    string(RANDOM LENGTH 32 ALPHABET "abcdefghijkmnpqrstuvwxyz23456789" OTA_KEY_NEW)
    file(WRITE "${OTA_KEY_FILE}" "${OTA_KEY_NEW}")
endif()
file(STRINGS "${OTA_KEY_FILE}" OTA_KEY LIMIT_COUNT 1)
target_compile_definitions(${COMPONENT_LIB} PRIVATE OTA_KEY="${OTA_KEY}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OTA_KEY_FILE}")
