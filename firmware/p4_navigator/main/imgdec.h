#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Decode JPEG (incl. progressive) / PNG / BMP from memory, downscale to fit,
 * return a PSRAM RGB565 buffer (caller frees). */
bool imgdec_load_fit(const uint8_t *data, size_t len, int maxw, int maxh, uint8_t **out, uint16_t *ow, uint16_t *oh);
