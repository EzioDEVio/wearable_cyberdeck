/* Synthesised sci-fi UI sounds (generated in code, no samples) */
#pragma once

typedef enum {
    SFX_TAP, SFX_KEY, SFX_TAB, SFX_HOME, SFX_EXIT, SFX_SWIPE, SFX_ERROR, SFX_SUCCESS, SFX_BLIP, SFX_COUNT
} sfx_t;

void sfx_init(void);
void sfx_play(sfx_t s);       /* non-blocking; ignored while music plays or sounds are off */
