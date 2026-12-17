# recon_transport. On the on-board build the project sets RECON_ONBOARD=1, which
# turns on the ESP-Hosted custom-data SDIO backend (recon_transport_sdio.c). The
# default (standalone bench) build uses the UART backend and a stub SDIO writer.
idf_component_register(
    SRCS "recon_transport.c" "recon_transport_sdio.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_protocol recon_engine driver
)

if(RECON_ONBOARD)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RECON_WITH_ESP_HOSTED=1)
endif()
