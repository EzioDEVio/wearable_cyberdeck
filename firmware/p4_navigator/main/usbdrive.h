#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t usbdrive_start(void);        /* SD card -> PC over the high-speed USB-C port */
void      usbdrive_stop(void);         /* give the card back to the deck */
bool      usbdrive_active(void);
bool      usbdrive_host_connected(void);
