/*
 * USB drive mode: the microSD card appears on the PC as a removable drive over the
 * board's HIGH-SPEED USB-C port (USB OTG, TinyUSB mass storage). While active, the deck's
 * own apps can't use the card; leaving the mode gives it back.
 */
#include <stdio.h>
#include "esp_log.h"
#include "tinyusb.h"
#include "tusb_msc_storage.h"
#include "storage.h"
#include "music.h"
#include "usbdrive.h"

static const char *TAG = "usbdrive";
static sdmmc_card_t *s_card;
static bool s_active, s_driver;

bool usbdrive_active(void)
{
    return s_active;
}

bool usbdrive_host_connected(void)
{
    return s_active && tinyusb_msc_storage_in_use_by_usb_host();
}

esp_err_t usbdrive_start(void)
{
    if (s_active) {
        return ESP_OK;
    }
    music_stop();
    s_card = storage_take_card_for_usb();
    if (!s_card) {
        ESP_LOGE(TAG, "no SD card");
        return ESP_ERR_NOT_FOUND;
    }
    const tinyusb_msc_sdmmc_config_t mc = {
        .card = s_card,
        .mount_config.max_files = 5,
    };
    esp_err_t err = tinyusb_msc_storage_init_sdmmc(&mc);
    if (err != ESP_OK) {
        storage_return_card_from_usb(s_card);
        s_card = NULL;
        return err;
    }
    if (!s_driver) {
        const tinyusb_config_t tc = {0};    /* default descriptors from Kconfig */
        err = tinyusb_driver_install(&tc);
        if (err != ESP_OK) {
            tinyusb_msc_storage_deinit();
            storage_return_card_from_usb(s_card);
            s_card = NULL;
            return err;
        }
        s_driver = true;
    }
    s_active = true;
    ESP_LOGI(TAG, "SD card exposed over USB");
    return ESP_OK;
}

void usbdrive_stop(void)
{
    if (!s_active) {
        return;
    }
    /* disconnect from the PC first, then release the card */
    if (s_driver) {
        tinyusb_driver_uninstall();
        s_driver = false;
    }
    tinyusb_msc_storage_deinit();
    storage_return_card_from_usb(s_card);
    s_card = NULL;
    s_active = false;
    music_rescan();
    ESP_LOGI(TAG, "SD card back on the deck");
}
