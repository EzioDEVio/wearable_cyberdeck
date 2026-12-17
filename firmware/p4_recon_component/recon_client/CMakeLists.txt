# Host-side recon client. Add ../../recon_protocol to EXTRA_COMPONENT_DIRS in the
# P4 app's top CMakeLists so "recon_protocol" resolves.
idf_component_register(
    SRCS "recon_client.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_protocol esp_timer fatfs
)
