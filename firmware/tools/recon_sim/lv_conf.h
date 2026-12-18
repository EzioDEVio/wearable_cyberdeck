#ifndef LV_CONF_H
#define LV_CONF_H
#include <stdint.h>

/* Match the deck where it affects rendering. Everything else falls back to
 * lv_conf_internal.h defaults. */
#define LV_COLOR_DEPTH 16

/* use C library malloc so the large PSRAM canvas allocations have room */
#define LV_USE_STDLIB_MALLOC   LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING   LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF  LV_STDLIB_CLIB

#define LV_USE_LOG 0

/* software renderer, complex (gradients/arcs/rounded) like the deck */
#define LV_USE_DRAW_SW 1
#define LV_DRAW_SW_COMPLEX 1

/* widgets the recon page uses */
#define LV_USE_CANVAS 1
#define LV_USE_TABLE 1
#define LV_USE_BUTTON 1
#define LV_USE_LABEL 1
#define LV_USE_IMAGE 1

#define LV_USE_SNAPSHOT 1

/* fonts: deck uses montserrat_14 (bpp4) as the base, plus compressed-font path */
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14
#define LV_USE_FONT_COMPRESSED 1
#define LV_FONT_FMT_TXT_LARGE 0

#endif /* LV_CONF_H */
