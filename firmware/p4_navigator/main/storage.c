/* microSD (SDMMC slot 0, 4-bit) with fallbacks + hot re-mount */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "app_config.h"
#include "storage.h"

static const char *TAG = "storage";
bool g_sd_mounted;
static sdmmc_card_t *s_card;
static sd_pwr_ctrl_handle_t s_pwr;
static char s_info[64] = "no card";

static esp_err_t host_init_dummy(void)
{
    return ESP_OK;
}
static esp_err_t host_deinit_dummy(int slot)
{
    return ESP_OK;
}

static esp_err_t try_mount(int width, int freq_khz)
{
    esp_vfs_fat_sdmmc_mount_config_t mc = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 64 * 1024,
    };
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = freq_khz;
    sdmmc_host_state_t st = {0};
    sdmmc_host_get_state(&st);
    if (st.host_initialized) {
        host.init = &host_init_dummy;
        host.deinit_p = &host_deinit_dummy;
    }
    if (!s_pwr) {
        sd_pwr_ctrl_ldo_config_t ldo = {.ldo_chan_id = 4};
        if (sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_pwr) != ESP_OK) {
            s_pwr = NULL;
        }
    }
    host.pwr_ctrl_handle = s_pwr;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = width;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    return esp_vfs_fat_sdmmc_mount(SD_ROOT, &host, &slot, &mc, &s_card);
}

bool storage_mount(void)
{
    if (g_sd_mounted) {
        return true;
    }
    static const struct {
        int width, freq;
    } tries[] = {{4, SDMMC_FREQ_HIGHSPEED}, {4, SDMMC_FREQ_DEFAULT}, {1, SDMMC_FREQ_DEFAULT}, {1, SDMMC_FREQ_PROBING}};
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        esp_err_t e = try_mount(tries[i].width, tries[i].freq);
        if (e == ESP_OK) {
            g_sd_mounted = true;
            uint64_t mb = ((uint64_t)s_card->csd.capacity) * s_card->csd.sector_size / (1024 * 1024);
            snprintf(s_info, sizeof(s_info), "%s %llu MB (%d-bit)", s_card->cid.name, mb, tries[i].width);
            ESP_LOGI(TAG, "SD mounted: %s", s_info);
            return true;
        }
        ESP_LOGW(TAG, "SD mount %d-bit @%d kHz failed: %s", tries[i].width, tries[i].freq, esp_err_to_name(e));
        if (e == ESP_FAIL) {
            snprintf(s_info, sizeof(s_info), "card found but not FAT32");
            return false;   /* card answered, filesystem problem: retrying won't help */
        }
    }
    snprintf(s_info, sizeof(s_info), "no card detected");
    return false;
}

void storage_unmount(void)
{
    if (g_sd_mounted) {
        esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card);
        g_sd_mounted = false;
        s_card = NULL;
    }
}

const char *storage_info(void)
{
    return s_info;
}

/* ---- USB drive mode: hand the raw card to USB mass storage, then take it back */
sdmmc_card_t *storage_take_card_for_usb(void)
{
    storage_unmount();                     /* releases only slot 0; WiFi (slot 1) keeps running */
    sdmmc_card_t *card = calloc(1, sizeof(sdmmc_card_t));
    if (!card) {
        return NULL;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = s_pwr;
    sdmmc_host_state_t st = {0};
    sdmmc_host_get_state(&st);
    if (!st.host_initialized && sdmmc_host_init() != ESP_OK) {
        free(card);
        return NULL;
    }
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);     /* ignore error: slot may already be free */
    if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_0, &slot) != ESP_OK || sdmmc_card_init(&host, card) != ESP_OK) {
        sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
        free(card);
        storage_mount();
        return NULL;
    }
    return card;
}

void storage_return_card_from_usb(sdmmc_card_t *card)
{
    sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
    free(card);
    storage_mount();
}
