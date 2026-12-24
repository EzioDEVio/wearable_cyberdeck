#include <math.h>
#include <stdio.h>
#include "geo.h"

#define DEG2RAD (M_PI / 180.0)
#define RAD2DEG (180.0 / M_PI)
#define EARTH_R 6371008.8

double geo_distance_m(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * DEG2RAD, p2 = lat2 * DEG2RAD;
    double dp = (lat2 - lat1) * DEG2RAD, dl = (lon2 - lon1) * DEG2RAD;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    return 2 * EARTH_R * atan2(sqrt(a), sqrt(1 - a));
}

double geo_bearing_deg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * DEG2RAD, p2 = lat2 * DEG2RAD, dl = (lon2 - lon1) * DEG2RAD;
    double y = sin(dl) * cos(p2);
    double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    double b = atan2(y, x) * RAD2DEG;
    return fmod(b + 360.0, 360.0);
}

const char *geo_cardinal(double deg)
{
    static const char *c[] = {"N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
                              "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"
                             };
    int i = (int)floor(fmod(deg + 11.25 + 360.0, 360.0) / 22.5);
    return c[i & 15];
}

void geo_fmt_distance(char *buf, size_t len, double m, bool metric)
{
    if (metric) {
        if (m < 1000) {
            snprintf(buf, len, "%.0f m", m);
        } else if (m < 100000) {
            snprintf(buf, len, "%.2f km", m / 1000.0);
        } else {
            snprintf(buf, len, "%.0f km", m / 1000.0);
        }
    } else {
        double ft = m * 3.28084;
        if (ft < 1000) {
            snprintf(buf, len, "%.0f ft", ft);
        } else {
            snprintf(buf, len, "%.2f mi", m / 1609.344);
        }
    }
}

void geo_fmt_speed(char *buf, size_t len, double kmh, bool metric)
{
    if (metric) {
        snprintf(buf, len, "%.1f km/h", kmh);
    } else {
        snprintf(buf, len, "%.1f mph", kmh * 0.621371);
    }
}

void geo_fmt_dms(char *buf, size_t len, double deg, bool is_lat)
{
    char h = is_lat ? (deg >= 0 ? 'N' : 'S') : (deg >= 0 ? 'E' : 'W');
    deg = fabs(deg);
    int d = (int)deg;
    double mf = (deg - d) * 60.0;
    int m = (int)mf;
    double s = (mf - m) * 60.0;
    snprintf(buf, len, "%d\xC2\xB0%02d'%04.1f\"%c", d, m, s, h);
}

void geo_maidenhead(char *buf, size_t len, double lat, double lon)
{
    if (len < 7) {
        return;
    }
    double lo = lon + 180.0, la = lat + 90.0;
    buf[0] = 'A' + (int)(lo / 20);
    buf[1] = 'A' + (int)(la / 10);
    buf[2] = '0' + (int)(fmod(lo, 20) / 2);
    buf[3] = '0' + (int)(fmod(la, 10));
    buf[4] = 'a' + (int)(fmod(lo, 2) * 12);
    buf[5] = 'a' + (int)(fmod(la, 1) * 24);
    buf[6] = 0;
}

/* ---------------------------------------------------------------- UTM / MGRS */
static void utm(double lat, double lon, int *zone, double *east, double *north)
{
    const double a = 6378137.0, f = 1 / 298.257223563, k0 = 0.9996;
    double e2 = f * (2 - f), ep2 = e2 / (1 - e2);
    int z = (int)((lon + 180) / 6) + 1;
    double lon0 = ((z - 1) * 6 - 180 + 3) * DEG2RAD;
    double p = lat * DEG2RAD, l = lon * DEG2RAD;
    double N = a / sqrt(1 - e2 * sin(p) * sin(p));
    double T = tan(p) * tan(p), C = ep2 * cos(p) * cos(p), A = cos(p) * (l - lon0);
    double M = a * ((1 - e2 / 4 - 3 * e2 * e2 / 64 - 5 * e2 * e2 * e2 / 256) * p
                    - (3 * e2 / 8 + 3 * e2 * e2 / 32 + 45 * e2 * e2 * e2 / 1024) * sin(2 * p)
                    + (15 * e2 * e2 / 256 + 45 * e2 * e2 * e2 / 1024) * sin(4 * p)
                    - (35 * e2 * e2 * e2 / 3072) * sin(6 * p));
    *east = k0 * N * (A + (1 - T + C) * A * A * A / 6 + (5 - 18 * T + T * T + 72 * C - 58 * ep2) * pow(A, 5) / 120) + 500000.0;
    *north = k0 * (M + N * tan(p) * (A * A / 2 + (5 - T + 9 * C + 4 * C * C) * pow(A, 4) / 24
                                     + (61 - 58 * T + T * T + 600 * C - 330 * ep2) * pow(A, 6) / 720));
    if (lat < 0) {
        *north += 10000000.0;
    }
    *zone = z;
}

void geo_mgrs(char *buf, size_t len, double lat, double lon)
{
    if (lat < -80 || lat > 84) {
        snprintf(buf, len, "--");
        return;
    }
    int zone;
    double e, n;
    utm(lat, lon, &zone, &e, &n);
    static const char *bands = "CDEFGHJKLMNPQRSTUVWXX";
    char band = bands[(int)((lat + 80) / 8)];
    static const char *cols[3] = {"ABCDEFGH", "JKLMNPQR", "STUVWXYZ"};
    static const char *rows = "ABCDEFGHJKLMNPQRSTUV";
    int ce = (int)(e / 100000);
    char col = cols[(zone - 1) % 3][(ce - 1 + 8) % 8];
    int rn = ((int)(n / 100000) + (zone % 2 == 0 ? 5 : 0)) % 20;
    char row = rows[rn];
    snprintf(buf, len, "%d%c %c%c %05d %05d", zone, band, col, row, (int)fmod(e, 100000), (int)fmod(n, 100000));
}

/* ---------------------------------------------------------------- sun */
double geo_sun_elevation(double lat, double lon, long long unix_utc)
{
    double d = unix_utc / 86400.0 - 10957.5;               /* days since J2000 */
    double g = fmod(357.529 + 0.98560028 * d, 360) * DEG2RAD;
    double q = fmod(280.459 + 0.98564736 * d, 360);
    double L = (q + 1.915 * sin(g) + 0.020 * sin(2 * g)) * DEG2RAD;
    double eps = (23.439 - 0.00000036 * d) * DEG2RAD;
    double ra = atan2(cos(eps) * sin(L), cos(L));
    double dec = asin(sin(eps) * sin(L));
    double gmst = fmod(18.697374558 + 24.06570982441908 * d, 24);
    double ha = (gmst * 15 + lon) * DEG2RAD - ra;
    double p = lat * DEG2RAD;
    return asin(sin(p) * sin(dec) + cos(p) * cos(dec) * cos(ha)) * RAD2DEG;
}
