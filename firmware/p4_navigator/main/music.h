#pragma once
#include <stdbool.h>

typedef enum { MUSIC_IDLE, MUSIC_PLAYING, MUSIC_PAUSED } music_state_t;

bool          music_init(void);         /* needs the SD card mounted */
bool          music_available(void);
int           music_count(void);
const char   *music_name(int idx);
int           music_current(void);
music_state_t music_state(void);
void          music_play(int idx);
void          music_toggle(void);
void          music_next(void);
void          music_prev(void);
void          music_stop(void);
void          music_set_volume(int vol);
void          music_set_shuffle(bool on);
void          music_set_repeat(bool on);
/* call periodically from the UI thread (auto-advance) */
void          music_tick(void);
void          music_rescan(void);
