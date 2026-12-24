#pragma once
#include "gps.h"

#define TRACKLOG_MAX 30000

void tracklog_init(void);
/* Locked access to the saved trail (oldest first); always pair with tracklog_unlock() */
const gps_point_t *tracklog_lock(int *n);
void tracklog_unlock(void);
/* Hide the current trail (the file keeps it, after a "#clear" marker) */
void tracklog_clear(void);
int  tracklog_count(void);
/* Write every saved trail (/tracks) and all waypoints to /sdcard/gpx/deck_<date>.gpx.
 * Returns the number of track points written, -1 on error; out_path gets the file name. */
int  tracklog_export_gpx(char *out_path, int len);
