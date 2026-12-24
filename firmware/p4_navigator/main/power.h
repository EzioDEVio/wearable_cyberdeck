#pragma once
void  power_init(void);
float power_battery_volts(void);
/* -1 when no battery is detected */
int   power_battery_percent(float volts);
