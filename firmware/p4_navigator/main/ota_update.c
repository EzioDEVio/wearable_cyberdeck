/*
 * ota_update.c - P4 app + C6 co-processor updates over WiFi or from the SD card.
 * See ota_update.h for the delivery paths.
 */
#include "ota_update.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_hosted.h"
#include "bsp/esp-bsp.h"
#include "lvgl.h"
#include "storage.h"
#include "net.h"
#include "recon_ota.h"
#include "recon_c6flash.h"

#ifndef OTA_KEY
#error "OTA_KEY must be defined (main/CMakeLists.txt reads it from ota_key.txt)"
#endif

static const char *TAG = "ota";

#define P4_SD_FILE   OTA_SD_DIR "/p4.bin"
#define C6_SD_FILE   OTA_SD_DIR "/c6.bin"
#define CHUNK        (16 * 1024)
#define C6_MAX_IMG   (4 * 1024 * 1024)

static httpd_handle_t s_httpd;
static volatile bool  s_busy;          /* one update at a time */
static char           s_status[96];

/* ------------------------------------------------------------------ overlay */

static lv_obj_t *s_ov, *s_ov_lbl;

static void overlay(const char *fmt, ...)
{
    char txt[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(txt, sizeof(txt), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", txt);
    if (!bsp_display_lock(200)) return;
    if (!s_ov) {
        s_ov = lv_obj_create(lv_layer_top());
        lv_obj_set_size(s_ov, 440, 140);
        lv_obj_center(s_ov);
        lv_obj_set_style_bg_color(s_ov, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_ov, LV_OPA_90, 0);
        lv_obj_set_style_border_color(s_ov, lv_color_hex(0xF5C400), 0);
        lv_obj_set_style_border_width(s_ov, 3, 0);
        lv_obj_clear_flag(s_ov, LV_OBJ_FLAG_SCROLLABLE);
        s_ov_lbl = lv_label_create(s_ov);
        lv_obj_set_style_text_color(s_ov_lbl, lv_color_hex(0x39FF14), 0);
        lv_obj_set_style_text_font(s_ov_lbl, &lv_font_montserrat_24, 0);
        lv_obj_center(s_ov_lbl);
    }
    lv_label_set_text(s_ov_lbl, txt);
    bsp_display_unlock();
}

static void overlay_hide(void)
{
    if (!s_ov || !bsp_display_lock(200)) return;
    lv_obj_delete(s_ov);
    s_ov = s_ov_lbl = NULL;
    bsp_display_unlock();
}

/* ---------------------------------------------------------- P4 app writer */

typedef struct {
    esp_ota_handle_t       h;
    const esp_partition_t *part;
    size_t                 done, total;
    int                    last_pct;
    bool                   checked;
} p4_writer_t;

static esp_err_t p4_begin(p4_writer_t *w, size_t total)
{
    memset(w, 0, sizeof(*w));
    w->total = total;
    w->last_pct = -1;
    w->part = esp_ota_get_next_update_partition(NULL);
    if (!w->part) return ESP_ERR_NOT_FOUND;   /* still on the old single-slot table */
    if (total > w->part->size) return ESP_ERR_INVALID_SIZE;
    return esp_ota_begin(w->part, OTA_WITH_SEQUENTIAL_WRITES, &w->h);
}

static esp_err_t p4_write(p4_writer_t *w, const uint8_t *data, size_t n)
{
    if (!w->checked) {
        /* first chunk: header + app descriptor; reject a non-P4 image early */
        const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
        if (n < need) return ESP_ERR_INVALID_SIZE;
        const esp_image_header_t *ih = (const esp_image_header_t *)data;
        if (ih->magic != ESP_IMAGE_HEADER_MAGIC || ih->chip_id != ESP_CHIP_ID_ESP32P4) {
            ESP_LOGE(TAG, "not an ESP32-P4 app image (magic %02x chip %d)", ih->magic, ih->chip_id);
            return ESP_ERR_INVALID_VERSION;
        }
        const esp_app_desc_t *nd = (const esp_app_desc_t *)(data + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
        ESP_LOGI(TAG, "incoming image: %s v%s (%s %s)", nd->project_name, nd->version, nd->date, nd->time);
        w->checked = true;
    }
    esp_err_t e = esp_ota_write(w->h, data, n);
    if (e != ESP_OK) return e;
    w->done += n;
    int pct = w->total ? (int)(w->done * 100 / w->total) : 0;
    if (pct / 5 != w->last_pct / 5) {
        w->last_pct = pct;
        overlay("Updating deck firmware\n%d%%", pct);
    }
    return ESP_OK;
}

static esp_err_t p4_finish(p4_writer_t *w)
{
    esp_err_t e = esp_ota_end(w->h);          /* verifies the whole image */
    if (e == ESP_OK) e = esp_ota_set_boot_partition(w->part);
    if (e == ESP_OK) ESP_LOGW(TAG, "P4 update written to %s (%u bytes)", w->part->label, (unsigned)w->done);
    return e;
}

static void reboot_soon(const char *why)
{
    overlay("%s\nRebooting...", why);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
}

/* ------------------------------------------------------------- SD install */

static bool file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* rename src -> dst, replacing dst (FAT rename fails if dst exists) */
static void move_file(const char *src, const char *dst)
{
    unlink(dst);
    if (rename(src, dst) != 0) ESP_LOGW(TAG, "rename %s -> %s failed", src, dst);
}

/* True if the image file is byte-identical to the running app (same ELF hash). */
static bool same_as_running(FILE *fp)
{
    uint8_t hdr[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)];
    bool same = false;
    if (fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr)) {
        const esp_app_desc_t *nd = (const esp_app_desc_t *)(hdr + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
        same = memcmp(nd->app_elf_sha256, esp_app_get_description()->app_elf_sha256, 32) == 0;
    }
    fseek(fp, 0, SEEK_SET);
    return same;
}

static void sd_install_p4(void)
{
    if (!g_sd_mounted || !file_exists(P4_SD_FILE)) return;

    /* rename FIRST so a bad file can never cause a reboot loop */
    const char *work = P4_SD_FILE ".done";
    move_file(P4_SD_FILE, work);
    FILE *fp = fopen(work, "rb");
    if (!fp) return;
    if (same_as_running(fp)) {
        ESP_LOGI(TAG, "SD p4.bin is the running firmware, skipped");
        fclose(fp);
        return;
    }
    fseek(fp, 0, SEEK_END);
    size_t total = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    uint8_t *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    p4_writer_t w;
    esp_err_t e = buf ? p4_begin(&w, total) : ESP_ERR_NO_MEM;
    overlay("Updating deck firmware\nfrom SD card...");
    size_t n;
    while (e == ESP_OK && (n = fread(buf, 1, CHUNK, fp)) > 0) e = p4_write(&w, buf, n);
    if (e == ESP_OK && w.done != total) e = ESP_FAIL;
    if (e == ESP_OK) e = p4_finish(&w);
    else if (w.h) esp_ota_abort(w.h);
    fclose(fp);
    free(buf);

    if (e == ESP_OK) reboot_soon("Update installed");
    ESP_LOGE(TAG, "SD P4 update failed: %s", esp_err_to_name(e));
    move_file(work, P4_SD_FILE ".failed");
    overlay("SD update FAILED\n%s", esp_err_to_name(e));
    vTaskDelay(pdMS_TO_TICKS(3000));
    overlay_hide();
}

/* ------------------------------------------------------ rollback confirm */

static void confirm_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(OTA_CONFIRM_SECONDS * 1000));
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGW(TAG, "new firmware confirmed good (%s)", esp_err_to_name(e));
    vTaskDelete(NULL);
}

static void refresh_status(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    snprintf(s_status, sizeof(s_status), "OTA :%d  slot %s  v%s",
             OTA_HTTP_PORT, run ? run->label : "?", esp_app_get_description()->version);
}

const char *ota_status_line(void)
{
    if (!s_status[0]) refresh_status();
    return s_status;
}

void ota_boot_check(void)
{
    refresh_status();
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGW(TAG, "running a NEW image from %s; confirming in %d s unless it crashes",
                 run->label, OTA_CONFIRM_SECONDS);
        xTaskCreate(confirm_task, "ota_ok", 3072, NULL, 2, NULL);
    }
    if (!esp_ota_get_next_update_partition(NULL))
        ESP_LOGW(TAG, "no OTA slot in the partition table; flash once over USB to enable OTA");
    else
        sd_install_p4();
}

/* --------------------------------------------------------- C6 via hosted */

typedef struct { uint8_t *img; size_t len; } c6_job_t;

static void c6_progress(int pct, const char *stage)
{
    overlay("Updating C6 radio\n%d%% %s", pct, stage ? stage : "");
}

static bool c6_image_ok(const uint8_t *img, size_t len)
{
    const esp_image_header_t *ih = (const esp_image_header_t *)img;
    return len > sizeof(*ih) && ih->magic == ESP_IMAGE_HEADER_MAGIC && ih->chip_id == ESP_CHIP_ID_ESP32C6;
}

static void c6_push_task(void *arg)
{
    c6_job_t *j = arg;
    recon_ota_result_t r = recon_ota_push_mem(j->img, j->len, c6_progress);
    heap_caps_free(j->img);
    free(j);
    if (r == RECON_OTA_OK) overlay("C6 updated\nreconnecting...");
    else                   overlay("C6 update FAILED\n%s", recon_ota_strerror(r));
    vTaskDelay(pdMS_TO_TICKS(4000));
    overlay_hide();
    s_busy = false;
    vTaskDelete(NULL);
}

/* takes ownership of img (PSRAM) */
static bool c6_start(uint8_t *img, size_t len)
{
    c6_job_t *j = malloc(sizeof(*j));
    if (!j) { heap_caps_free(img); return false; }
    j->img = img;
    j->len = len;
    if (xTaskCreate(c6_push_task, "c6ota", 6144, j, 5, NULL) != pdPASS) {
        heap_caps_free(img);
        free(j);
        return false;
    }
    return true;
}

static void c6_sd_task(void *arg)
{
    /* wait for the hosted link (WiFi init done) */
    net_status_t ns;
    for (int i = 0; i < 90; i++) {
        net_get_status(&ns);
        if (ns.ready) break;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    vTaskDelay(pdMS_TO_TICKS(8000));   /* let the recon link settle too */

    if (!ns.ready || s_busy || recon_c6flash_busy()) goto out;
    const char *work = C6_SD_FILE ".done";
    move_file(C6_SD_FILE, work);       /* first, so a host restart can't loop */
    FILE *fp = fopen(work, "rb");
    if (!fp) goto out;
    fseek(fp, 0, SEEK_END);
    size_t len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *img = (len && len <= C6_MAX_IMG) ? heap_caps_malloc(len, MALLOC_CAP_SPIRAM) : NULL;
    bool ok = img && fread(img, 1, len, fp) == len && c6_image_ok(img, len);
    fclose(fp);
    if (!ok) {
        ESP_LOGE(TAG, "SD c6.bin is not a valid ESP32-C6 image");
        heap_caps_free(img);
        move_file(work, C6_SD_FILE ".failed");
        goto out;
    }
    s_busy = true;
    if (!c6_start(img, len)) s_busy = false;
out:
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------ HTTP server */

static bool authorized(httpd_req_t *req)
{
    char key[64];
    if (httpd_req_get_hdr_value_str(req, "X-OTA-Key", key, sizeof(key)) == ESP_OK &&
        strcmp(key, OTA_KEY) == 0)
        return true;
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "bad or missing X-OTA-Key");
    return false;
}

static esp_err_t h_info(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_FAIL;
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_hosted_coprocessor_fwver_t cv = {0};
    esp_hosted_get_coprocessor_fwversion(&cv);
    char out[256];
    snprintf(out, sizeof(out),
             "{\"project\":\"%s\",\"version\":\"%s\",\"built\":\"%s %s\",\"slot\":\"%s\","
             "\"c6\":\"%u.%u.%u\",\"busy\":%s}\n",
             d->project_name, d->version, d->date, d->time, run ? run->label : "?",
             (unsigned)cv.major1, (unsigned)cv.minor1, (unsigned)cv.patch1, s_busy ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, out);
}

static esp_err_t h_p4(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_FAIL;
    if (s_busy) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "update already running");
    s_busy = true;

    uint8_t *buf = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    p4_writer_t w;
    esp_err_t e = buf ? p4_begin(&w, req->content_len) : ESP_ERR_NO_MEM;
    size_t left = req->content_len;
    while (e == ESP_OK && left > 0) {
        int n = httpd_req_recv(req, (char *)buf, left < CHUNK ? left : CHUNK);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { e = ESP_FAIL; break; }
        e = p4_write(&w, buf, n);
        left -= n;
    }
    if (e == ESP_OK) e = p4_finish(&w);
    else if (w.h) esp_ota_abort(w.h);
    free(buf);

    if (e != ESP_OK) {
        ESP_LOGE(TAG, "WiFi P4 update failed: %s", esp_err_to_name(e));
        overlay("Update FAILED\n%s", esp_err_to_name(e));
        char msg[64];
        snprintf(msg, sizeof(msg), "update failed: %s", esp_err_to_name(e));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, msg);
        vTaskDelay(pdMS_TO_TICKS(3000));
        overlay_hide();
        s_busy = false;
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, "OK - P4 update installed, rebooting\n");
    reboot_soon("Update installed");
    return ESP_OK;
}

static esp_err_t h_c6(httpd_req_t *req)
{
    if (!authorized(req)) return ESP_FAIL;
    if (s_busy || recon_c6flash_busy())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "update already running");
    size_t len = req->content_len;
    if (!len || len > C6_MAX_IMG)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad image size");
    s_busy = true;

    uint8_t *img = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    size_t got = 0;
    while (img && got < len) {
        int n = httpd_req_recv(req, (char *)img + got, len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) break;
        got += n;
    }
    if (!img || got != len || !c6_image_ok(img, len)) {
        heap_caps_free(img);
        s_busy = false;
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a complete ESP32-C6 image");
    }
    /* answer first: a C6 on the old factory slave needs a P4 restart to boot the new slot */
    httpd_resp_sendstr(req, "OK - C6 image received, flashing over SDIO (watch the screen)\n");
    if (!c6_start(img, len)) s_busy = false;
    return ESP_OK;
}

static void http_start(void)
{
    if (s_httpd) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = OTA_HTTP_PORT;
    cfg.ctrl_port        = OTA_HTTP_PORT + 1;
    cfg.stack_size       = 6144;
    cfg.max_open_sockets = 2;
    cfg.max_uri_handlers = 4;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    if (httpd_start(&s_httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "OTA server failed to start");
        s_httpd = NULL;
        return;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/ota",    .method = HTTP_GET,  .handler = h_info },
        { .uri = "/ota/p4", .method = HTTP_POST, .handler = h_p4 },
        { .uri = "/ota/c6", .method = HTTP_POST, .handler = h_c6 },
    };
    for (int i = 0; i < 3; i++) httpd_register_uri_handler(s_httpd, &uris[i]);
    ESP_LOGI(TAG, "OTA server listening on :%d", OTA_HTTP_PORT);
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    http_start();
}

void ota_start_services(void)
{
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL);
    if (g_sd_mounted && file_exists(C6_SD_FILE))
        xTaskCreate(c6_sd_task, "c6sd", 4096, NULL, 3, NULL);
}
