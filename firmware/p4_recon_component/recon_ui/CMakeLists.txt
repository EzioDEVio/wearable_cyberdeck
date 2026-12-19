# Recon LVGL page. REQUIRES the app's LVGL component. The P4 Navigator pulls LVGL
# as a managed component, so the name is "lvgl__lvgl" (verified building there).
# For a project that vendors LVGL directly, change this to bare "lvgl".
idf_component_register(
    SRCS "recon_ui.c" "recon_icons.c" "recon_font_bold.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_client lvgl__lvgl esp_timer
)
