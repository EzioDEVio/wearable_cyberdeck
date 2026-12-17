idf_component_register(
    SRCS "recon_transport.c" "recon_transport_sdio.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_protocol recon_engine driver
)
