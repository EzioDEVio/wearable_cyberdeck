/* Battery voltage on GPIO53 (68k/100k divider) */
#include <math.h>
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "app_config.h"
#include "power.h"

static const char *TAG = "power";
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_chan;
static bool s_ok;
static float s_filtered = -1;

void power_init(void)
{
    adc_unit_t unit;
    if (adc_oneshot_io_to_channel(BATT_ADC_GPIO, &unit, &s_chan) != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d is not an ADC pin", BATT_ADC_GPIO);
        return;
    }
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = unit};
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK) {
        return;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(s_adc, s_chan, &ccfg);
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cc = {.unit_id = unit, .chan = s_chan, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) {
        s_cali = NULL;
    }
#endif
    s_ok = true;
}

float power_battery_volts(void)
{
    if (!s_ok) {
        return 0;
    }
    int raw = 0, mv = 0;
    if (adc_oneshot_read(s_adc, s_chan, &raw) != ESP_OK) {
        return s_filtered > 0 ? s_filtered : 0;
    }
    if (s_cali) {
        adc_cali_raw_to_voltage(s_cali, raw, &mv);
    } else {
        mv = raw * 3100 / 4095;
    }
    float v = mv / 1000.0f * BATT_DIVIDER;
    s_filtered = s_filtered < 0 ? v : s_filtered * 0.8f + v * 0.2f;
    return s_filtered;
}

int power_battery_percent(float v)
{
    /* single-cell LiPo, resting voltage curve */
    static const float tbl[][2] = {
        {4.20f, 100}, {4.10f, 90}, {4.00f, 80}, {3.92f, 70}, {3.85f, 60}, {3.80f, 50},
        {3.75f, 40}, {3.71f, 30}, {3.67f, 20}, {3.61f, 10}, {3.50f, 5}, {3.30f, 0}
    };
    if (v < 2.5f) {
        return -1;      /* no battery / USB only */
    }
    if (v >= tbl[0][0]) {
        return 100;
    }
    for (int i = 1; i < 12; i++) {
        if (v >= tbl[i][0]) {
            float f = (v - tbl[i][0]) / (tbl[i - 1][0] - tbl[i][0]);
            return (int)lroundf(tbl[i][1] + f * (tbl[i - 1][1] - tbl[i][1]));
        }
    }
    return 0;
}
