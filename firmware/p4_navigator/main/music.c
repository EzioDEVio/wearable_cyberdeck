/* MP3 / WAV player on top of the vendor bsp_extra + esp-audio-player */
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_random.h"
#include "bsp_board_extra.h"
#include "app_config.h"
#include "music.h"

static const char *TAG = "music";
static file_iterator_instance_t *s_it;
static bool s_ok;
static volatile bool s_finished;
static volatile music_state_t s_state = MUSIC_IDLE;
static bool s_user_stop, s_shuffle, s_repeat;
static int s_cur = -1;

static void player_cb(audio_player_cb_ctx_t *ctx)
{
    switch (ctx->audio_event) {
    case AUDIO_PLAYER_CALLBACK_EVENT_PLAYING:
        s_state = MUSIC_PLAYING;
        break;
    case AUDIO_PLAYER_CALLBACK_EVENT_PAUSE:
        s_state = MUSIC_PAUSED;
        break;
    case AUDIO_PLAYER_CALLBACK_EVENT_IDLE:
        if (s_state == MUSIC_PLAYING) {
            s_finished = true;
        }
        s_state = MUSIC_IDLE;
        break;
    default:
        break;
    }
}

bool music_init(void)
{
    if (bsp_extra_codec_init() != ESP_OK || bsp_extra_player_init() != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed");
        return false;
    }
    bsp_extra_player_register_callback(player_cb, NULL);
    s_ok = true;
    music_rescan();
    return true;
}

void music_rescan(void)
{
    struct stat st;
    if (stat(MUSIC_DIR, &st) != 0) {
        ESP_LOGW(TAG, "%s not found", MUSIC_DIR);
        return;
    }
    if (!s_it) {
        bsp_extra_file_instance_init(MUSIC_DIR, &s_it);
    }
}

bool music_available(void)
{
    return s_ok && s_it && file_iterator_get_count(s_it) > 0;
}

int music_count(void)
{
    return s_it ? (int)file_iterator_get_count(s_it) : 0;
}

const char *music_name(int idx)
{
    return s_it ? file_iterator_get_name_from_index(s_it, idx) : "";
}

int music_current(void)
{
    return s_cur;
}

music_state_t music_state(void)
{
    return s_state;
}

void music_play(int idx)
{
    if (!music_available() || idx < 0 || idx >= music_count()) {
        return;
    }
    s_user_stop = false;
    s_cur = idx;
    file_iterator_set_index(s_it, idx);
    if (bsp_extra_player_play_index(s_it, idx) == ESP_OK) {
        s_state = MUSIC_PLAYING;
    }
}

void music_toggle(void)
{
    if (s_state == MUSIC_PLAYING) {
        audio_player_pause();
    } else if (s_state == MUSIC_PAUSED) {
        audio_player_resume();
    } else {
        music_play(s_cur < 0 ? 0 : s_cur);
    }
}

void music_next(void)
{
    int n = music_count();
    if (!n) {
        return;
    }
    int next = s_shuffle ? (int)(esp_random() % n) : (s_cur + 1) % n;
    music_play(next);
}

void music_prev(void)
{
    int n = music_count();
    if (!n) {
        return;
    }
    music_play((s_cur - 1 + n) % n);
}

void music_stop(void)
{
    s_user_stop = true;
    audio_player_stop();
    s_state = MUSIC_IDLE;
}

void music_set_volume(int vol)
{
    int set;
    if (s_ok) {
        bsp_extra_codec_volume_set(vol, &set);
    }
}

void music_set_shuffle(bool on)
{
    s_shuffle = on;
}

void music_set_repeat(bool on)
{
    s_repeat = on;
}

void music_tick(void)
{
    if (s_finished) {
        s_finished = false;
        if (s_user_stop) {
            return;
        }
        if (s_repeat) {
            music_play(s_cur);
        } else if (s_shuffle || s_cur + 1 < music_count()) {
            music_next();
        }
    }
}
