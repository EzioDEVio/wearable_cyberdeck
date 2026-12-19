/*
 * recon_transport.c  —  framing + command dispatch (link-agnostic core).
 */
#include "recon_transport.h"
#include "recon_engine.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/uart.h"

#define TAG "recon.tp"
#define RX_BUF 1024

static struct {
    recon_transport_config_t cfg;
    SemaphoreHandle_t        tx_lock;
    recon_sdio_write_fn      sdio_write;
    /* frame parser state */
    uint8_t  acc[RECON_HDR_LEN + RECON_MAX_PAYLOAD + 1];
    uint32_t acc_len;
} t;

/* ---- outbound framing ---------------------------------------------------- */
esp_err_t recon_transport_send(recon_msg_type_t type, uint8_t seq,
                               const void *payload, uint16_t len)
{
    if (len > RECON_MAX_PAYLOAD) return ESP_ERR_INVALID_ARG;
    uint8_t frame[RECON_HDR_LEN + RECON_MAX_PAYLOAD + 1];
    frame[0] = RECON_MAGIC_BYTE;
    frame[1] = RECON_PROTO_VER;
    frame[2] = (uint8_t)type;
    frame[3] = seq;
    frame[4] = (uint8_t)(len & 0xFF);
    frame[5] = (uint8_t)(len >> 8);
    if (len && payload) memcpy(&frame[6], payload, len);
    frame[6 + len] = recon_crc8(frame, RECON_HDR_LEN + len);
    uint32_t total = RECON_HDR_LEN + len + 1;

    xSemaphoreTake(t.tx_lock, portMAX_DELAY);
    esp_err_t rc = ESP_OK;
    if (t.cfg.backend == RECON_TP_UART) {
        int w = uart_write_bytes(t.cfg.uart_num, (const char *)frame, total);
        rc = (w == (int)total) ? ESP_OK : ESP_FAIL;
    } else if (t.sdio_write) {
        rc = (t.sdio_write(frame, total) == 0) ? ESP_OK : ESP_FAIL;
    } else {
        rc = ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(t.tx_lock);
    return rc;
}

/* engine -> wire */
void recon_transport_on_engine_event(recon_msg_type_t type, const void *data, uint16_t len)
{
    recon_transport_send(type, 0, data, len);
}

/* Called once, the first time a valid CRC-checked command arrives from the P4.
 * The app implements it (weak default does nothing) to confirm the SDIO link is
 * healthy and cancel the anti-brick OTA rollback. */
__attribute__((weak)) void recon_on_link_confirmed(void) { }

/* ---- inbound dispatch ---------------------------------------------------- */
static void dispatch(recon_msg_type_t type, uint8_t seq, const uint8_t *pl, uint16_t len)
{
    static bool link_confirmed = false;
    if (!link_confirmed) { link_confirmed = true; recon_on_link_confirmed(); }
    esp_err_t rc = ESP_OK;
    /* ACK first so the host can sequence */
    recon_ack_t ack = { .seq = seq };
    recon_transport_send(RECON_MSG_ACK, seq, &ack, sizeof(ack));

    switch (type) {
        case RECON_MSG_GET_CAPS: {
            recon_caps_t caps; recon_engine_get_caps(&caps);
            recon_transport_send(RECON_MSG_CAPS, seq, &caps, sizeof(caps));
            break;
        }
        case RECON_MSG_SET_MODE:
            if (len >= 1) rc = recon_engine_set_mode((recon_mode_t)pl[0]);
            else rc = ESP_ERR_INVALID_ARG;
            break;
        case RECON_MSG_SET_CHANNEL:
            if (len >= 1) rc = recon_engine_set_channel(pl[0]);
            break;
        case RECON_MSG_CHANNEL_HOP:
            if (len >= sizeof(recon_channel_hop_t))
                rc = recon_engine_channel_hop((const recon_channel_hop_t *)pl);
            break;
        case RECON_MSG_SNIFF:
            if (len >= sizeof(recon_sniff_t)) {
                const recon_sniff_t *s = (const recon_sniff_t *)pl;
                rc = recon_engine_sniff(s->start, s->filter);
            }
            break;
        case RECON_MSG_LIST_CLEAR:
            if (len >= 1) rc = recon_engine_list_clear((recon_list_kind_t)pl[0]);
            break;
        case RECON_MSG_BLE_SCAN:
            if (len >= 1) rc = recon_engine_ble_scan(pl[0] != 0);
            break;
        case RECON_MSG_DRONE:
            if (len >= 1) rc = recon_engine_drone(pl[0] != 0);
            break;
        case RECON_MSG_STOP:
            rc = recon_engine_stop();
            break;
        default:
            rc = ESP_ERR_NOT_SUPPORTED;
            break;
    }

    recon_end_t end = { .seq = seq, .status = (rc == ESP_OK) ? RECON_ERR_NONE :
                        (rc == ESP_ERR_INVALID_STATE ? RECON_ERR_BAD_MODE : RECON_ERR_INTERNAL) };
    recon_transport_send(RECON_MSG_END, seq, &end, sizeof(end));
}

void recon_transport_feed(const uint8_t *bytes, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        uint8_t c = bytes[i];
        /* resync on magic when at start */
        if (t.acc_len == 0) {
            if (c != RECON_MAGIC_BYTE) continue;
        }
        if (t.acc_len < sizeof(t.acc)) t.acc[t.acc_len++] = c;

        if (t.acc_len >= RECON_HDR_LEN) {
            uint16_t plen = t.acc[4] | (t.acc[5] << 8);
            if (plen > RECON_MAX_PAYLOAD) { t.acc_len = 0; continue; }
            uint32_t need = RECON_HDR_LEN + plen + 1;
            if (t.acc_len == need) {
                uint8_t crc = recon_crc8(t.acc, RECON_HDR_LEN + plen);
                if (t.acc[1] == RECON_PROTO_VER && crc == t.acc[need - 1]) {
                    dispatch((recon_msg_type_t)t.acc[2], t.acc[3], &t.acc[6], plen);
                } else {
                    ESP_LOGW(TAG, "bad frame (ver/crc)");
                }
                t.acc_len = 0;
            }
        }
    }
}

void recon_transport_set_sdio_writer(recon_sdio_write_fn fn) { t.sdio_write = fn; }

/* ---- UART backend task -------------------------------------------------- */
static void uart_rx_task(void *arg)
{
    uint8_t buf[256];
    for (;;) {
        int n = uart_read_bytes(t.cfg.uart_num, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n > 0) recon_transport_feed(buf, n);
    }
}

esp_err_t recon_transport_init(const recon_transport_config_t *cfg)
{
    memset(&t, 0, sizeof(t));
    if (cfg) t.cfg = *cfg;
    if (t.cfg.uart_baud == 0) t.cfg.uart_baud = 921600;
    t.tx_lock = xSemaphoreCreateMutex();
    if (!t.tx_lock) return ESP_ERR_NO_MEM;

    if (t.cfg.backend == RECON_TP_UART) {
        uart_config_t uc = {
            .baud_rate = t.cfg.uart_baud,
            .data_bits = UART_DATA_8_BITS,
            .parity    = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        ESP_ERROR_CHECK(uart_driver_install(t.cfg.uart_num, RX_BUF, RX_BUF, 0, NULL, 0));
        ESP_ERROR_CHECK(uart_param_config(t.cfg.uart_num, &uc));
        if (t.cfg.uart_tx_gpio >= 0 || t.cfg.uart_rx_gpio >= 0)
            ESP_ERROR_CHECK(uart_set_pin(t.cfg.uart_num,
                t.cfg.uart_tx_gpio, t.cfg.uart_rx_gpio,
                UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
        xTaskCreate(uart_rx_task, "recon_uart_rx", 4096, NULL, 6, NULL);
        ESP_LOGI(TAG, "transport: UART%d @ %d", t.cfg.uart_num, t.cfg.uart_baud);
    } else {
        ESP_LOGI(TAG, "transport: SDIO private channel (set writer + feed from slave RX)");
    }
    return ESP_OK;
}
