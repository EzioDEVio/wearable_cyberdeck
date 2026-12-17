# Recon LVGL page. REQUIRES the app's LVGL component. If your project uses the
# managed component, the name may be "lvgl__lvgl" instead of "lvgl" - adjust here.
idf_component_register(
    SRCS "recon_ui.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_client lvgl esp_timer
)
