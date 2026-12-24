#pragma once
#include <stdint.h>
#include <stdbool.h>

#define NET_MAX_AP 24

typedef struct {
    char    ssid[33];
    int8_t  rssi;
    uint8_t channel;
    bool    secure;
} net_ap_t;

typedef enum { NET_OFF, NET_IDLE, NET_CONNECTING, NET_CONNECTED, NET_FAILED } net_state_t;

typedef struct {
    bool        ready;          /* C6 link initialised */
    net_state_t state;
    char        ssid[33];
    char        ip[16];
    int8_t      rssi;
    bool        scanning;
    uint32_t    scan_rev;
    bool        time_synced;
} net_status_t;

void net_init(void);                    /* starts WiFi task (non-blocking) */
void net_get_status(net_status_t *out);
int  net_get_scan(net_ap_t *out, int max);
void net_scan(void);
void net_connect(const char *ssid, const char *pass);  /* also saves to settings */
void net_disconnect(bool forget);
void net_set_enabled(bool on);
