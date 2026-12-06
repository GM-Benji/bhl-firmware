#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* One event from the radio, copied out of the driver callback into evq. */
typedef struct {
    uint8_t  kind;          /* EV_WIFI or EV_BLE */
    int8_t   rssi;
    uint8_t  ch;
    uint8_t  fc0, fc1;      /* 802.11 frame control */
    uint16_t seq;
    uint16_t len;
    uint32_t ms;
    uint8_t  a1[6], a2[6], a3[6];   /* a2 = transmitter (Wi-Fi) or BLE address (MSB first) */
    int8_t   ssid_len;      /* -1 = none; Wi-Fi SSID or BLE name */
    uint8_t  ds_ch;         /* channel announced in beacon/probe resp (DS Parameter Set), 0 = unknown */
    char     ssid[33];
} ev_t;

enum { EV_WIFI = 0, EV_BLE = 1 };

extern QueueHandle_t evq;
extern volatile uint32_t evq_drops;
extern volatile uint32_t http_hits, http_pings;

uint32_t now_ms(void);

/* ble_scan.c */
void ble_scan_enable(bool on);
bool ble_scan_running(void);
void ble_scan_params(int itvl_ms, int win_ms);
void ble_scan_set_passive(bool passive);

/* imu.c (optional MPU-6050) */
void imu_init(void);
bool imu_present(void);
void imu_zero(void);
void imu_calibrate(void);
extern volatile bool imu_print;
extern volatile float imu_yaw, imu_pitch, imu_roll;

/* portal.c */
void portal_start(void);

/* imu.c: shared I2C bus on D4/D5 (NULL if init failed) */
#include "driver/i2c_master.h"
extern i2c_master_bus_handle_t xt_i2c_bus;

/* main.c helpers for duo.c */
uint8_t xt_channel(void);
bool xt_hopping(void);
bool xt_target(uint8_t *mac);                       /* copies the target, returns whether one is locked */
void xt_follow(uint8_t ch, const uint8_t *mac);     /* fixed channel (no hopping) + target, mac may be NULL */

/* duo.c: master/slave link */
enum { ROLE_NONE, ROLE_MASTER, ROLE_SLAVE };
extern volatile int duo_role;
const char *duo_role_name(void);
void duo_init(void);
void duo_frame(const ev_t *e);
void duo_poll(uint32_t t);
void duo_cmd(int argc, char **argv);
typedef struct {
    int ch, locked, pairs, best_deg, link, mirror;
    float m_med, s_med, diff, best_diff;
} duo_view_t;
extern volatile duo_view_t duo_view;

/* oled.c */
void oled_init(void);
bool oled_present(void);
void oled_set_type(bool is_sh1106);
