/*
 * recon_ota.c  —  P4 host: flash the C6 with no adapter, over the ESP-Hosted
 * SDIO link, using esp_hosted 2.11.x's coprocessor-OTA API.
 *
 * API (host/api/include/esp_hosted_ota.h, via esp_hosted.h), chunk-based:
 *   esp_hosted_slave_ota_begin()
 *   esp_hosted_slave_ota_write(uint8_t *data, uint32_t len)
 *   esp_hosted_slave_ota_end()
 *   esp_hosted_slave_ota_activate()   // reboots the C6 into the new slot
 *
 * FIRST-FLASH caveat (verified against 2.11.7): _activate() is only honoured
 * when the CURRENTLY RUNNING slave is >= 2.6. The board ships the 2.3.x factory
 * slave, so the first OTA (2.3 -> our 2.11.7 recon image) must NOT call
 * _activate(): it does begin/write/end to stage the image in the spare slot,
 * then RESTARTS THE HOST — the C6 resets with the host and boots the freshly
 * staged slot (same thing the esp_hosted example does when activate is
 * unsupported). Our C6 image is pending-verify with a rollback watchdog, so a
 * bad first boot self-heals back to the stock slave. Once the C6 runs our 2.11.7
 * image, later OTAs use _activate() normally.
 */
#include "recon_ota.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"

#define TAG "recon.ota"
#define OTA_CHUNK  1400   /* keep chunks <= the SDIO transport payload (~1.4 KB) */

/* Build the P4 app WITH esp_hosted (it is already a dependency of p4_navigator),
 * so use the real API. Define RECON_OTA_STUB=1 only to compile this component in
 * isolation without esp_hosted. */
#ifndef RECON_OTA_STUB
#define RECON_OTA_STUB 0
#endif

#if !RECON_OTA_STUB
#include "esp_hosted.h"      /* esp_hosted_slave_ota_*, esp_hosted_get_coprocessor_fwversion */
#include "esp_system.h"      /* esp_restart */
#endif

/* True if the running slave supports the activate RPC (>= 2.6). */
static bool slave_supports_activate(void)
{
#if RECON_OTA_STUB
    return false;
#else
    esp_hosted_coprocessor_fwver_t ver;
    memset(&ver, 0, sizeof(ver));
    if (esp_hosted_get_coprocessor_fwversion(&ver) != 0) {
        ESP_LOGW(TAG, "could not read C6 slave version; assuming no activate");
        return false;
    }
    ESP_LOGI(TAG, "C6 slave fw %d.%d.%d", ver.major1, ver.minor1, ver.patch1);
    return (ver.major1 > 2) || (ver.major1 == 2 && ver.minor1 >= 6);
#endif
}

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
    /* read the slave version first — also confirms the SDIO RPC link is alive */
    esp_hosted_coprocessor_fwver_t ver; memset(&ver, 0, sizeof(ver));
    if (esp_hosted_get_coprocessor_fwversion(&ver) != 0) {
        ESP_LOGW(TAG, "probe: cannot reach C6 over SDIO");
        return RECON_OTA_NO_LINK;
    }
    ESP_LOGI(TAG, "probe: C6 slave fw %d.%d.%d", ver.major1, ver.minor1, ver.patch1);
    /* begin targets the SPARE slot only; if the stock build has no OTA slot this
     * fails immediately and nothing on the running stock firmware is touched. */
    if (esp_hosted_slave_ota_begin() != ESP_OK) {
        ESP_LOGW(TAG, "probe: ota_begin failed -> no spare OTA slot (need adapter)");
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
    if (esp_hosted_slave_ota_begin() != ESP_OK) return RECON_OTA_NO_PARTITION;

    uint8_t buf[OTA_CHUNK];
    size_t total = mem_len, done = 0;
    if (fp) { fseek(fp, 0, SEEK_END); total = ftell(fp); fseek(fp, 0, SEEK_SET); }
    if (total == 0) { esp_hosted_slave_ota_end(); return RECON_OTA_IMG_ERROR; }

    while (done < total) {
        size_t n;
        if (fp) n = fread(buf, 1, sizeof(buf), fp);
        else   { n = (total - done) < sizeof(buf) ? (total - done) : sizeof(buf); memcpy(buf, mem + done, n); }
        if (n == 0) break;
        uint8_t *chunk = fp ? buf : (uint8_t *)(mem + done);
        if (esp_hosted_slave_ota_write(chunk, (uint32_t)n) != ESP_OK) {
            esp_hosted_slave_ota_end();
            return RECON_OTA_WRITE_FAIL;
        }
        done += n;
        if (cb) cb((int)(done * 90 / total), "write");
    }
    if (cb) cb(95, "end");
    if (esp_hosted_slave_ota_end() != ESP_OK) return RECON_OTA_WRITE_FAIL;

    if (slave_supports_activate()) {
        if (cb) cb(98, "activate");
        if (esp_hosted_slave_ota_activate() != ESP_OK) return RECON_OTA_WRITE_FAIL;
        if (cb) cb(100, "reboot");
        ESP_LOGW(TAG, "C6 OTA activated; it reboots into the new image. Re-open the "
                      "recon link to confirm (that cancels its rollback).");
        return RECON_OTA_OK;
    }

    /* factory 2.3.x slave: no activate RPC. The image is staged in the spare
     * slot; restart the host so the C6 resets with us and boots it. */
    if (cb) cb(100, "host-restart");
    ESP_LOGW(TAG, "C6 slave < 2.6: image staged, restarting the P4 so the C6 boots "
                  "the new slot. If the recon link doesn't come up after reboot, the "
                  "C6 rolled back to stock (safe) and a USB-UART adapter is the fallback.");
    vTaskDelay(pdMS_TO_TICKS(400));   /* let logs flush */
    esp_restart();
    return RECON_OTA_OK;   /* not reached */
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
