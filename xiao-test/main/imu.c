/* Optional MPU-6050 on I2C D4 (GPIO5, SDA) / D5 (GPIO6, SCL), as wired on XIAO #1.
 * Based on morswin's code/test-imu (KB). Auto-detected at boot: boards without an IMU just skip it.
 * Yaw = integrated gyro Z (module Z axis vertical), pitch/roll from the accelerometer. */
#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "common.h"

#define PIN_SDA 5
#define PIN_SCL 6
#define LOOP_MS 10                 /* 100 Hz integration */

static i2c_master_dev_handle_t mpu;
i2c_master_bus_handle_t xt_i2c_bus;
static bool present;
static volatile bool want_cal, want_zero;
volatile bool imu_print = true;
volatile float imu_yaw, imu_pitch, imu_roll;

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(mpu, b, 2, 100);
}

static esp_err_t rd(uint8_t reg, uint8_t *d, size_t n) { return i2c_master_transmit_receive(mpu, &reg, 1, d, n, 100); }

typedef struct { float ax, ay, az, gx, gy, gz; } raw_t;

static esp_err_t sample(raw_t *s)
{
    uint8_t d[14];
    esp_err_t e = rd(0x3B, d, 14);
    if (e != ESP_OK) return e;
    int16_t v[7];
    for (int i = 0; i < 7; i++) v[i] = (int16_t)((d[2 * i] << 8) | d[2 * i + 1]);
    s->ax = v[0] / 16384.0f; s->ay = v[1] / 16384.0f; s->az = v[2] / 16384.0f;   /* ±2 g */
    s->gx = v[4] / 131.0f;   s->gy = v[5] / 131.0f;   s->gz = v[6] / 131.0f;     /* ±250 °/s */
    return ESP_OK;
}

static void calibrate(float *bx, float *by, float *bz)
{
    printf("I,%lu,imu: calibrating gyro, keep the device STILL for 2 s\n", (unsigned long)now_ms());
    float x = 0, y = 0, z = 0;
    int n = 0;
    raw_t s;
    for (int i = 0; i < 200; i++) {
        if (sample(&s) == ESP_OK) { x += s.gx; y += s.gy; z += s.gz; n++; }
        vTaskDelay(pdMS_TO_TICKS(LOOP_MS));
    }
    if (n) { *bx = x / n; *by = y / n; *bz = z / n; }
    printf("I,%lu,imu: gyro bias %.2f %.2f %.2f deg/s (%d samples)\n", (unsigned long)now_ms(), *bx, *by, *bz, n);
}

static void imu_task(void *arg)
{
    float bx = 0, by = 0, bz = 0, yaw = 0;
    calibrate(&bx, &by, &bz);
    printf("# Y,ms,yaw_deg,pitch_deg,roll_deg,gz_dps\n");
    int64_t tp = esp_timer_get_time();
    int k = 0;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(LOOP_MS));
        if (want_cal) { want_cal = false; calibrate(&bx, &by, &bz); tp = esp_timer_get_time(); }
        if (want_zero) { want_zero = false; yaw = 0; }
        raw_t s;
        if (sample(&s) != ESP_OK) continue;
        int64_t t = esp_timer_get_time();
        float dt = (t - tp) / 1e6f;
        tp = t;
        float gz = s.gz - bz;
        yaw = fmodf(yaw + gz * dt + 360.0f, 360.0f);
        imu_yaw = yaw;
        imu_roll = atan2f(s.ay, s.az) * 180.0f / (float)M_PI;
        imu_pitch = atan2f(-s.ax, sqrtf(s.ay * s.ay + s.az * s.az)) * 180.0f / (float)M_PI;
        if (imu_print && ++k % 10 == 0)
            printf("Y,%lu,%.1f,%.1f,%.1f,%.1f\n", (unsigned long)now_ms(), yaw, imu_pitch, imu_roll, gz);
    }
}

bool imu_present(void) { return present; }
void imu_zero(void) { want_zero = true; }
void imu_calibrate(void) { want_cal = true; }

void imu_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_SDA,
        .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) { printf("I,%lu,imu: i2c init failed\n", (unsigned long)now_ms()); return; }
    xt_i2c_bus = bus;                     /* kept for the OLED, even without an IMU */
    uint8_t addr = 0;
    if (i2c_master_probe(bus, 0x68, 50) == ESP_OK) addr = 0x68;
    else if (i2c_master_probe(bus, 0x69, 50) == ESP_OK) addr = 0x69;
    if (!addr) {
        printf("I,%lu,imu: no MPU-6050 on D4/D5 (ok on boards without IMU)\n", (unsigned long)now_ms());
        return;
    }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000};
    if (i2c_master_bus_add_device(bus, &dc, &mpu) != ESP_OK) return;
    uint8_t who = 0;
    rd(0x75, &who, 1);
    wr(0x6B, 0x01);   /* wake, PLL gyro clock */
    wr(0x1A, 0x03);   /* DLPF ~44 Hz */
    wr(0x19, 0x04);   /* 200 Hz sample rate */
    wr(0x1B, 0x00);   /* ±250 °/s */
    wr(0x1C, 0x00);   /* ±2 g */
    present = true;
    printf("I,%lu,imu: MPU at 0x%02x WHO_AM_I=0x%02x\n", (unsigned long)now_ms(), addr, who);
    xTaskCreatePinnedToCore(imu_task, "imu", 4096, NULL, 4, NULL, 1);
}
