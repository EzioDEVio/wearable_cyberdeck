/*
 * flock_sig.h  —  header-only PASSIVE signature matcher for Flock Safety
 * Automated License Plate Reader (ALPR) cameras and related gear.
 *
 * This only RECOGNISES radio frames the hardware already receives (Wi-Fi frames
 * sniffed by the C6, BLE adverts scanned by the P4). It never transmits, probes,
 * connects to, or interferes with anything — it is a detect-and-alert aid, the
 * same class as the "Flock You" / DeFlock community tools.
 *
 * Signatures are drawn from the open-source community sets, chiefly
 * colonelpanichacks/flock-you and forks (0xXyc/JakeSwiz wifi-recon,
 * thehappydinoa/flockdar, deflock.org). OUI lists are COMMUNITY-MAINTAINED and
 * change as Flock rotates hardware, so matches are reported with a confidence
 * level rather than as certainties, and the caller shows that to the user.
 */
#ifndef FLOCK_SIG_H
#define FLOCK_SIG_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FLOCK_NONE = 0,
    FLOCK_LOW  = 1,   /* generic/weak indicator (e.g. DfuTarg, numeric name) */
    FLOCK_MED  = 2,   /* community OUI / vendor match */
    FLOCK_HIGH = 3,   /* Flock-registered OUI or an unambiguous name/SSID */
} flock_conf_t;

/* Flock's own IEEE MA-L registered OUI (highest confidence). */
#define FLOCK_OUI_REGISTERED { 0xb4, 0x1e, 0x52 }

/* BLE manufacturer company id seen in Flock accessory adverts (XUNTONG). */
#define FLOCK_BLE_COMPANY_ID 0x09C8

/* Community + firmware-extracted OUIs (first 3 MAC bytes). Any frame whose
 * transmitter/BSSID/station MAC starts with one of these is a candidate.
 * b4:1e:52 is Flock's own assignment (treated as HIGH below); the rest are
 * vendor/community-sourced and treated as MED. */
static const uint8_t FLOCK_OUIS[][3] = {
    {0xb4,0x1e,0x52}, /* Flock Safety (IEEE MA-L) */
    {0x00,0x03,0x7f}, /* Qualcomm Atheros QCA9377 default radio MAC */
    {0x70,0xc9,0x4e},{0x3c,0x91,0x80},{0xd8,0xf3,0xbc},{0x80,0x30,0x49},{0xb8,0x35,0x32},
    {0x14,0x5a,0xfc},{0x74,0x4c,0xa1},{0x08,0x3a,0x88},{0x9c,0x2f,0x9d},{0xc0,0x35,0x32},
    {0x94,0x08,0x53},{0xe4,0xaa,0xea},{0xf4,0x6a,0xdd},{0xe0,0x0a,0xf6},{0x24,0xb2,0xb9},
    {0x00,0xf4,0x8d},{0xd0,0x39,0x57},{0xe8,0xd0,0xfc},{0xe0,0x4f,0x43},{0xb8,0x1e,0xa4},
    {0x70,0x08,0x94},{0x58,0x8e,0x81},{0xec,0x1b,0xbd},{0x3c,0x71,0xbf},{0x58,0x00,0xe3},
    {0x90,0x35,0xea},{0x5c,0x93,0xa2},{0x64,0x6e,0x69},{0x48,0x27,0xea},{0xa4,0xcf,0x12},
    {0x14,0xb5,0xcd},{0x82,0x6b,0xf2},
};
#define FLOCK_OUI_COUNT ((int)(sizeof(FLOCK_OUIS)/sizeof(FLOCK_OUIS[0])))

static inline int flock_oui_index(const uint8_t mac[6])
{
    for (int i=0;i<FLOCK_OUI_COUNT;i++)
        if (mac[0]==FLOCK_OUIS[i][0] && mac[1]==FLOCK_OUIS[i][1] && mac[2]==FLOCK_OUIS[i][2])
            return i;
    return -1;
}

static inline int flock_oui_is_registered(const uint8_t mac[6])
{
    return mac[0]==0xb4 && mac[1]==0x1e && mac[2]==0x52;
}

static inline int flock_ci_contains(const char *s, int len, const char *needle)
{
    int nl=(int)strlen(needle);
    if (len < nl) return 0;
    for (int i=0;i+nl<=len;i++){
        int k=0;
        for (;k<nl;k++){ if (tolower((unsigned char)s[i+k])!=tolower((unsigned char)needle[k])) break; }
        if (k==nl) return 1;
    }
    return 0;
}

/* Match a Wi-Fi record (AP beacon, probe request, or any frame). Pass the
 * transmitter/BSSID/station MAC and the SSID (len 0 if none). Writes a short
 * human reason into `reason` when a hit. */
static inline flock_conf_t flock_wifi_match(const uint8_t mac[6], const char *ssid, int ssid_len,
                                            char *reason, size_t rsz)
{
    /* SSID: "Flock-XXXXXX" / "Flock" SoftAP is unambiguous. */
    if (ssid && ssid_len>0 && flock_ci_contains(ssid, ssid_len, "flock")){
        if (reason) snprintf(reason, rsz, "SSID \"%.*s\"", ssid_len>20?20:ssid_len, ssid);
        return FLOCK_HIGH;
    }
    if (flock_oui_is_registered(mac)){
        if (reason) snprintf(reason, rsz, "Flock OUI %02x:%02x:%02x", mac[0],mac[1],mac[2]);
        return FLOCK_HIGH;
    }
    if (flock_oui_index(mac) >= 0){
        if (reason) snprintf(reason, rsz, "known OUI %02x:%02x:%02x", mac[0],mac[1],mac[2]);
        return FLOCK_MED;
    }
    return FLOCK_NONE;
}

/* Match a BLE advert. Pass the device address and advertised name (len 0 if
 * none). Optionally pass the manufacturer company id (0 if unknown). */
static inline flock_conf_t flock_ble_match(const uint8_t addr[6], const char *name, int name_len,
                                           uint16_t company_id, char *reason, size_t rsz)
{
    if (name && name_len>0){
        if (flock_ci_contains(name, name_len, "penguin-")){
            if (reason) snprintf(reason, rsz, "BLE name Penguin-*");
            return FLOCK_HIGH;
        }
        if (flock_ci_contains(name, name_len, "fs ext battery")){
            if (reason) snprintf(reason, rsz, "BLE \"FS Ext Battery\"");
            return FLOCK_HIGH;
        }
        if (flock_ci_contains(name, name_len, "dfutarg")){
            if (reason) snprintf(reason, rsz, "BLE DfuTarg (DFU)");
            return FLOCK_LOW;
        }
        /* bare all-digit name (>=8 chars) — a weak Flock accessory indicator */
        int digits=1; for (int i=0;i<name_len;i++) if(!isdigit((unsigned char)name[i])){digits=0;break;}
        if (digits && name_len>=8){
            if (reason) snprintf(reason, rsz, "BLE numeric name (weak)");
            return FLOCK_LOW;
        }
    }
    if (company_id==FLOCK_BLE_COMPANY_ID){
        if (reason) snprintf(reason, rsz, "BLE mfr 0x%04X", company_id);
        return FLOCK_MED;
    }
    if (flock_oui_is_registered(addr)){
        if (reason) snprintf(reason, rsz, "Flock OUI %02x:%02x:%02x", addr[0],addr[1],addr[2]);
        return FLOCK_HIGH;
    }
    if (flock_oui_index(addr) >= 0){
        if (reason) snprintf(reason, rsz, "known OUI %02x:%02x:%02x", addr[0],addr[1],addr[2]);
        return FLOCK_MED;
    }
    return FLOCK_NONE;
}

static inline const char *flock_conf_str(flock_conf_t c)
{
    switch(c){ case FLOCK_HIGH:return "HIGH"; case FLOCK_MED:return "MED";
               case FLOCK_LOW:return "LOW"; default:return "-"; }
}

#ifdef __cplusplus
}
#endif
#endif /* FLOCK_SIG_H */
