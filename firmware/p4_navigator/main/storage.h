#pragma once
#include <stdbool.h>
#include "sdmmc_cmd.h"

extern bool g_sd_mounted;
bool        storage_mount(void);     /* tries several bus modes; safe to call again */
void        storage_unmount(void);
const char *storage_info(void);
sdmmc_card_t *storage_take_card_for_usb(void);         /* unmounts; NULL on failure (re-mounted) */
void          storage_return_card_from_usb(sdmmc_card_t *card);
