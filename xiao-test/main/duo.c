/* Two-board link (branches master / slave).
 *
 *  MASTER = XIAO with the corner reflector antenna + MPU-6050 + OLED.
 *  SLAVE  = XIAO with the omni reference antenna.
 *
 * Wiring (crossed UART + common GND):  master D6 (GPIO43 TX) -> slave D7 (GPIO44 RX)
 *                                      master D7 (GPIO44 RX) <- slave D6 (GPIO43 TX)
 * 460800 8N1, ASCII lines "<payload>*<XOR checksum hex>\n" (the ROM boot log on TX at reset fails the checksum).
 *
 *  master -> slave  C,<ch>,<target mac|->        every 1 s and on change: channel + target to follow
 *  slave -> master  R,<fc0 hex>,<seq>,<rssi>     one per target frame (retries skipped)
 *                   H,<ms>,<ch>,<locked>,<frames last s>,<boot id>   every 1 s
 *
 * The master pairs its own target frames with the slave's by (frame type, seq): diff = rssi_master - rssi_slave - offset.
 * The reflector makes diff largest when the master points at the phone. diff is binned by IMU yaw (10 deg bins)
 * while the rescuer sweeps, and the best bin gives the direction (arrow on the OLED).
 *
 * Debug lines on the USB console:
 *   D,ms,type,seq,m_rssi,s_rssi,diff,yaw                         master, every pair (duo v 1)
 *   X,ms,master,ch,locked,m_n,m_med,s_n,s_med,pairs,diff_med,yaw,best_deg,best_diff,link_age_ms,s_ch,s_locked,crc_err
 *   X,ms,slave,ch,locked,n,med,sent,master_age_ms,crc_err
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_random.h"
#include "common.h"

#define LINK_UART UART_NUM_1
#define LINK_TX   43           /* D6 */
#define LINK_RX   44           /* D7 */
#define LINK_BAUD 460800
#define RING      64
#define NBIN      36           /* 10 deg yaw bins */
#define BIN_TTL   20000        /* ms: a bin older than this is forgotten */
#define LINK_TIMEOUT 3000

#if defined(CONFIG_XT_ROLE_MASTER)
volatile int duo_role = ROLE_MASTER;
#elif defined(CONFIG_XT_ROLE_SLAVE)
volatile int duo_role = ROLE_SLAVE;
#else
volatile int duo_role = ROLE_NONE;
#endif
const char *duo_role_name(void) { return duo_role == ROLE_MASTER ? "master" : duo_role == ROLE_SLAVE ? "slave" : "none"; }

volatile duo_view_t duo_view;          /* snapshot for the OLED */

static volatile int dv = 1;             /* 0 = X lines only, 1 = + D lines (master) / R lines (slave) */
static volatile float offset_db;        /* subtracted from diff (antenna/board difference) */
static volatile bool want_clear;
static volatile int mirror = 1;         /* +1 / -1: arrow direction sign */
static uint32_t crc_err, boot_id;

/* ---- master state ---- */
typedef struct { uint32_t ms; uint16_t seq; uint8_t fc0; int8_t rssi; float yaw; bool used; } fr_t;
static fr_t mring[RING], sring[RING];
static int mi, si;
static int8_t w_m[256], w_s[256];
static float w_d[256];
static int n_m, n_s, n_d;
static struct { float sum; int n; uint32_t last; } bins[NBIN];
static uint32_t s_last_ms;              /* last line from the slave */
static int s_ch, s_locked;
static uint32_t s_boot;

/* ---- slave state ---- */
static uint32_t m_last_ms, sent;
static int8_t w_r[256];
static int n_r;

static void link_send(const char *fmt, ...)
{
    char b[100];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b) - 6, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(b) - 7) n = sizeof(b) - 7;
    uint8_t ck = 0;
    for (int i = 0; i < n; i++) ck ^= (uint8_t)b[i];
    n += snprintf(b + n, 6, "*%02X\n", ck);
    uart_write_bytes(LINK_UART, b, n);
}

static int cmp_i8d(const void *a, const void *b) { return *(const int8_t *)a - *(const int8_t *)b; }
static int cmp_f(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

static float med_i8(int8_t *v, int n)
{
    if (!n) return NAN;
    qsort(v, n, 1, cmp_i8d);
    return (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0f;
}

static float med_f(float *v, int n)
{
    if (!n) return NAN;
    qsort(v, n, sizeof(float), cmp_f);
    return (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0f;
}

static const char *tname(uint8_t fc0)
{
    uint8_t t = (fc0 >> 2) & 3, st = fc0 >> 4;
    if (t == 0) return st == 8 ? "BCN" : st == 5 ? "PRS" : st == 4 ? "PRQ" : "MGT";
    return t == 2 ? "DATA" : "CTL";
}

/* ======================= master: pairing + direction ======================= */
static void pair(const fr_t *m, const fr_t *s)
{
    float d = m->rssi - s->rssi - offset_db;
    if (n_d < 256) w_d[n_d++] = d;
    if (imu_present()) {
        int b = ((int)(m->yaw / 10.0f)) % NBIN;
        if (bins[b].n >= 40) { bins[b].sum /= 2; bins[b].n /= 2; }   /* keep it moving */
        bins[b].sum += d;
        bins[b].n++;
        bins[b].last = m->ms;
    }
    if (dv >= 1)
        printf("D,%lu,%s,%u,%d,%d,%+.0f,%.0f\n", (unsigned long)m->ms, tname(m->fc0), m->seq, m->rssi, s->rssi, d,
               imu_present() ? m->yaw : -1.0f);
}

static fr_t *find_in(fr_t *ring, uint8_t fc0, uint16_t seq, uint32_t t)
{
    for (int k = 0; k < RING; k++) {
        fr_t *f = &ring[k];
        if (!f->used && f->ms && f->seq == seq && f->fc0 == fc0 && t - f->ms < 1500) return f;
    }
    return NULL;
}

static void master_frame(const ev_t *e)
{
    fr_t f = {.ms = now_ms(), .seq = e->seq, .fc0 = e->fc0, .rssi = e->rssi, .yaw = imu_yaw};
    if (n_m < 256) w_m[n_m++] = e->rssi;
    fr_t *s = find_in(sring, f.fc0, f.seq, f.ms);
    if (s) { s->used = true; f.used = true; pair(&f, s); }
    mring[mi] = f;
    mi = (mi + 1) % RING;
}

static void master_rx(char *p)
{
    s_last_ms = now_ms();
    if (p[0] == 'R') {
        unsigned fc0, seq;
        int rssi;
        if (sscanf(p, "R,%x,%u,%d", &fc0, &seq, &rssi) != 3) { crc_err++; return; }
        fr_t f = {.ms = now_ms(), .seq = seq, .fc0 = fc0, .rssi = rssi};
        if (n_s < 256) w_s[n_s++] = rssi;
        fr_t *m = find_in(mring, f.fc0, f.seq, f.ms);
        if (m) { m->used = true; f.used = true; pair(m, &f); }
        sring[si] = f;
        si = (si + 1) % RING;
    } else if (p[0] == 'H') {
        unsigned long ms, boot;
        int ch, lk, n;
        if (sscanf(p, "H,%lu,%d,%d,%d,%lu", &ms, &ch, &lk, &n, &boot) == 5) {
            if (s_boot && boot != s_boot) printf("I,%lu,duo: slave rebooted\n", (unsigned long)now_ms());
            if (!s_boot || boot != s_boot) printf("I,%lu,duo: link to slave OK\n", (unsigned long)now_ms());
            s_ch = ch;
            s_locked = lk;
            s_boot = boot;
        }
    }
}

static void master_second(uint32_t t)
{
    uint8_t mac[6];
    char ms[18] = "-";
    bool lk = xt_target(mac);
    if (lk) snprintf(ms, sizeof(ms), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    link_send("C,%u,%s", lk && !xt_hopping() ? xt_channel() : 0, ms);

    if (want_clear) { want_clear = false; memset(bins, 0, sizeof(bins)); printf("I,%lu,duo: direction bins cleared\n", (unsigned long)t); }
    int best = -1;
    float bestv = -1e9f;
    for (int b = 0; b < NBIN; b++) {
        if (bins[b].n && t - bins[b].last > BIN_TTL) bins[b].n = 0, bins[b].sum = 0;
        if (bins[b].n >= 3 && bins[b].sum / bins[b].n > bestv) { bestv = bins[b].sum / bins[b].n; best = b; }
    }
    int pairs = n_d;
    float mm = med_i8(w_m, n_m), sm = med_i8(w_s, n_s), dm = med_f(w_d, n_d);
    uint32_t age = !s_last_ms ? 999999 : (int32_t)(t - s_last_ms) < 0 ? 0 : t - s_last_ms;   /* rx can be newer than t */
    printf("X,%lu,master,%u,%d,%d,%.1f,%d,%.1f,%d,%+.1f,%.0f,%d,%+.1f,%lu,%d,%d,%lu\n", (unsigned long)t, xt_channel(),
           lk && !xt_hopping(), n_m, mm, n_s, sm, pairs, dm, imu_present() ? imu_yaw : -1.0f,
           best >= 0 ? best * 10 + 5 : -1, best >= 0 ? bestv : NAN, (unsigned long)age, s_ch, s_locked, (unsigned long)crc_err);
    duo_view.ch = xt_channel();
    duo_view.locked = lk && !xt_hopping();
    duo_view.m_med = mm;
    duo_view.s_med = sm;
    duo_view.diff = dm;
    duo_view.pairs = pairs;
    duo_view.best_deg = best >= 0 ? best * 10 + 5 : -1;
    duo_view.best_diff = bestv;
    duo_view.link = age < LINK_TIMEOUT;
    duo_view.mirror = mirror;
    n_m = n_s = n_d = 0;
}

/* ======================= slave ======================= */
static void slave_frame(const ev_t *e)
{
    link_send("R,%02x,%u,%d", e->fc0, e->seq, e->rssi);
    sent++;
    if (n_r < 256) w_r[n_r++] = e->rssi;
    if (dv >= 2) printf("R,%lu,%s,%u,%d\n", (unsigned long)now_ms(), tname(e->fc0), e->seq, e->rssi);
}

static void slave_rx(char *p)
{
    m_last_ms = now_ms();
    if (p[0] != 'C') return;
    int ch;
    char ms[20];
    if (sscanf(p, "C,%d,%19s", &ch, ms) != 2 || ch < 1 || ch > 13) return;   /* ch 0 = master still searching */
    uint8_t m[6];
    unsigned v[6];
    bool hasmac = sscanf(ms, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6;
    for (int i = 0; i < 6; i++) m[i] = v[i];
    xt_follow(ch, hasmac ? m : NULL);
}

static void slave_second(uint32_t t)
{
    uint8_t mac[6];
    bool lk = xt_target(mac) && !xt_hopping();
    int n = n_r;
    link_send("H,%lu,%u,%d,%d,%lu", (unsigned long)t, xt_channel(), lk, n, (unsigned long)boot_id);
    uint32_t age = !m_last_ms ? 999999 : (int32_t)(t - m_last_ms) < 0 ? 0 : t - m_last_ms;
    printf("X,%lu,slave,%u,%d,%d,%.1f,%lu,%lu,%lu\n", (unsigned long)t, xt_channel(), lk, n, med_i8(w_r, n_r),
           (unsigned long)sent, (unsigned long)age, (unsigned long)crc_err);
    static bool had_link;
    if (age < LINK_TIMEOUT && !had_link) printf("I,%lu,duo: link to master OK\n", (unsigned long)t);
    if (age >= LINK_TIMEOUT && had_link) printf("I,%lu,duo: link to master LOST (check D6/D7 crossed + GND)\n", (unsigned long)t);
    had_link = age < LINK_TIMEOUT;
    n_r = 0;
    sent = 0;
}

/* ======================= common ======================= */
void duo_frame(const ev_t *e)
{
    if (e->fc1 & 0x08) return;                 /* retries: same seq, would pair twice */
    if (duo_role == ROLE_MASTER) master_frame(e);
    else if (duo_role == ROLE_SLAVE) slave_frame(e);
}

static void rx_line(char *l)
{
    char *star = strrchr(l, '*');
    if (!star || strlen(star) < 3) { crc_err++; return; }
    uint8_t ck = 0;
    for (char *p = l; p < star; p++) ck ^= (uint8_t)*p;
    if (strtoul(star + 1, NULL, 16) != ck) { crc_err++; return; }
    *star = 0;
    if (duo_role == ROLE_MASTER) master_rx(l);
    else slave_rx(l);
}

void duo_poll(uint32_t t)
{
    if (duo_role == ROLE_NONE) return;
    static char line[128];
    static int n;
    uint8_t b[256];
    int got = uart_read_bytes(LINK_UART, b, sizeof(b), 0);
    for (int i = 0; i < got; i++) {
        char c = b[i];
        if (c == '\n' || c == '\r') {
            if (n) { line[n] = 0; rx_line(line); n = 0; }
        } else if (c >= 32 && c < 127 && n < (int)sizeof(line) - 1) line[n++] = c;
        else if (c < 32 || c >= 127) n = 0;    /* binary garbage (boot log of the other board) */
    }
    static uint32_t t_sec;
    if (t - t_sec >= 1000) {
        t_sec = t;
        if (duo_role == ROLE_MASTER) master_second(t);
        else slave_second(t);
    }
}

void duo_cmd(int argc, char **argv)
{
    if (argc < 2) {
        printf("I,%lu,duo role=%s v=%d offset=%.1f mirror=%d crc_err=%lu link_age=%lu ms\n", (unsigned long)now_ms(),
               duo_role_name(), dv, offset_db, mirror, (unsigned long)crc_err,
               (unsigned long)(now_ms() - (duo_role == ROLE_MASTER ? s_last_ms : m_last_ms)));
        return;
    }
    if (!strcmp(argv[1], "v") && argc > 2) dv = atoi(argv[2]);
    else if (!strcmp(argv[1], "offset") && argc > 2) offset_db = atof(argv[2]);
    else if (!strcmp(argv[1], "clear")) want_clear = true;
    else if (!strcmp(argv[1], "mirror")) mirror = -mirror;
    else { printf("E,duo [v 0|1|2] [offset <dB>] [clear] [mirror]\n"); return; }
    printf("I,%lu,duo v=%d offset=%.1f mirror=%d\n", (unsigned long)now_ms(), dv, offset_db, mirror);
}

void duo_init(void)
{
    if (duo_role == ROLE_NONE) return;
    boot_id = esp_random() % 100000;
    uart_config_t c = {.baud_rate = LINK_BAUD, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    if (uart_driver_install(LINK_UART, 4096, 4096, 0, NULL, 0) != ESP_OK || uart_param_config(LINK_UART, &c) != ESP_OK ||
        uart_set_pin(LINK_UART, LINK_TX, LINK_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        printf("E,duo: uart init failed\n");
        return;
    }
    gpio_pullup_en(LINK_RX);                   /* idle high when the other board is unplugged */
    printf("I,%lu,duo: role %s, link UART D6 TX / D7 RX %d baud\n", (unsigned long)now_ms(), duo_role_name(), LINK_BAUD);
    if (duo_role == ROLE_MASTER)
        printf("# D,ms,type,seq,m_rssi,s_rssi,diff,yaw\n"
               "# X,ms,master,ch,locked,m_n,m_med,s_n,s_med,pairs,diff_med,yaw,best_deg,best_diff,link_age_ms,s_ch,s_locked,crc_err\n");
    else
        printf("# X,ms,slave,ch,locked,n,med,sent,master_age_ms,crc_err\n");
}
