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

/* main.c helpers for duo.c (called from the processing task) */
uint8_t xt_channel(void);
bool xt_hopping(void);
bool xt_target(uint8_t *mac);                       /* copies the hotspot target, returns whether one is locked */
uint8_t xt_target_ch(void);                         /* the hotspot's channel (0 = not found yet) */
void xt_set_channel(uint8_t ch);                    /* fixed channel, no hopping */
void xt_set_ble_only(bool on);                      /* BLE 100 % + Wi-Fi off, or Wi-Fi sniff + BLE 10 % */
const char *xt_ble_name(void);
void xt_follow(uint8_t ch, const uint8_t *mac);
bool xt_ignored(const uint8_t *mac);                /* ignore list (NVS), also used by the scanner */
bool xt_ignore_add(const uint8_t *mac);             /* false if already there or the list is full */
void xt_ignore_save(void);

/* duo.c: master/slave link */
enum { ROLE_NONE, ROLE_MASTER, ROLE_SLAVE };
enum { MODE_NORMAL = 0, MODE_BLE = 1 };
#define NBIN 36                                     /* 10-degree direction bins */
#define DUO_MAXPTS 40
extern volatile int duo_role;
const char *duo_role_name(void);
void duo_init(void);
void duo_wifi(const ev_t *e);                       /* every Wi-Fi frame */
void duo_ble(const ev_t *e, const char *name);      /* every BLE advert (name from the cache) */
void duo_poll(uint32_t t);
void duo_cmd(int argc, char **argv);
void duo_button(void);
void duo_learn(void);
void duo_calibrate(void);                           /* 8 s sky calibration */                               /* put every device seen now on the ignore list */
int duo_mode(void);
typedef struct { int16_t bearing; int8_t rssi; uint8_t kind; } duo_pt_t;
typedef struct {
    int mode, link, mirror, ch, n_wifi, n_ble, ble_recent, has_tgt, tgt_kind, best_deg, npts;
    char tgt_name[17];
    float diff, m, s, best_diff;
    int learned, learn_ago_ms;
    int cal_state, cal_n, cal_left_ms, cal_ago_ms;  /* cal_state 0 never, 1 running, 2 ok, 3 failed */
    float thr, thr_wifi, thr_ble, offset;                   /* beep threshold for the current target (dB above the sky reference), Wi-Fi one, reference */
    uint32_t d_age, tgt_id;                         /* ms since the target's last diff; changes when the target does */                      /* last `learn`: devices added, ms ago (-1 = never) */
    uint32_t m_age;                                 /* ms since the master last heard the target */
    float prof[NBIN];                               /* target: mean diff per direction bin, NAN = no data */
    duo_pt_t pts[DUO_MAXPTS];                       /* other devices with a known direction */
} duo_view_t;
void duo_get_view(duo_view_t *v);

/* button.c */
void button_init(void);

/* fx.c: LED bar + buzzer on the master */
void fx_init(void);
void fx_cmd(int argc, char **argv);
bool fx_quiet(void);
void fx_set_quiet(bool q);                          /* saved in flash */
void fx_chirp(int n);                               /* n short confirmation beeps */

/* ui.c: button menu */
typedef struct { bool menu, quiet, msg; int clicks; char msg1[22], msg2[22]; } ui_view_t;
void ui_click(void);
void ui_hold(void);
void ui_tick(uint32_t t);
void ui_get(ui_view_t *v);

/* oled.c */
void oled_init(void);
bool oled_present(void);
void oled_set_type(bool is_sh1106);
