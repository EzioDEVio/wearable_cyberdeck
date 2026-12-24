/*
 * Sci-fi interface sounds, synthesised on the fly (sweeps, chirps, filtered noise)
 * and written straight to the ES8311 codec over I2S.
 */
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_log.h"
#include "bsp_board_extra.h"
#include "settings.h"
#include "music.h"
#include "sfx.h"

#define RATE     44100
#define MAX_MS   260

typedef struct {
    float f0, f1;     /* start / end frequency (Hz) */
    int   ms;         /* duration */
    float noise;      /* 0..1 noise mix */
    float decay;      /* envelope decay speed */
    float shape;      /* 0 sine .. 1 hard (square-ish) */
} seg_t;

typedef struct {
    seg_t seg[3];
    int   n;
    float gain;
} sound_t;

static const sound_t SOUNDS[SFX_COUNT] = {
    [SFX_TAP]     = {{{2600, 1900, 32, 0.08f, 6.0f, 0.2f}}, 1, 0.55f},
    [SFX_KEY]     = {{{3400, 3000, 16, 0.15f, 9.0f, 0.0f}}, 1, 0.35f},
    [SFX_TAB]     = {{{420, 1900, 95, 0.30f, 2.0f, 0.1f}}, 1, 0.50f},
    [SFX_HOME]    = {{{660, 700, 70, 0.02f, 3.0f, 0.0f}, {990, 1050, 110, 0.02f, 3.0f, 0.0f}}, 2, 0.55f},
    [SFX_EXIT]    = {{{1500, 300, 120, 0.12f, 2.5f, 0.3f}}, 1, 0.55f},
    [SFX_SWIPE]   = {{{300, 1200, 130, 0.85f, 2.0f, 0.0f}}, 1, 0.45f},
    [SFX_ERROR]   = {{{220, 160, 110, 0.05f, 1.5f, 0.8f}, {180, 120, 150, 0.05f, 2.0f, 0.8f}}, 2, 0.45f},
    [SFX_SUCCESS] = {{{880, 900, 60, 0.0f, 3.0f, 0.1f}, {1175, 1200, 60, 0.0f, 3.0f, 0.1f}, {1760, 1800, 120, 0.0f, 2.5f, 0.1f}}, 3, 0.5f},
    [SFX_BLIP]    = {{{1200, 1250, 40, 0.0f, 4.0f, 0.0f}}, 1, 0.45f},
};

static QueueHandle_t s_q;
static int16_t *s_buf;

static int render(const sound_t *s, float vol)
{
    int idx = 0;
    float ph = 0, lp = 0;
    for (int k = 0; k < s->n; k++) {
        const seg_t *g = &s->seg[k];
        int n = RATE * g->ms / 1000;
        for (int i = 0; i < n && idx < RATE * MAX_MS / 1000; i++, idx++) {
            float t = (float)i / n;
            float f = g->f0 + (g->f1 - g->f0) * t;
            ph += 2.0f * (float)M_PI * f / RATE;
            if (ph > 2 * (float)M_PI) {
                ph -= 2 * (float)M_PI;
            }
            float tone = sinf(ph);
            if (g->shape > 0) {
                tone = tanhf(tone * (1.0f + g->shape * 6.0f)) / tanhf(1.0f + g->shape * 6.0f);
            }
            float nz = ((float)(esp_random() & 0xFFFF) / 32768.0f) - 1.0f;
            lp += (nz - lp) * 0.25f;                     /* soften the noise */
            float v = tone * (1.0f - g->noise) + lp * g->noise * 2.0f;
            float env = expf(-g->decay * t * 3.0f);
            float atk = i < 40 ? i / 40.0f : 1.0f;      /* click-free attack */
            int16_t sm = (int16_t)(v * env * atk * s->gain * vol * 26000.0f);
            s_buf[idx * 2] = sm;
            s_buf[idx * 2 + 1] = sm;
        }
    }
    return idx;
}

static void sfx_task(void *arg)
{
    uint8_t id;
    while (1) {
        if (xQueueReceive(s_q, &id, portMAX_DELAY) != pdTRUE || id >= SFX_COUNT) {
            continue;
        }
        if (!g_settings.sfx_on || music_state() == MUSIC_PLAYING) {
            continue;
        }
        int frames = render(&SOUNDS[id], g_settings.sfx_vol / 100.0f);
        bsp_extra_codec_mute_set(false);
        size_t w = 0;
        bsp_extra_i2s_write(s_buf, frames * 4, &w, 200);
        /* short tail of silence so the DMA flushes the last samples */
        memset(s_buf, 0, 2048);
        bsp_extra_i2s_write(s_buf, 2048, &w, 50);
    }
}

void sfx_init(void)
{
    /* PSRAM is fine: the I2S driver copies into its own DMA buffers */
    s_buf = heap_caps_malloc(RATE * MAX_MS / 1000 * 4 + 4096, MALLOC_CAP_SPIRAM);
    s_q = xQueueCreate(4, 1);
    if (s_buf && s_q) {
        xTaskCreate(sfx_task, "sfx", 4096, NULL, 3, NULL);
    }
}

void sfx_play(sfx_t s)
{
    if (!s_q || !g_settings.sfx_on) {
        return;
    }
    uint8_t id = (uint8_t)s;
    xQueueSend(s_q, &id, 0);
}
