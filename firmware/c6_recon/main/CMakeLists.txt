idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES recon_engine recon_transport nvs_flash esp_event esp_netif esp_wifi app_update esp_timer
)
