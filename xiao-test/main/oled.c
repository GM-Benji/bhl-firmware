/* 128x64 I2C OLED on the IMU bus (D4 SDA / D5 SCL), master board only.
 * The 1.3" HW-036 is usually SH1106 (2-column offset); 0.96" modules are SSD1306. Both are driven in page mode,
 * switch with the console command `oled sh1106|ssd1306` if the picture is shifted or garbled. */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "common.h"

static i2c_master_dev_handle_t dev;
static uint8_t fb[8][128];
static volatile bool sh1106 = true, want_init;
static bool present;

static const uint8_t font[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x56,0x20,0x50},{0x00,0x08,0x07,0x03,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x2A,0x1C,0x7F,0x1C,0x2A},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x80,0x70,0x30,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x00,0x60,0x60,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x72,0x49,0x49,0x49,0x46},{0x21,0x41,0x49,0x4D,0x33},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x31},{0x41,0x21,0x11,0x09,0x07},
    {0x36,0x49,0x49,0x49,0x36},{0x46,0x49,0x49,0x29,0x1E},{0x00,0x00,0x14,0x00,0x00},{0x00,0x40,0x34,0x00,0x00},
    {0x00,0x08,0x14,0x22,0x41},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x59,0x09,0x06},
    {0x3E,0x41,0x5D,0x59,0x4E},{0x7C,0x12,0x11,0x12,0x7C},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x41,0x3E},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x41,0x51,0x73},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x1C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x26,0x49,0x49,0x49,0x32},
    {0x03,0x01,0x7F,0x01,0x03},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x03,0x04,0x78,0x04,0x03},{0x61,0x59,0x49,0x4D,0x43},{0x00,0x7F,0x41,0x41,0x41},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x41,0x7F},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x00,0x03,0x07,0x08,0x00},{0x20,0x54,0x54,0x78,0x40},{0x7F,0x28,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x28},
    {0x38,0x44,0x44,0x28,0x7F},{0x38,0x54,0x54,0x54,0x18},{0x00,0x08,0x7E,0x09,0x02},{0x18,0xA4,0xA4,0x9C,0x78},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x40,0x3D,0x00},{0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x78,0x04,0x78},{0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0xFC,0x18,0x24,0x24,0x18},{0x18,0x24,0x24,0x18,0xFC},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x24},
    {0x04,0x04,0x3F,0x44,0x24},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},{0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44},{0x4C,0x90,0x90,0x90,0x7C},{0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x77,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x02,0x01,0x02,0x04,0x02},
};

static esp_err_t cmds(const uint8_t *c, int n)
{
    uint8_t b[32];
    b[0] = 0x00;
    memcpy(b + 1, c, n);
    return i2c_master_transmit(dev, b, n + 1, 100);
}

static esp_err_t init_panel(void)
{
    static const uint8_t common[] = {0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0xA1, 0xC8, 0xDA, 0x12,
                                     0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6};
    static const uint8_t ssd[] = {0x8D, 0x14, 0x20, 0x02};   /* charge pump on, page addressing */
    static const uint8_t sh[] = {0xAD, 0x8B};                 /* DC-DC on */
    static const uint8_t on[] = {0xAF};
    esp_err_t e = cmds(common, sizeof(common));
    if (e == ESP_OK) e = sh1106 ? cmds(sh, sizeof(sh)) : cmds(ssd, sizeof(ssd));
    if (e == ESP_OK) e = cmds(on, 1);
    return e;
}

static void flush(void)
{
    static uint8_t b[129];
    int off = sh1106 ? 2 : 0;
    for (int p = 0; p < 8; p++) {
        uint8_t c[3] = {(uint8_t)(0xB0 + p), (uint8_t)(off & 0x0F), (uint8_t)(0x10 | (off >> 4))};
        if (cmds(c, 3) != ESP_OK) return;
        b[0] = 0x40;
        memcpy(b + 1, fb[p], 128);
        i2c_master_transmit(dev, b, 129, 100);
    }
}

static void px(int x, int y)
{
    if (x >= 0 && x < 128 && y >= 0 && y < 64) fb[y >> 3][x] |= 1 << (y & 7);
}

static void text(int x, int y, int s, const char *t)
{
    for (; *t; t++, x += 6 * s) {
        int ch = (*t < 32 || *t > 126) ? '?' : *t;
        for (int c = 0; c < 5; c++)
            for (int r = 0; r < 8; r++)
                if (font[ch - 32][c] & (1 << r))
                    for (int dx = 0; dx < s; dx++)
                        for (int dy = 0; dy < s; dy++) px(x + c * s + dx, y + r * s + dy);
    }
}

static void line(int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
        px(x0, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void circle(int cx, int cy, int r)
{
    for (int a = 0; a < 64; a++) {
        float t = a * 2 * (float)M_PI / 64;
        px(cx + (int)lroundf(r * cosf(t)), cy + (int)lroundf(r * sinf(t)));
    }
}

static void px_set(int x, int y, bool on)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    if (on) fb[y >> 3][x] |= 1 << (y & 7);
    else fb[y >> 3][x] &= ~(1 << (y & 7));
}

static void fill(int x, int y, int w, int h, bool on)
{
    for (int i = 0; i < w; i++)
        for (int j = 0; j < h; j++) px_set(x + i, y + j, on);
}

/* polar -> screen around the radar centre: rel 0 = straight ahead (up), positive = to the left */
#define RCX 95
#define RCY 32
#define RR  31
static void polar(float rel, float r, int *x, int *y)
{
    float a = rel * (float)M_PI / 180.0f;
    *x = RCX - (int)lroundf(r * sinf(a));
    *y = RCY - (int)lroundf(r * cosf(a));
}

static float relang(const duo_view_t *v, float bearing, float yaw)
{
    float rel = v->mirror * (bearing - yaw);
    return fmodf(rel + 540.0f, 360.0f) - 180.0f;
}

static float rssi_r(int rssi)          /* strong = near the centre */
{
    float f = (-30.0f - rssi) / 65.0f;  /* -30 dBm -> 0, -95 dBm -> 1 */
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return 5 + f * (RR - 7);
}

/* full-screen pages: menu, calibration, messages. Returns true if one was drawn. */
static bool draw_page(const duo_view_t *v)
{
    char s[32];
    ui_view_t u;
    ui_get(&u);
    if (u.menu) {
        text(0, 0, 1, "MENU");
        snprintf(s, sizeof(s), "clicks: %d", u.clicks);
        text(70, 0, 1, s);
        line(0, 9, 127, 9);
        snprintf(s, sizeof(s), "1x SOUND -> %s", u.quiet ? "LOUD" : "QUIET");
        text(0, 13, 1, s);
        text(0, 23, 1, "2x CALIBRATE");
        text(0, 32, 1, "   (point at the sky)");
        text(0, 42, 1, "3x IGNORE OWN DEVICES");
        text(0, 55, 1, "hold: close");
        return true;
    }
    if (v->cal_state == 1) {
        text(0, 0, 2, "CALIBRATE");
        text(0, 20, 1, "point the antenna");
        text(0, 29, 1, "at the SKY + hold it");
        snprintf(s, sizeof(s), "%d s", (v->cal_left_ms + 999) / 1000);
        text(0, 42, 2, s);
        snprintf(s, sizeof(s), "samples %d", v->cal_n);
        text(60, 46, 1, s);
        return true;
    }
    if (v->cal_ago_ms >= 0 && v->cal_ago_ms < 4000) {
        if (v->cal_state == 2) {
            text(0, 0, 2, "CAL OK");
            snprintf(s, sizeof(s), "reference %+.1f dB", v->offset);
            text(0, 24, 1, s);
            snprintf(s, sizeof(s), "beep WiFi+%.0f BLE+%.0f", v->thr_wifi, v->thr_ble);
            text(0, 34, 1, s);
            snprintf(s, sizeof(s), "%d samples", v->cal_n);
            text(0, 44, 1, s);
        } else {
            text(0, 0, 2, "CAL FAILED");
            text(0, 24, 1, "too few devices heard");
            text(0, 34, 1, "by both boards");
            text(0, 44, 1, "old values kept");
        }
        return true;
    }
    if (u.msg) {
        text(0, 20, 1, u.msg1);
        text(0, 32, 1, u.msg2);
        return true;
    }
    return false;
}

static void draw(void)
{
    char s[32];
    duo_view_t v;
    duo_get_view(&v);
    memset(fb, 0, sizeof(fb));
    if (draw_page(&v)) return;
    bool imu = imu_present();
    float yaw = imu ? imu_yaw : 0;

    /* ---- left column ---- */
    text(0, 0, 1, v.mode == MODE_BLE ? "BLE ONLY" : "WIFI+BLE");
    if (v.has_tgt) { snprintf(s, sizeof(s), "%.10s", v.tgt_name); text(0, 9, 1, s); }
    else text(0, 9, 1, "no signal");
    if (isnan(v.diff)) text(0, 19, 3, "--");
    else { snprintf(s, sizeof(s), "%+.0f", v.diff); text(0, 19, 3, s); }
    if (v.has_tgt) { snprintf(s, sizeof(s), "M%.0f S%.0f", v.m, v.s); text(0, 45, 1, s); }
    if (v.learn_ago_ms >= 0 && v.learn_ago_ms < 4000) { snprintf(s, sizeof(s), "IGNORED %d", v.learned); text(0, 55, 1, s); }
    else if (!v.link) text(0, 55, 1, "NO LINK!");
    else { snprintf(s, sizeof(s), "W%d B%d", v.n_wifi, v.n_ble); text(0, 55, 1, s); }

    /* ---- radar: up = where the device points now ---- */
    circle(RCX, RCY, RR);
    for (int a = 0; a < 32; a += 2) {   /* dotted half-range ring */
        float t = a * 2 * (float)M_PI / 32;
        px(RCX + (int)lroundf(15 * cosf(t)), RCY + (int)lroundf(15 * sinf(t)));
    }
    line(RCX - 2, 3, RCX, 0);           /* forward mark */
    line(RCX + 2, 3, RCX, 0);
    px(RCX, RCY);
    if (!imu) text(RCX - 17, RCY + 6, 1, "no IMU");
    else {
        /* other devices at their best direction, distance by signal strength */
        for (int i = 0; i < v.npts; i++) {
            int x, y;
            polar(relang(&v, v.pts[i].bearing, yaw), rssi_r(v.pts[i].rssi), &x, &y);
            if (v.pts[i].kind == EV_BLE) { line(x - 1, y, x + 1, y); line(x, y - 1, x, y + 1); }   /* + = BLE */
            else fill(x, y, 2, 2, true);                                                        /* dot = Wi-Fi */
        }
        /* target: signal-vs-angle outline (bigger = stronger in that direction) + arrow to the best direction */
        float mn = 1e9f, mx = -1e9f;
        int nb = 0;
        for (int b = 0; b < NBIN; b++)
            if (!isnan(v.prof[b])) { mn = fminf(mn, v.prof[b]); mx = fmaxf(mx, v.prof[b]); nb++; }
        int px0 = 0, py0 = 0, have_prev = 0, fx = 0, fy = 0, have_first = 0;
        for (int b = 0; b <= NBIN; b++) {
            int bb = b % NBIN;
            if (isnan(v.prof[bb])) { have_prev = 0; continue; }
            float r = mx > mn ? 6 + (v.prof[bb] - mn) / (mx - mn) * (RR - 8) : RR / 2;
            int x, y;
            polar(relang(&v, bb * 10 + 5, yaw), r, &x, &y);
            if (have_prev) line(px0, py0, x, y);
            else if (b < NBIN) px(x, y);
            if (!have_first && b < NBIN) { fx = x; fy = y; have_first = 1; }
            px0 = x; py0 = y; have_prev = 1;
        }
        (void)fx; (void)fy;
        if (v.best_deg >= 0) {
            float rel = relang(&v, v.best_deg, yaw);
            int x, y;
            polar(rel, RR - 2, &x, &y);
            line(RCX, RCY, x, y);
            fill(x - 1, y - 1, 3, 3, true);
        } else if (nb == 0) text(RCX - 14, RCY + 6, 1, "sweep");
        snprintf(s, sizeof(s), "%3.0f", yaw);
        text(110, 56, 1, s);
    }

    /* ---- BLE device nearby: small inverted "B" in the top-right corner (normal mode) ---- */
    if (v.mode == MODE_NORMAL && v.ble_recent > 0) {
        fill(120, 0, 8, 9, true);
        const uint8_t *g = font['B' - 32];
        for (int c = 0; c < 5; c++)
            for (int r = 0; r < 8; r++)
                if (g[c] & (1 << r)) px_set(122 + c, 1 + r, false);
    }
}

static void oled_task(void *arg)
{
    int shown_mode = -1;
    for (;;) {
        if (want_init) { want_init = false; init_panel(); shown_mode = -1; }
        int m = duo_mode();
        if (m != shown_mode) {           /* BLE-only mode = inverted screen (the OLED is monochrome) */
            uint8_t c = m == MODE_BLE ? 0xA7 : 0xA6;
            cmds(&c, 1);
            shown_mode = m;
        }
        draw();
        flush();
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}

void oled_set_type(bool is_sh1106)
{
    sh1106 = is_sh1106;
    want_init = true;
    printf("I,%lu,oled type %s\n", (unsigned long)now_ms(), sh1106 ? "sh1106" : "ssd1306");
}

bool oled_present(void) { return present; }

void oled_init(void)
{
    if (!xt_i2c_bus) return;
    uint8_t addr = 0;
    if (i2c_master_probe(xt_i2c_bus, 0x3C, 50) == ESP_OK) addr = 0x3C;
    else if (i2c_master_probe(xt_i2c_bus, 0x3D, 50) == ESP_OK) addr = 0x3D;
    if (!addr) { printf("I,%lu,oled: none on D4/D5 (0x3C/0x3D)\n", (unsigned long)now_ms()); return; }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000};
    if (i2c_master_bus_add_device(xt_i2c_bus, &dc, &dev) != ESP_OK) return;
    if (init_panel() != ESP_OK) { printf("E,oled: init failed\n"); return; }
    present = true;
    printf("I,%lu,oled: found at 0x%02x, driving as %s\n", (unsigned long)now_ms(), addr, sh1106 ? "sh1106" : "ssd1306");
    xTaskCreatePinnedToCore(oled_task, "oled", 4096, NULL, 2, NULL, 1);
}
