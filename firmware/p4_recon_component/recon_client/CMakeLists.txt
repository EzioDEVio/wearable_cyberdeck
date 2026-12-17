# Host-side recon client. Add ../../recon_protocol to EXTRA_COMPONENT_DIRS in the
# P4 app's top CMakeLists so "recon_protocol" resolves.
#
# recon_host_link.c binds the ESP-Hosted custom-data channel to the C6 (host
# side of recon_transport_sdio.c). The deck already pulls in esp_hosted, so it
# is listed in REQUIRES and RECON_HOST_ESP_HOSTED is defined by default.
# For a host-less unit build with no esp_hosted, configure with
# -DRECON_HOST_NO_ESP_HOSTED=1 and drop esp_hosted from REQUIRES.
idf_component_register(
    SRCS "recon_client.c" "recon_host_link.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_protocol esp_timer fatfs espressif__esp_hosted
)

if(NOT DEFINED RECON_HOST_NO_ESP_HOSTED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RECON_HOST_ESP_HOSTED=1)
endif()
