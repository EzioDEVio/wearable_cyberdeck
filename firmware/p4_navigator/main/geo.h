#pragma once
#include <stddef.h>
#include <stdbool.h>

/* Great-circle distance in metres */
double geo_distance_m(double lat1, double lon1, double lat2, double lon2);
/* Initial bearing in degrees 0..360 */
double geo_bearing_deg(double lat1, double lon1, double lat2, double lon2);
/* Cardinal text for a bearing ("N", "NE", ...) */
const char *geo_cardinal(double deg);
/* Format distance using metric/imperial units */
void geo_fmt_distance(char *buf, size_t len, double metres, bool metric);
/* Format speed (input km/h) */
void geo_fmt_speed(char *buf, size_t len, double kmh, bool metric);
/* Degrees-minutes-seconds text, e.g. 51°30'26.4"N */
void geo_fmt_dms(char *buf, size_t len, double deg, bool is_lat);
/* 6-char Maidenhead grid locator */
void geo_maidenhead(char *buf, size_t len, double lat, double lon);
/* MGRS grid reference, e.g. "17R LM 51234 04567" (1 m) */
void geo_mgrs(char *buf, size_t len, double lat, double lon);
/* Sun elevation in degrees above the horizon (negative = below) */
double geo_sun_elevation(double lat, double lon, long long unix_utc);
