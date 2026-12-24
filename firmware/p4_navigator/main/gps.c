/*
 * ATGM336H (CASIC) GPS + BDS NMEA driver
 * - auto-detects baud rate (module default 9600)
 * - parses RMC / GGA / GSA / GSV from any talker (GP, BD, GB, GL, GA, GN)
 * - keeps a breadcrumb track and syncs the system clock from GPS time
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/uart.h"
#include "app_config.h"
#include "gps.h"
#include "geo.h"

static const char *TAG = "gps";

static SemaphoreHandle_t s_lock;
static gps_data_t s_gps;
static gps_point_t s_track[GPS_TRACK_LEN];
static int s_track_head, s_track_count;
static char s_last_line[100];
static uint32_t s_last_valid_ms;
static volatile int s_pending_mode = -1, s_pending_rate = -1;
static volatile bool s_pending_cold;

static const uint32_t BAUDS[] = {9600, 115200, 38400, 57600, 19200, 4800};

static inline uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ---------------------------------------------------------------------- */
static void send_pcas(const char *body)
{
    uint8_t ck = 0;
    for (const char *p = body; *p; p++) {
        ck ^= (uint8_t) * p;
    }
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "$%s*%02X\r\n", body, ck);
    uart_write_bytes(GPS_UART_NUM, buf, n);
    ESP_LOGI(TAG, "-> %.*s", n - 2, buf);
}

static void set_baud(uint32_t b)
{
    uart_wait_tx_done(GPS_UART_NUM, pdMS_TO_TICKS(200));
    uart_set_baudrate(GPS_UART_NUM, b);
    uart_flush_input(GPS_UART_NUM);
    s_gps.baud = b;
}

static void do_apply_config(int mode, int rate)
{
    static const int rate_ms[] = {1000, 500, 200, 100};
    if (mode >= 0 && mode <= 6) {
        char b[16];
        snprintf(b, sizeof(b), "PCAS04,%d", mode + 1);
        send_pcas(b);
    }
    if (rate >= 0 && rate <= 3) {
        if (rate > 0 && s_gps.baud < 115200) {
            send_pcas("PCAS01,5");          /* 115200 baud */
            vTaskDelay(pdMS_TO_TICKS(150));
            set_baud(115200);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        char b[20];
        snprintf(b, sizeof(b), "PCAS02,%d", rate_ms[rate]);
        send_pcas(b);
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    send_pcas("PCAS00");                     /* save to module flash */
}

/* ---------------------------------------------------------------------- */
static double nmea_coord(const char *v, const char *hemi)
{
    if (!v || !*v) {
        return NAN;
    }
    double raw = atof(v);
    int deg = (int)(raw / 100);
    double d = deg + (raw - deg * 100) / 60.0;
    if (hemi && (*hemi == 'S' || *hemi == 'W')) {
        d = -d;
    }
    return d;
}

static char talker_sys(const char *t)
{
    if (t[0] == 'G' && t[1] == 'P') {
        return 'P';
    }
    if ((t[0] == 'B' && t[1] == 'D') || (t[0] == 'G' && t[1] == 'B')) {
        return 'B';
    }
    if (t[0] == 'G' && t[1] == 'L') {
        return 'L';
    }
    if (t[0] == 'G' && t[1] == 'A') {
        return 'A';
    }
    if ((t[0] == 'G' && t[1] == 'Q') || (t[0] == 'Q' && t[1] == 'Z')) {
        return 'Q';
    }
    return 'N';
}

static char sysid_to_sys(int id)
{
    switch (id) {
    case 1: return 'P';
    case 2: return 'L';
    case 3: return 'A';
    case 4: return 'B';
    case 5: return 'Q';
    default: return 'N';
    }
}

static gps_sv_t *sv_find(char sys, uint8_t prn, bool create)
{
    for (int i = 0; i < s_gps.sv_count; i++) {
        if (s_gps.sv[i].sys == sys && s_gps.sv[i].prn == prn) {
            return &s_gps.sv[i];
        }
    }
    if (!create) {
        return NULL;
    }
    if (s_gps.sv_count < GPS_MAX_SV) {
        gps_sv_t *s = &s_gps.sv[s_gps.sv_count++];
        memset(s, 0, sizeof(*s));
        s->sys = sys;
        s->prn = prn;
        return s;
    }
    return NULL;
}

static void sv_prune(void)
{
    uint32_t t = now_ms();
    int j = 0;
    for (int i = 0; i < s_gps.sv_count; i++) {
        if (t - s_gps.sv[i].seen_ms < 6000) {
            s_gps.sv[j++] = s_gps.sv[i];
        }
    }
    s_gps.sv_count = j;
    s_gps.sats_view = j;
}

static void sync_clock(void)
{
    if (!s_gps.time_valid || s_gps.year < 2024) {
        return;
    }
    struct tm tm = {
        .tm_year = s_gps.year - 1900, .tm_mon = s_gps.month - 1, .tm_mday = s_gps.day,
        .tm_hour = s_gps.hour, .tm_min = s_gps.min, .tm_sec = s_gps.sec,
    };
    setenv("TZ", "UTC0", 1);
    tzset();
    time_t g = mktime(&tm);
    time_t n = time(NULL);
    if (llabs((long long)(g - n)) > 2) {
        struct timeval tv = {.tv_sec = g};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "clock set from GPS");
    }
}

static void track_add(void)
{
    static uint32_t last_ms;
    uint32_t t = now_ms();
    if (!s_gps.fix || t - last_ms < 2000) {
        return;
    }
    if (s_track_count > 0) {
        int last = (s_track_head + GPS_TRACK_LEN - 1) % GPS_TRACK_LEN;
        double d = geo_distance_m(s_track[last].lat, s_track[last].lon, s_gps.lat, s_gps.lon);
        if (d < 5.0 && t - last_ms < 30000) {
            return;
        }
    }
    last_ms = t;
    s_track[s_track_head].lat = s_gps.lat;
    s_track[s_track_head].lon = s_gps.lon;
    s_track_head = (s_track_head + 1) % GPS_TRACK_LEN;
    if (s_track_count < GPS_TRACK_LEN) {
        s_track_count++;
    }
}

/* Split NMEA sentence (without '$' and checksum) into fields in place */
static int split(char *s, char **f, int max)
{
    int n = 0;
    f[n++] = s;
    while (*s && n < max) {
        if (*s == ',') {
            *s = 0;
            f[n++] = s + 1;
        }
        s++;
    }
    return n;
}

static void parse_line(char *line)
{
    size_t len = strlen(line);
    if (len < 8 || line[0] != '$') {
        return;
    }
    char *star = strrchr(line, '*');
    if (!star || star - line < 6) {
        return;
    }
    uint8_t ck = 0;
    for (char *p = line + 1; p < star; p++) {
        ck ^= (uint8_t) * p;
    }
    if ((uint8_t)strtol(star + 1, NULL, 16) != ck) {
        s_gps.cksum_err++;
        return;
    }
    snprintf(s_last_line, sizeof(s_last_line), "%s", line);
    *star = 0;

    char *f[40];
    int n = split(line + 1, f, 40);
    const char *id = f[0];
    if (strlen(id) < 5) {
        return;
    }
    const char *type = id + strlen(id) - 3;
    char sys = talker_sys(id);
    s_gps.sentences++;
    s_last_valid_ms = now_ms();

    if (!strcmp(type, "RMC") && n >= 10) {
        bool valid = f[2][0] == 'A';
        if (strlen(f[1]) >= 6) {
            s_gps.hour = (f[1][0] - '0') * 10 + f[1][1] - '0';
            s_gps.min  = (f[1][2] - '0') * 10 + f[1][3] - '0';
            s_gps.sec  = (f[1][4] - '0') * 10 + f[1][5] - '0';
        }
        if (strlen(f[9]) >= 6) {
            s_gps.day   = (f[9][0] - '0') * 10 + f[9][1] - '0';
            s_gps.month = (f[9][2] - '0') * 10 + f[9][3] - '0';
            s_gps.year  = 2000 + (f[9][4] - '0') * 10 + f[9][5] - '0';
            s_gps.time_valid = s_gps.year >= 2024;
        }
        if (valid) {
            double la = nmea_coord(f[3], f[4]), lo = nmea_coord(f[5], f[6]);
            if (!isnan(la) && !isnan(lo)) {
                s_gps.lat = la;
                s_gps.lon = lo;
            }
            s_gps.speed_kmh = f[7][0] ? atof(f[7]) * 1.852f : 0;
            if (f[8][0]) {
                s_gps.course_deg = atof(f[8]);
            }
        }
        s_gps.fix = valid;
        if (!valid) {
            s_gps.fix_type = 1;
        }
        static uint32_t last_sync;
        if (now_ms() - last_sync > 60000 || last_sync == 0) {
            last_sync = now_ms();
            sync_clock();
        }
        track_add();
    } else if (!strcmp(type, "GGA") && n >= 10) {
        s_gps.quality = atoi(f[6]);
        if (s_gps.quality > 0) {
            double la = nmea_coord(f[2], f[3]), lo = nmea_coord(f[4], f[5]);
            if (!isnan(la) && !isnan(lo)) {
                s_gps.lat = la;
                s_gps.lon = lo;
            }
            s_gps.alt_m = atof(f[9]);
        }
        if (f[8][0]) {
            s_gps.hdop = atof(f[8]);
        }
        int used = atoi(f[7]);
        if (used > 0 || s_gps.quality == 0) {
            s_gps.sats_used = used;
        }
    } else if (!strcmp(type, "GSA") && n >= 18) {
        int ft = atoi(f[2]);
        if (ft >= 1 && ft <= 3) {
            s_gps.fix_type = ft;
        }
        s_gps.pdop = atof(f[15]);
        s_gps.hdop = atof(f[16]);
        s_gps.vdop = atof(f[17]);
        char gsys = sys;
        if (n >= 19 && f[18][0]) {
            gsys = sysid_to_sys(atoi(f[18]));
        }
        for (int i = 0; i < s_gps.sv_count; i++) {
            if (gsys == 'N' || s_gps.sv[i].sys == gsys) {
                s_gps.sv[i].used = false;
            }
        }
        for (int i = 3; i <= 14; i++) {
            if (!f[i][0]) {
                continue;
            }
            int prn = atoi(f[i]);
            for (int k = 0; k < s_gps.sv_count; k++) {
                if (s_gps.sv[k].prn == prn && (gsys == 'N' || s_gps.sv[k].sys == gsys)) {
                    s_gps.sv[k].used = true;
                }
            }
        }
    } else if (!strcmp(type, "GSV") && n >= 4) {
        uint32_t t = now_ms();
        /* groups of 4 (prn, elev, az, snr); NMEA 4.1 adds a trailing signal id */
        for (int i = 4; i + 3 < n; i += 4) {
            if (!f[i][0]) {
                break;
            }
            gps_sv_t *s = sv_find(sys, (uint8_t)atoi(f[i]), true);
            if (!s) {
                break;
            }
            s->elev = (i + 1 < n) ? atoi(f[i + 1]) : 0;
            s->az   = (i + 2 < n) ? atoi(f[i + 2]) : 0;
            s->snr  = (i + 3 < n) ? atoi(f[i + 3]) : 0;
            s->seen_ms = t;
        }
        sv_prune();
    }
}

/* ---------------------------------------------------------------------- */
static void gps_task(void *arg)
{
    uint8_t buf[256];
    char line[128];
    int ll = 0;
    int baud_idx = 0;
    uint32_t baud_since = now_ms();
    uint32_t diag_ms = now_ms(), raw_bytes = 0;

    while (1) {
        int n = uart_read_bytes(GPS_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n > 0) {
            raw_bytes += n;
        }
        if (now_ms() - diag_ms > 5000) {
            diag_ms = now_ms();
            char ll2[100];
            snprintf(ll2, sizeof(ll2), "%s", s_last_line);
            ESP_LOGI(TAG, "diag: rx %lu bytes/5s baud %lu conn %d sentences %lu cksum_err %lu fix %d type %d used %d view %d sv %d last '%s'",
                     (unsigned long)raw_bytes, (unsigned long)s_gps.baud, s_gps.connected, (unsigned long)s_gps.sentences,
                     (unsigned long)s_gps.cksum_err, s_gps.fix, s_gps.fix_type, s_gps.sats_used, s_gps.sats_view, s_gps.sv_count, ll2);
            raw_bytes = 0;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '$') {
                ll = 0;
            }
            if (c == '\n' || c == '\r') {
                if (ll > 0) {
                    line[ll] = 0;
                    parse_line(line);
                    ll = 0;
                }
            } else if (ll < (int)sizeof(line) - 1) {
                line[ll++] = c;
            }
        }
        uint32_t t = now_ms();
        s_gps.connected = (t - s_last_valid_ms) < 3000 && s_last_valid_ms != 0;
        if (!s_gps.connected) {
            s_gps.fix = false;
        }
        /* auto-baud: cycle through rates until valid NMEA arrives */
        if (!s_gps.connected && t - baud_since > 2500) {
            baud_idx = (baud_idx + 1) % (int)(sizeof(BAUDS) / sizeof(BAUDS[0]));
            set_baud(BAUDS[baud_idx]);
            baud_since = t;
        } else if (s_gps.connected) {
            baud_since = t;
        }
        int pm = s_pending_mode, pr = s_pending_rate;
        bool cold = s_pending_cold;
        s_pending_mode = s_pending_rate = -1;
        s_pending_cold = false;
        xSemaphoreGive(s_lock);

        if ((pm >= 0 || pr >= 0) && s_gps.connected) {
            do_apply_config(pm, pr);
        }
        if (cold) {
            send_pcas("PCAS10,2");
        }
    }
}

void gps_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    memset(&s_gps, 0, sizeof(s_gps));
    s_gps.baud = BAUDS[0];
    uart_config_t cfg = {
        .baud_rate = (int)BAUDS[0],
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(GPS_UART_NUM, 4096, 512, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(GPS_UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(GPS_UART_NUM, GPS_TX_PIN, GPS_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    xTaskCreate(gps_task, "gps", 4096, NULL, 5, NULL);
}

void gps_get(gps_data_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_gps;
    xSemaphoreGive(s_lock);
}

int gps_track_get(gps_point_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_track_count < max ? s_track_count : max;
    int start = (s_track_head + GPS_TRACK_LEN - n) % GPS_TRACK_LEN;
    for (int i = 0; i < n; i++) {
        out[i] = s_track[(start + i) % GPS_TRACK_LEN];
    }
    xSemaphoreGive(s_lock);
    return n;
}

void gps_track_clear(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_track_head = s_track_count = 0;
    xSemaphoreGive(s_lock);
}

void gps_apply_config(uint8_t mode_idx, uint8_t rate_idx)
{
    s_pending_mode = mode_idx;
    s_pending_rate = rate_idx;
}

void gps_cold_start(void)
{
    s_pending_cold = true;
}

void gps_last_line(char *buf, int len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(buf, len, "%s", s_last_line);
    xSemaphoreGive(s_lock);
}
