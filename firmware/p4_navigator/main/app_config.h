/*
 * Cyberdeck P4 Navigator - pin map and constants
 * Board: Guition JC4880P443C_I_W (ESP32-P4 + ESP32-C6), 4.3" 480x800 MIPI-DSI
 */
#pragma once
#include "driver/gpio.h"
#include "driver/uart.h"

#define FW_VERSION              "1.1.0"

/* ---- ATGM336H GPS + BDS (2x13 header) ----------------------------------
 *  GPS TX  -> GPIO32 (header pin 19, P4 RX)
 *  GPS RX  <- GPIO33 (header pin 8,  P4 TX)
 *  GPS VCC -> 3V3    (header pin 1)    GPS GND -> GND (header pin 5)
 *  GPS PPS -> GPIO28 (header pin 21, optional, not required)                              */
#define GPS_UART_NUM            UART_NUM_2
#define GPS_RX_PIN              GPIO_NUM_32
#define GPS_TX_PIN              GPIO_NUM_33
#define GPS_PPS_PIN             GPIO_NUM_28

/* ---- XIAO ESP32S3 + Wio-SX1262 running Meshtastic (2x13 header) --------
 *  NOTE: the MX1.25 "UART" connector (GPIO26/27) is shared with the on-board
 *  MAX485 receiver, which actively drives RX1 - so it is NOT used here.
 *  XIAO D6 (GPIO43, TX) -> GPIO31 (header pin 10, P4 RX)
 *  XIAO D7 (GPIO44, RX) <- GPIO30 (header pin 12, P4 TX)
 *  XIAO 5V <- header pin 2 (5V), XIAO GND <- header pin 6 (GND)
 *  Meshtastic serial module: enabled, mode PROTO, 115200, rxd=44, txd=43.  */
#define MESH_UART_NUM           UART_NUM_1
#define MESH_TX_PIN             GPIO_NUM_30
#define MESH_RX_PIN             GPIO_NUM_31
#define MESH_BAUD               115200

/* ---- On-board battery sense (68k / 100k divider on GPIO53) ------------- */
#define BATT_ADC_GPIO           53
#define BATT_DIVIDER            (168.0f / 100.0f)

/* ---- SD card layout ---------------------------------------------------- */
#define SD_ROOT                 "/sdcard"
#define MUSIC_DIR               SD_ROOT "/music"
#define IMAGES_DIR              SD_ROOT "/images"
#define IMAGES_LV_PREFIX        "S:/images/"

/* ---- Screen (landscape after software rotation) ------------------------ */
#define SCR_W                   800
#define SCR_H                   480
#define STATUSBAR_H             40
#define TABBAR_W                96
