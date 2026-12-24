/*
 * BLE HID (HOGP) keyboard + mouse using NimBLE on the P4 and the C6 radio via esp_hosted.
 * Pairing is "Just Works" with bonding, so the Pi pairs without a PIN.
 */
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_hidd.h"
#include "esp_hid_common.h"
#include "esp_hosted.h"
#include "services/gap/ble_svc_gap.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/util/util.h"
#include "store/config/ble_store_config.h"
#include "ble_kbd.h"

static const char *TAG = "blekbd";

#define RID_KBD   1
#define RID_MOUSE 2
#define DEV_NAME  "Cyberdeck Keys"

static const uint8_t s_report_map[] = {
    /* Keyboard */
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, RID_KBD,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
    0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xC0,
    /* Mouse */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, RID_MOUSE, 0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xC0, 0xC0,
};

static esp_hid_raw_report_map_t s_maps[] = {{.data = s_report_map, .len = sizeof(s_report_map)}};
static esp_hid_device_config_t s_cfg = {
    .vendor_id = 0x16C0, .product_id = 0x05DF, .version = 0x0100,
    .device_name = DEV_NAME, .manufacturer_name = "Cyberdeck", .serial_number = "P4-0001",
    .report_maps = s_maps, .report_maps_len = 1,
};

static esp_hidd_dev_t *s_dev;
static volatile blek_state_t s_state = BLEK_OFF;
static char s_peer[24];
static struct ble_hs_adv_fields s_fields;
static QueueHandle_t s_txq;

typedef struct {
    uint8_t kind;          /* 0 key tap, 1 mouse */
    uint8_t a, b, c, d;
} tx_item_t;

void ble_store_config_init(void);

static int gap_event(struct ble_gap_event *ev, void *arg);

static void adv_start(void)
{
    struct ble_gap_adv_params p = {0};
    ble_gap_adv_stop();
    if (ble_gap_adv_set_fields(&s_fields) != 0) {
        s_state = BLEK_ERROR;
        return;
    }
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(30);
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(50);
    int rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        s_state = BLEK_ADVERTISING;
    } else {
        ESP_LOGE(TAG, "adv start rc=%d", rc);
        s_state = BLEK_ERROR;
    }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_state = BLEK_CONNECTED;
            if (ble_gap_conn_find(ev->connect.conn_handle, &d) == 0) {
                const uint8_t *a = d.peer_id_addr.val;
                snprintf(s_peer, sizeof(s_peer), "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
            }
            ble_gap_security_initiate(ev->connect.conn_handle);
        } else {
            adv_start();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnect reason=%d", ev->disconnect.reason);
        s_peer[0] = 0;
        adv_start();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_state != BLEK_CONNECTED) {
            adv_start();
        }
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        struct ble_sm_io io = {0};
        io.action = ev->passkey.params.action;
        if (io.action == BLE_SM_IOACT_NUMCMP) {
            io.numcmp_accept = 1;
        } else {
            io.passkey = 123456;
        }
        ble_sm_inject_io(ev->passkey.conn_handle, &io);
        return 0;
    }
    default:
        return 0;
    }
}

static void hidd_cb(void *args, esp_event_base_t base, int32_t id, void *data)
{
    switch ((esp_hidd_event_t)id) {
    case ESP_HIDD_START_EVENT:
        ESP_LOGI(TAG, "HID started, advertising as \"%s\"", DEV_NAME);
        adv_start();
        break;
    case ESP_HIDD_CONNECT_EVENT:
        s_state = BLEK_CONNECTED;
        break;
    case ESP_HIDD_DISCONNECT_EVENT:
        s_peer[0] = 0;
        adv_start();
        break;
    default:
        break;
    }
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ESP_LOGI(TAG, "NimBLE host synced with C6 controller");
}

static void init_task(void *arg)
{
    s_state = BLEK_STARTING;
    /* the BT controller lives on the C6; older slave firmware has it always on */
    esp_err_t e1 = esp_hosted_bt_controller_init();
    esp_err_t e2 = esp_hosted_bt_controller_enable();
    ESP_LOGI(TAG, "hosted bt controller init=%s enable=%s", esp_err_to_name(e1), esp_err_to_name(e2));

    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed");
        s_state = BLEK_ERROR;
        vTaskDelete(NULL);
        return;
    }

    memset(&s_fields, 0, sizeof(s_fields));
    static ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
    s_fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    s_fields.appearance = ESP_HID_APPEARANCE_KEYBOARD;
    s_fields.appearance_is_present = 1;
    s_fields.name = (uint8_t *)DEV_NAME;
    s_fields.name_len = strlen(DEV_NAME);
    s_fields.name_is_complete = 1;
    s_fields.uuids16 = &hid_uuid;
    s_fields.num_uuids16 = 1;
    s_fields.uuids16_is_complete = 1;

    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ID | BLE_SM_PAIR_KEY_DIST_ENC;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ID | BLE_SM_PAIR_KEY_DIST_ENC;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_svc_gap_device_name_set(DEV_NAME);
    ble_svc_gap_device_appearance_set(ESP_HID_APPEARANCE_KEYBOARD);

    if (esp_hidd_dev_init(&s_cfg, ESP_HID_TRANSPORT_BLE, hidd_cb, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "esp_hidd_dev_init failed");
        s_state = BLEK_ERROR;
        vTaskDelete(NULL);
        return;
    }
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    vTaskDelete(NULL);
}

static void send_kbd(uint8_t mods, uint8_t usage);

/* sends HID reports off the UI thread so typing never stalls the screen */
static void tx_task(void *arg)
{
    tx_item_t it;
    while (1) {
        if (xQueueReceive(s_txq, &it, portMAX_DELAY) != pdTRUE || s_state != BLEK_CONNECTED || !s_dev) {
            continue;
        }
        if (it.kind == 0) {
            send_kbd(it.a, it.b);
            vTaskDelay(pdMS_TO_TICKS(8));
            send_kbd(0, 0);
            vTaskDelay(pdMS_TO_TICKS(4));
        } else {
            uint8_t r[4] = {it.a, it.b, it.c, it.d};
            esp_hidd_dev_input_set(s_dev, 0, RID_MOUSE, r, sizeof(r));
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

void ble_kbd_init(void)
{
    if (s_state != BLEK_OFF) {
        return;
    }
    s_txq = xQueueCreate(64, sizeof(tx_item_t));
    ESP_LOGI(TAG, "starting (internal RAM free %u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    if (xTaskCreate(tx_task, "blekbd_tx", 4096, NULL, 6, NULL) != pdPASS ||
            xTaskCreate(init_task, "blekbd_init", 6144, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "task create failed - out of memory");
        s_state = BLEK_ERROR;
    }
}

blek_state_t ble_kbd_state(void)
{
    return s_state;
}

const char *ble_kbd_peer(void)
{
    return s_peer;
}

void ble_kbd_pair_mode(void)
{
    if (s_state == BLEK_ADVERTISING || s_state == BLEK_ERROR) {
        adv_start();
    }
}

void ble_kbd_forget_all(void)
{
    ble_store_clear();
}

static void send_kbd(uint8_t mods, uint8_t usage)
{
    uint8_t r[8] = {mods, 0, usage, 0, 0, 0, 0, 0};
    esp_hidd_dev_input_set(s_dev, 0, RID_KBD, r, sizeof(r));
}

void ble_kbd_tap(uint8_t mods, uint8_t usage)
{
    if (s_state != BLEK_CONNECTED || !s_dev || !s_txq) {
        return;
    }
    tx_item_t it = {.kind = 0, .a = mods, .b = usage};
    xQueueSend(s_txq, &it, 0);
}

/* ASCII -> HID usage (+shift) */
bool ble_kbd_ascii(char c, uint8_t *usage, bool *shift)
{
    static const char sh_num[] = ")!@#$%^&*(";
    *shift = false;
    if (c >= 'a' && c <= 'z') {
        *usage = 0x04 + (c - 'a');
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        *usage = 0x04 + (c - 'A');
        *shift = true;
        return true;
    }
    if (c >= '1' && c <= '9') {
        *usage = 0x1E + (c - '1');
        return true;
    }
    if (c == '0') {
        *usage = 0x27;
        return true;
    }
    const char *p = strchr(sh_num, c);
    if (p && c) {
        int d = (int)(p - sh_num);
        *usage = d == 0 ? 0x27 : 0x1E + d - 1;
        *shift = true;
        return true;
    }
    static const struct {
        char c;
        uint8_t u;
        bool s;
    } t[] = {
        {' ', 0x2C, 0}, {'\n', 0x28, 0}, {'\t', 0x2B, 0}, {'-', 0x2D, 0}, {'_', 0x2D, 1}, {'=', 0x2E, 0}, {'+', 0x2E, 1},
        {'[', 0x2F, 0}, {'{', 0x2F, 1}, {']', 0x30, 0}, {'}', 0x30, 1}, {'\\', 0x31, 0}, {'|', 0x31, 1},
        {';', 0x33, 0}, {':', 0x33, 1}, {'\'', 0x34, 0}, {'"', 0x34, 1}, {'`', 0x35, 0}, {'~', 0x35, 1},
        {',', 0x36, 0}, {'<', 0x36, 1}, {'.', 0x37, 0}, {'>', 0x37, 1}, {'/', 0x38, 0}, {'?', 0x38, 1},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (t[i].c == c) {
            *usage = t[i].u;
            *shift = t[i].s;
            return true;
        }
    }
    return false;
}

void ble_kbd_type_char(char c)
{
    uint8_t u;
    bool sh;
    if (ble_kbd_ascii(c, &u, &sh)) {
        ble_kbd_tap(sh ? KMOD_SHIFT : 0, u);
    }
}

void ble_kbd_mouse(int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons)
{
    if (s_state != BLEK_CONNECTED || !s_dev) {
        return;
    }
    tx_item_t it = {.kind = 1, .a = buttons, .b = (uint8_t)dx, .c = (uint8_t)dy, .d = (uint8_t)wheel};
    xQueueSend(s_txq, &it, 0);
}
