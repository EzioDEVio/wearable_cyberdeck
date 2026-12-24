/* BLE HID keyboard + mouse for the cyberdeck's Raspberry Pi.
 * The P4 runs the NimBLE host; the radio is the on-board ESP32-C6 (esp_hosted HCI). */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum { BLEK_OFF, BLEK_STARTING, BLEK_ADVERTISING, BLEK_CONNECTED, BLEK_ERROR } blek_state_t;

/* HID modifier bits */
#define KMOD_CTRL  0x01
#define KMOD_SHIFT 0x02
#define KMOD_ALT   0x04
#define KMOD_GUI   0x08

void         ble_kbd_init(void);          /* call after the C6 link is up */
blek_state_t ble_kbd_state(void);
const char  *ble_kbd_peer(void);          /* "" when not connected */
void         ble_kbd_pair_mode(void);     /* restart advertising */
void         ble_kbd_forget_all(void);    /* delete bonds */

/* Send one key tap: modifiers + HID usage code (press then release) */
void ble_kbd_tap(uint8_t mods, uint8_t usage);
/* Type an ASCII character (handles shift) */
void ble_kbd_type_char(char c);
/* ASCII -> HID usage, returns false if unsupported */
bool ble_kbd_ascii(char c, uint8_t *usage, bool *shift);
/* Relative mouse movement / buttons (bit0 left, bit1 right, bit2 middle) */
void ble_kbd_mouse(int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons);
