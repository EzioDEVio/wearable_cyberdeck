/*
 * Cyberdeck P4 Navigator
 * Guition JC4880P443C (ESP32-P4) + ATGM336H GPS/BDS + XIAO ESP32S3/Wio-SX1262 Meshtastic
 */
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "app_config.h"
#include "settings.h"
#include "gps.h"
#include "tracklog.h"
#include "sightings.h"
#include "mesh.h"
#include "net.h"
#include "power.h"
#include "music.h"
#include "ui.h"
#include "storage.h"
#include "sfx.h"
#include "ota_update.h"

static const char *TAG = "main";
#include "esp_heap_caps.h"
#define MEMLOG(stage) ESP_LOGI(TAG, "[mem] %-10s internal free %u  largest %u  psram free %u", stage,         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM))

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    setenv("TZ", "UTC0", 1);
    tzset();
    settings_load();
    MEMLOG("start");

    /* display: native 480x800 portrait, rotated in software to 800x480 landscape */
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = {
            .task_priority = 4,
            .task_stack = 16384,
            .task_affinity = -1,
            .task_max_sleep_ms = 500,
            .task_stack_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DEFAULT,
            .timer_period_ms = 5,
        },
        .buffer_size = BSP_LCD_DRAW_BUFF_SIZE,
        .double_buffer = BSP_LCD_DRAW_BUFF_DOUBLE,
        .flags = {
            .buff_dma = false,
            .buff_spiram = false,
            .sw_rotate = true,
        }
    };
    lv_display_t *disp = bsp_display_start_with_config(&cfg);
    bsp_display_brightness_set(g_settings.brightness);
    MEMLOG("display");

    storage_mount();
    ESP_LOGI(TAG, "SD card: %s", storage_info());
    ota_boot_check();   /* installs /sdcard/update/p4.bin if present; arms rollback confirm */

    MEMLOG("sd");
    power_init();
    gps_init();
    sightings_init();
    tracklog_init();
    {
        /* optional on-device test hook (only linked in test builds) */
        extern void addons_selftest(void) __attribute__((weak));
        if (addons_selftest) {
            addons_selftest();
        }
    }
    mesh_init();
    music_init();
    music_set_volume(g_settings.volume);
    sfx_init();
    MEMLOG("audio");

    MEMLOG("gps+mesh");
    net_init();      /* brings up the ESP32-C6 link in the background */
    ota_start_services();   /* WiFi OTA server + /sdcard/update/c6.bin */

    bsp_display_lock(0);
    lv_display_set_rotation(disp, g_settings.rot_flip ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_90);
    ui_init(disp);
    bsp_display_unlock();
    MEMLOG("ui");

    ESP_LOGI(TAG, "Cyberdeck navigator v" FW_VERSION " running");
}
