/*
 * recon_ble.c  —  passive BLE observer (scan) + BLE half of drone Remote ID.
 *
 * RECEIVE ONLY. Uses NimBLE in observer role: it scans (passive, so it does not
 * even send scan requests) and reports advertisers. It never advertises and
 * never connects. In drone mode, advertisements are also handed to the ODID
 * decoder.
 */
#include "recon_internal.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "host/ble_gap.h"

#define TAG "recon.ble"

static struct {
    bool            host_up;
    volatile bool   synced;
    volatile bool   scanning;
    volatile bool   want_scan;
    volatile bool   drone_mode;
    uint8_t         own_addr_type;
} b;

/* pull a device name out of the AD payload (0x08 short / 0x09 complete) */
static uint8_t ble_name(const uint8_t *adv, uint8_t len, char *out, uint8_t out_sz)
{
    int i = 0;
    while (i + 1 < len) {
        uint8_t l = adv[i]; if (!l || i + 1 + l > len) break;
        uint8_t t = adv[i + 1];
        if (t == 0x08 || t == 0x09) {
            uint8_t n = l - 1; if (n > out_sz - 1) n = out_sz - 1;
            memcpy(out, &adv[i + 2], n); out[n] = 0; return n;
        }
        i += 1 + l;
    }
    out[0] = 0; return 0;
}

static void report_dev(const ble_addr_t *addr, int8_t rssi, const uint8_t *data, uint8_t len)
{
    if (b.drone_mode) {
        /* addr->val is little-endian; keep as-is for identity */
        recon_drone_feed_ble(data, len, addr->val,
                             (addr->type == BLE_ADDR_RANDOM) ? 1 : 0, rssi, false);
        return;
    }
    recon_bledev_evt_t e; memset(&e, 0, sizeof(e));
    memcpy(e.addr, addr->val, 6);
    e.addr_type = (addr->type == BLE_ADDR_RANDOM) ? 1 : 0;
    e.rssi = rssi;
    e.name_len = ble_name(data, len, e.name, sizeof(e.name));
    recon_engine__emit(RECON_MSG_BLEDEV, &e, sizeof(e));
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
#if MYNEWT_VAL(BLE_EXT_ADV)
    case BLE_GAP_EVENT_EXT_DISC: {
        const struct ble_gap_ext_disc_desc *d = &event->ext_disc;
        /* coded PHY => BT5 long range RID */
        bool lr = (d->prim_phy == BLE_HCI_LE_PHY_CODED) || (d->sec_phy == BLE_HCI_LE_PHY_CODED);
        if (b.drone_mode)
            recon_drone_feed_ble(d->data, d->length_data, d->addr.val,
                                 (d->addr.type==BLE_ADDR_RANDOM)?1:0, d->rssi, lr);
        else
            report_dev(&d->addr, d->rssi, d->data, d->length_data);
        break;
    }
#endif
    case BLE_GAP_EVENT_DISC: {
        const struct ble_gap_disc_desc *d = &event->disc;
        report_dev(&d->addr, d->rssi, d->data, d->length_data);
        break;
    }
    default: break;
    }
    return 0;
}

static esp_err_t start_scan(void)
{
    if (b.scanning) return ESP_OK;
#if MYNEWT_VAL(BLE_EXT_ADV)
    struct ble_gap_ext_disc_params uncoded = { .itvl = 0x0060, .window = 0x0060, .passive = 1 };
    struct ble_gap_ext_disc_params coded   = { .itvl = 0x0060, .window = 0x0060, .passive = 1 };
    int rc = ble_gap_ext_disc(b.own_addr_type, 0, 0, 0, 0, 0, &uncoded, &coded, gap_event, NULL);
#else
    struct ble_gap_disc_params p = {
        .itvl = 0x0060, .window = 0x0060, .passive = 1, .filter_duplicates = 0,
    };
    int rc = ble_gap_disc(b.own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
#endif
    if (rc != 0) { recon_engine__logf("ble scan start rc=%d", rc); return ESP_FAIL; }
    b.scanning = true;
    return ESP_OK;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &b.own_addr_type);
    b.synced = true;
    if (b.want_scan) start_scan();  /* scan requested before sync completed */
}

static void host_task(void *param)
{
    nimble_port_run();            /* returns on nimble_port_stop() */
    nimble_port_freertos_deinit();
}

esp_err_t recon_ble_enter(void)
{
    if (b.host_up) return ESP_OK;
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) { recon_engine__logf("nimble init failed: %s", esp_err_to_name(e)); return e; }
    ble_hs_cfg.sync_cb = on_sync;
    nimble_port_freertos_init(host_task);
    b.host_up = true;
    recon_engine__logf("ble observer up");
    return ESP_OK;
}

esp_err_t recon_ble_exit(void)
{
    if (!b.host_up) return ESP_OK;
    if (b.scanning) { ble_gap_disc_cancel(); b.scanning = false; }
    b.drone_mode = false;
    int rc = nimble_port_stop();
    if (rc == 0) nimble_port_deinit();
    b.host_up = false; b.synced = false; b.want_scan = false;
    return ESP_OK;
}

esp_err_t recon_ble_scan(bool start, bool drone_mode)
{
    b.drone_mode = drone_mode;
    if (start) {
        if (!b.host_up) return ESP_ERR_INVALID_STATE;
        b.want_scan = true;
        if (!b.synced) return ESP_OK;   /* on_sync() will start it */
        return start_scan();
    } else {
        b.want_scan = false;
        if (b.scanning) { ble_gap_disc_cancel(); b.scanning = false; }
        return ESP_OK;
    }
}
