# Provides app_main for the on-board C6 build. Must be force-linked: the setup
# script adds recon_app to the project's COMPONENTS list (or to main's REQUIRES)
# so this app_main replaces the slave's (which is compiled out by
# CONFIG_ESP_HOSTED_COPROCESSOR_APP_MAIN=n).
idf_component_register(
    SRCS "recon_coproc_main.c"
    REQUIRES recon_engine recon_transport nvs_flash esp_event
)
