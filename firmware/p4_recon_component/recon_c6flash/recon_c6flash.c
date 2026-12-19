/*
 * recon_c6flash.c  —  background C6 firmware update (no adapter, over SDIO).
 * Receive/decode-only recon image. Self-gating via the safe probe.
 */
#include "recon_c6flash.h"
#include "recon_client.h"   /* caps ping to tell stock C6 from a recon C6 */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "recon.c6flash"

/* Embedded via EMBED_FILES "network_adapter.bin" in CMakeLists. */
extern const uint8_t _binary_network_adapter_bin_start[] asm("_binary_network_adapter_bin_start");
extern const uint8_t _binary_network_adapter_bin_end[]   asm("_binary_network_adapter_bin_end");

static volatile bool s_running;

void recon_c6flash_image(const uint8_t **start, size_t *len)
{
    if (start) *start = _binary_network_adapter_bin_start;
    if (len)   *len   = (size_t)(_binary_network_adapter_bin_end - _binary_network_adapter_bin_start);
}

recon_ota_result_t recon_c6flash_probe(void) { return recon_ota_probe(); }
bool recon_c6flash_busy(void) { return s_running; }

static void progress(int pct, const char *stage)
{
    ESP_LOGI(TAG, "C6 OTA %3d%% %s", pct, stage ? stage : "");
}

static void c6flash_task(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "=== C6 FIRMWARE UPDATE START (receive/decode-only recon image) ===");

    /* 1) SAFE probe — writes nothing to the running stock firmware. */
    recon_ota_result_t pr = recon_ota_probe();
    ESP_LOGW(TAG, "probe: %s", recon_ota_strerror(pr));
    if (pr != RECON_OTA_OK) {
        ESP_LOGE(TAG, "ABORT: probe not OK (%s); no write to C6.%s",
                 recon_ota_strerror(pr),
                 pr == RECON_OTA_NO_PARTITION
                     ? " Stock slave has no spare OTA slot -> USB-UART adapter required."
                     : "");
        s_running = false;
        vTaskDelete(NULL);
        return;
    }

    const uint8_t *img; size_t n;
    recon_c6flash_image(&img, &n);
    if (!n) {
        ESP_LOGE(TAG, "ABORT: embedded C6 image is empty");
        s_running = false;
        vTaskDelete(NULL);
        return;
    }

    /* 2) Write to the SPARE slot (stock kept; rollback armed on the C6). */
    ESP_LOGW(TAG, "probe OK; writing %u bytes to the C6 spare slot (stock kept)...", (unsigned)n);
    recon_ota_result_t r = recon_ota_push_mem(img, n, progress);
    if (r == RECON_OTA_OK)
        ESP_LOGW(TAG, "=== C6 OTA WRITE OK; C6 rebooting into recon image; the recon link "
                      "reconfirm cancels the rollback watchdog ===");
    else
        ESP_LOGE(TAG, "=== C6 OTA FAILED: %s; stock slot intact, C6 rolls back to stock ===",
                 recon_ota_strerror(r));

    s_running = false;
    vTaskDelete(NULL);
}

bool recon_c6flash_start_task(void)
{
    if (s_running) return false;
    s_running = true;
    if (xTaskCreate(c6flash_task, "c6flash", 6144, NULL, 5, NULL) != pdPASS) {
        s_running = false;
        return false;
    }
    return true;
}

/* ---- self-gating auto-update ------------------------------------------- *
 * Flash the C6 only if it is NOT already running our recon firmware. We tell
 * them apart by asking for recon caps: our recon slave answers, the stock
 * esp-hosted slave does not (it has no handler for our custom msg-id). So this
 * runs the update exactly once — the first boot where the C6 is still stock —
 * and skips forever after. Safe either way: recon_c6flash_start_task() runs the
 * safe probe first and only writes the spare slot. */
static void autorun_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(6000));           /* let the recon link settle */

    recon_caps_t caps;
    recon_client_get_caps();                   /* stock C6 won't answer */
    for (int i = 0; i < 30 && !recon_client_caps(&caps); i++)
        vTaskDelay(pdMS_TO_TICKS(100));        /* up to 3 s for a reply */

    if (recon_client_caps(&caps)) {
        ESP_LOGW(TAG, "C6 already runs recon firmware (caps received) — no update needed");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGW(TAG, "C6 not answering recon (stock slave) — starting auto-update");
    recon_c6flash_start_task();                /* safe probe -> flash spare slot */
    vTaskDelete(NULL);
}

void recon_c6flash_autorun_if_stock(void)
{
    xTaskCreate(autorun_task, "c6auto", 4096, NULL, 4, NULL);
}
