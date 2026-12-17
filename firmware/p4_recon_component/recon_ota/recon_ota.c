/*
 * recon_ota.c  —  P4 host side of the no-adapter C6 flash (ESP-Hosted slave OTA).
 */
#include "recon_ota.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"

#define TAG "recon.ota"
#define OTA_CHUNK  1024

/* --- bind to the esp_hosted host OTA API --------------------------------- *
 * Names follow the ESP-Hosted "coprocessor_ota/mcu_host" example. Build the P4
 * app WITH esp_hosted and -DRECON_OTA_STUB=0 to use the real API. The stub lets
 * this component compile before that integration is done. */
#ifndef RECON_OTA_STUB
#define RECON_OTA_STUB 1
#endif

#if RECON_OTA_STUB
static int esp_hosted_slave_ota_begin(void)                         { ESP_LOGW(TAG,"stub ota_begin");  return -1; }
static int esp_hosted_slave_ota_write(const uint8_t *d, size_t n)    { (void)d;(void)n; return -1; }
static int esp_hosted_slave_ota_end(void)                           { return -1; }
static int esp_hosted_slave_ota_activate(void)                      { return -1; }
#else
/* provided by the esp_hosted component (confirm signatures for your version) */
extern int esp_hosted_slave_ota_begin(void);
extern int esp_hosted_slave_ota_write(const uint8_t *data, size_t len);
extern int esp_hosted_slave_ota_end(void);
extern int esp_hosted_slave_ota_activate(void);
#endif

const char *recon_ota_strerror(recon_ota_result_t r)
{
    switch (r){
        case RECON_OTA_OK:           return "ok";
        case RECON_OTA_NO_LINK:      return "no SDIO link to C6";
        case RECON_OTA_NO_PARTITION: return "stock slave has no spare OTA slot (needs USB-UART adapter)";
        case RECON_OTA_IMG_ERROR:    return "image missing/invalid";
        case RECON_OTA_WRITE_FAIL:   return "write failed";
        case RECON_OTA_NOT_WIRED:    return "esp_hosted OTA API not compiled in (RECON_OTA_STUB=1)";
        default:                     return "?";
    }
}

recon_ota_result_t recon_ota_probe(void)
{
#if RECON_OTA_STUB
    ESP_LOGW(TAG, "probe: OTA API not wired (RECON_OTA_STUB=1)");
    return RECON_OTA_NOT_WIRED;
#else
    /* begin targets the SPARE slot only; if the stock build has no OTA slot this
     * fails immediately and nothing on the running stock firmware is touched. */
    int rc = esp_hosted_slave_ota_begin();
    if (rc != 0) {
        ESP_LOGW(TAG, "probe: ota_begin rc=%d -> no spare OTA slot (need adapter)", rc);
        return RECON_OTA_NO_PARTITION;
    }
    esp_hosted_slave_ota_end();   /* abort without writing a real image */
    ESP_LOGI(TAG, "probe: spare OTA slot present -> no-adapter flashing OK");
    return RECON_OTA_OK;
#endif
}

static recon_ota_result_t push_stream(FILE *fp, const uint8_t *mem, size_t mem_len,
                                      recon_ota_progress_cb cb)
{
#if RECON_OTA_STUB
    (void)fp;(void)mem;(void)mem_len;(void)cb;
    return RECON_OTA_NOT_WIRED;
#else
    if (cb) cb(0, "begin");
    if (esp_hosted_slave_ota_begin() != 0) return RECON_OTA_NO_PARTITION;

    uint8_t buf[OTA_CHUNK];
    size_t total = mem_len, done = 0;
    if (fp) { fseek(fp, 0, SEEK_END); total = ftell(fp); fseek(fp, 0, SEEK_SET); }
    if (total == 0) { esp_hosted_slave_ota_end(); return RECON_OTA_IMG_ERROR; }

    while (done < total) {
        size_t n;
        if (fp) n = fread(buf, 1, sizeof(buf), fp);
        else   { n = (total - done) < sizeof(buf) ? (total - done) : sizeof(buf); memcpy(buf, mem + done, n); }
        if (n == 0) break;
        if (esp_hosted_slave_ota_write(fp ? buf : (mem + done), n) != 0) {
            esp_hosted_slave_ota_end();
            return RECON_OTA_WRITE_FAIL;
        }
        done += n;
        if (cb) cb((int)(done * 90 / total), "write");
    }
    if (cb) cb(95, "end");
    if (esp_hosted_slave_ota_end() != 0) return RECON_OTA_WRITE_FAIL;

    if (cb) cb(98, "activate");
    if (esp_hosted_slave_ota_activate() != 0) return RECON_OTA_WRITE_FAIL;
    if (cb) cb(100, "reboot");
    ESP_LOGW(TAG, "C6 OTA activated; it will reboot into the new image. "
                  "Re-open the recon link to confirm (that cancels its rollback).");
    return RECON_OTA_OK;
#endif
}

recon_ota_result_t recon_ota_push_file(const char *path, recon_ota_progress_cb cb)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { ESP_LOGE(TAG, "cannot open %s", path); return RECON_OTA_IMG_ERROR; }
    recon_ota_result_t r = push_stream(fp, NULL, 0, cb);
    fclose(fp);
    return r;
}

recon_ota_result_t recon_ota_push_mem(const uint8_t *img, size_t len, recon_ota_progress_cb cb)
{
    if (!img || !len) return RECON_OTA_IMG_ERROR;
    return push_stream(NULL, img, len, cb);
}
