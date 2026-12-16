/* Two-board scanner (branches master / slave).
 *
 *  MASTER = XIAO with the corner reflector antenna + MPU-6050 + OLED + button SW2 (D3).
 *  SLAVE  = XIAO with the omni reference antenna.
 *
 * Wiring (crossed UART + common GND):  master D6 (GPIO43 TX) -> slave D7 (GPIO44 RX)
 *                                      master D7 (GPIO44 RX) <- slave D6 (GPIO43 TX)
 * 921600 8N1, ASCII lines "<payload>*<XOR checksum hex>\n" (the ROM boot log on TX at reset fails the checksum).
 *
 * Modes (button SW2 on the master toggles, debounced in button.c):
 *   normal   : Wi-Fi sniffer hopping all channels in sync on both boards (the OFIARA_TEST channel every other slot)
 *              + BLE scan at 10 % duty
 *   BLE only : Wi-Fi off, BLE scan 100 %
 *
 *  master -> slave  C,<ch>,<mode>                 at every channel hop and every 1 s
 *  slave -> master  W,<mac hex12>,<rssi>          every Wi-Fi frame (no retries, no multicast transmitters)
 *                   L,<mac hex12>,<rssi>          every BLE advert
 *                   H,<ms>,<ch>,<mode>,<boot id>  every 1 s
 *
 * The master keeps a table of every transmitter (Wi-Fi + BLE). Every 250 ms, for each device heard by both boards,
 * diff = median(master RSSI) - median(slave RSSI) - offset goes into a 10-degree bin of the IMU yaw.
 * The reflector makes diff largest when the master points at the device, so the best bin = its direction.
 *
 * Debug lines on the USB console (master):
 *   D,ms,kind,name,m_med,s_med,diff,yaw          target device, every pair (duo v 1)
 *   N,ms,kind(wifi|ap|ble),mac,name,m_avg,s_avg,diff,best_deg,best_diff,pairs     top devices every 5 s (duo v 1) / `duo dev`
 *   X,ms,master,ch,tgt_ok,m_n,m_avg,s_n,s_avg,pairs,diff,yaw,best_deg,best_diff,link_age_ms,s_ch,s_mode,crc_err,
 *     mode,n_wifi,n_ble,slave_frames,pairs_all,target_name
 * slave:
 *   X,ms,slave,ch,mode,wifi_frames,ble_frames,sent,master_age_ms,crc_err
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_random.h"
#include "nvs.h"
#include "common.h"

#define LINK_UART UART_NUM_1
#define LINK_TX   43           /* D6 */
#define LINK_RX   44           /* D7 */
#define LINK_BAUD 921600
#define NDEV      64
#define WBUF      8
#define BIN_TTL_S 20           /* a direction bin older than this is forgotten */
#define LINK_TIMEOUT 3000
#define DWELL_MS  150          /* channel hop dwell */
#define PAIR_MS   250

#if defined(CONFIG_XT_ROLE_MASTER)
volatile int duo_role = ROLE_MASTER;
#elif defined(CONFIG_XT_ROLE_SLAVE)
volatile int duo_role = ROLE_SLAVE;
#else
volatile int duo_role = ROLE_NONE;
#endif
const char *duo_role_name(void) { return duo_role == ROLE_MASTER ? "master" : duo_role == ROLE_SLAVE ? "slave" : "none"; }

static volatile int dv = 1;             /* 0 = X lines only, 1 = + D/N lines */
static volatile float offset_db;
static volatile bool want_clear, want_toggle, want_dump, want_learn, scan_on = true, hide_aps = true;
static int learned = -1;
static uint32_t learn_ms;
/* sky calibration: point the master at the sky; every device is then off the reflector's beam, so the median
 * master-slave difference = "nothing in front" reference (becomes offset_db) and its spread sets the beep threshold */
#define CAL_MS     8000             /* at least... */
#define CAL_MAX_MS 20000            /* ...and up to this until CAL_MIN samples */
#define CAL_MIN    40
#define CAL_DWELL_MS 1000
static uint32_t ch_seen[14];         /* last Wi-Fi frame per channel, any device */
#define CAL_MAX    600
static volatile bool want_cal;
/* Beep when the diff on the screen is +3 or more (user 2026-12-16). 2.5 so a diff shown rounded as "+3" always beeps.
 * Fixed: the calibration sets only the reference (diff 0), not the threshold. */
static float beep_thr = 2.5f;           /* dB, displayed diff */
static float wifi_mul = 1.0f;           /* Wi-Fi threshold = beep_thr x this (`duo wifimul`) */
static float cal_buf[CAL_MAX];
static int cal_n, cal_state;            /* 0 never, 1 running, 2 ok, 3 failed */
static uint32_t cal_t0, cal_done_ms;
static float cal_p90;
static volatile int want_mode = -1;
static volatile int mirror = 1;
static int mode;                        /* MODE_NORMAL / MODE_BLE */
static uint32_t crc_err, boot_id;
static SemaphoreHandle_t view_mx;
static duo_view_t view;

int duo_mode(void) { return mode; }

/* ======================= device table (master) ======================= */
typedef struct {
    uint8_t mac[6], kind, used, ap, ign; /* ap: router (beacons, probe responses, from-DS data); ign: ignore list, kept only while calibrating */
    char name[17];
    uint32_t last_ms, m_last, d_ms;     /* any board / master only / last diff */
    float m_avg, s_avg;
    int8_t mw[WBUF], sw[WBUF];
    uint8_t nm, ns;
    uint32_t m_t0, s_t0;
    float ys, yc;                       /* yaw of master samples, circular sum */
    float d_last, d_avg;                /* last diff, EMA of the diffs */
    uint32_t pairs;
    uint16_t cnt_m, cnt_s;
    float bsum[NBIN];
    uint8_t bn[NBIN];
    uint16_t bt[NBIN];                  /* seconds stamp of last update */
} node_t;
static node_t nodes[NDEV];
static node_t *tgt;
static uint32_t s_last_ms, s_boot, s_frames_sec, pairs_all_sec;
static int s_ch, s_mode;
static float td_f[64];
static int n_tdf;

/* ---- slave counters ---- */
static uint32_t m_last_ms, sent, sl_w, sl_b;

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
static uint16_t now_s(void) { return (uint16_t)(now_ms() / 1000); }

static bool ci_has(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (!n) return false;
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return true;
    return false;
}

static node_t *node_get(const uint8_t *mac, int kind, int rssi)
{
    bool ig = xt_ignored(mac);          /* ignore list: our own phones, laptops, the router (`duo learn`) */
    if (ig && cal_state != 1) return NULL;   /* ...but while calibrating every device is a useful reference */
    uint32_t t = now_ms();
    node_t *fr = NULL, *old = NULL, *weak = NULL;
    for (int i = 0; i < NDEV; i++) {
        node_t *n = &nodes[i];
        if (!n->used) { if (!fr) fr = n; continue; }
        if (n->kind == kind && !memcmp(n->mac, mac, 6)) return n;
        if (n == tgt) continue;
        if (t - n->last_ms > 10000 && (!old || n->last_ms < old->last_ms)) old = n;
        if (!isnan(n->m_avg) && (!weak || n->m_avg < weak->m_avg)) weak = n;
    }
    node_t *n = fr ? fr : old ? old : (weak && rssi > weak->m_avg + 3) ? weak : NULL;
    if (!n) return NULL;                /* table full of stronger, recent devices */
    memset(n, 0, sizeof(*n));
    memcpy(n->mac, mac, 6);
    n->kind = kind;
    n->used = 1;
    n->ign = ig;
    n->m_avg = n->s_avg = NAN;
    n->d_last = n->d_avg = NAN;
    n->last_ms = t;
    snprintf(n->name, sizeof(n->name), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    return n;
}

static void push_m(node_t *n, int rssi, uint32_t t)
{
    if (!n->nm) { n->m_t0 = t; n->ys = n->yc = 0; }
    if (n->nm < WBUF) {
        n->mw[n->nm++] = rssi;
        float a = imu_yaw * (float)M_PI / 180.0f;
        n->ys += sinf(a);
        n->yc += cosf(a);
    }
    n->m_avg = isnan(n->m_avg) ? rssi : n->m_avg * 0.8f + rssi * 0.2f;
    n->cnt_m++;
    n->last_ms = n->m_last = t;
}

static void push_s(node_t *n, int rssi, uint32_t t)
{
    if (!n->ns) n->s_t0 = t;
    if (n->ns < WBUF) n->sw[n->ns++] = rssi;
    n->s_avg = isnan(n->s_avg) ? rssi : n->s_avg * 0.8f + rssi * 0.2f;
    n->cnt_s++;
    n->last_ms = t;
}

static int best_bin(const node_t *n, float *val)
{
    uint16_t s = now_s();
    int best = -1, need = n->kind == EV_BLE ? 1 : 2;
    float bv = -1e9f;
    for (int b = 0; b < NBIN; b++)
        if (n->bn[b] >= need && (uint16_t)(s - n->bt[b]) <= BIN_TTL_S && n->bsum[b] / n->bn[b] > bv) {
            bv = n->bsum[b] / n->bn[b];
            best = b;
        }
    if (val) *val = bv;
    return best;
}

static const char *kname(int k) { return k == EV_BLE ? "BLE" : "WIFI"; }

static void pair_tick(uint32_t t)
{
    uint16_t s = now_s();
    for (int i = 0; i < NDEV; i++) {
        node_t *n = &nodes[i];
        if (!n->used) continue;
        if (n->nm && n->ns) {
            float m = med_i8(n->mw, n->nm), sl = med_i8(n->sw, n->ns);
            float d = m - sl - offset_db;
            n->d_ms = t;
            if (cal_state == 1 && cal_n < CAL_MAX) cal_buf[cal_n++] = m - sl;
            float yaw = fmodf(atan2f(n->ys, n->yc) * 180.0f / (float)M_PI + 360.0f, 360.0f);
            if (imu_present() && cal_state != 1 && !n->ign) {
                int b = ((int)(yaw / 10.0f)) % NBIN;
                if ((uint16_t)(s - n->bt[b]) > BIN_TTL_S) { n->bsum[b] = 0; n->bn[b] = 0; }
                if (n->bn[b] >= 30) { n->bsum[b] /= 2; n->bn[b] /= 2; }
                n->bsum[b] += d;
                n->bn[b]++;
                n->bt[b] = s;
            }
            n->d_last = d;
            n->d_avg = isnan(n->d_avg) ? d : n->d_avg * 0.5f + d * 0.5f;
            n->pairs++;
            pairs_all_sec++;
            if (n == tgt) {
                if (n_tdf < 64) td_f[n_tdf++] = d;
                if (dv >= 1)
                    printf("D,%lu,%s,%s,%.1f,%.1f,%+.1f,%.0f\n", (unsigned long)t, kname(n->kind), n->name, m, sl, d,
                           imu_present() ? yaw : -1.0f);
            }
            n->nm = n->ns = 0;
        }
        if (n->nm && t - n->m_t0 > 1500) n->nm = 0;     /* the other board did not hear it: drop */
        if (n->ns && t - n->s_t0 > 1500) n->ns = 0;
    }
}

static node_t *pick_target(void)
{
    uint32_t t = now_ms();
    node_t *best = NULL;
    uint8_t mac[6];
    if (mode == MODE_NORMAL && xt_target(mac)) {
        for (int i = 0; i < NDEV; i++)
            if (nodes[i].used && nodes[i].kind == EV_WIFI && !memcmp(nodes[i].mac, mac, 6)) return &nodes[i];
    }
    int kind = mode == MODE_BLE ? EV_BLE : EV_WIFI;
    const char *bn = xt_ble_name();
    for (int i = 0; i < NDEV; i++) {          /* BLE: the named victim phone (blename, default OFIARA) first */
        node_t *n = &nodes[i];
        if (n->used && !n->ign && kind == EV_BLE && n->kind == EV_BLE && t - n->last_ms < 10000 && ci_has(n->name, bn)) return n;
    }
    /* otherwise: what the antenna points at = the highest recent diff (all diffs share the sky reference, so they
     * compare); none fresh -> the strongest. Switch only for a clear gain (2 dB diff / 6 dB RSSI), so the screen,
     * LEDs and buzzer don't jump between devices (a laptop burst used to grab the target: host sim 2026-12-16) */
#define USABLE(n) ((n)->used && !(n)->ign && (n)->kind == kind && !(hide_aps && (n)->ap) && t - (n)->last_ms < 5000)
#define FRESH(n) (USABLE(n) && (n)->d_ms && t - (n)->d_ms < 3000 && (n)->pairs >= 2 && !isnan((n)->d_avg))
    for (int i = 0; i < NDEV; i++)
        if (FRESH(&nodes[i]) && (!best || nodes[i].d_avg > best->d_avg)) best = &nodes[i];
    if (best) return tgt && tgt != best && FRESH(tgt) && best->d_avg < tgt->d_avg + 2 ? tgt : best;
    for (int i = 0; i < NDEV; i++) {
        node_t *n = &nodes[i];
        if (USABLE(n) && !isnan(n->m_avg) && (!best || n->m_avg > best->m_avg)) best = n;
    }
    if (best && tgt && tgt != best && USABLE(tgt) && !isnan(tgt->m_avg) && best->m_avg < tgt->m_avg + 6) return tgt;
#undef USABLE
#undef FRESH
    return best;
}

static void build_view(uint32_t t)
{
    duo_view_t v;
    memset(&v, 0, sizeof(v));
    v.mode = mode;
    v.link = s_last_ms && (int32_t)(t - s_last_ms) < LINK_TIMEOUT;
    v.mirror = mirror;
    v.ch = xt_channel();
    v.learned = learned;
    v.thr = beep_thr;
    v.thr_wifi = beep_thr * wifi_mul;
    v.thr_ble = beep_thr;
    v.offset = offset_db;
    v.cal_state = cal_state;
    v.cal_n = cal_n;
    v.cal_left_ms = cal_state == 1 ? (int)((cal_n < CAL_MIN ? CAL_MAX_MS : CAL_MS) - (t - cal_t0)) : 0;
    if (v.cal_left_ms < 0) v.cal_left_ms = 0;
    v.cal_ago_ms = cal_done_ms ? (int)(t - cal_done_ms) : -1;
    v.learn_ago_ms = learned < 0 ? -1 : (int)(t - learn_ms);
    for (int i = 0; i < NDEV; i++) {
        node_t *n = &nodes[i];
        if (!n->used || t - n->last_ms > 30000) continue;
        if (n->ign || (hide_aps && n->ap && n != tgt)) continue;
        if (n->kind == EV_WIFI) v.n_wifi++; else v.n_ble++;
        if (n->kind == EV_BLE && t - n->last_ms < 10000) v.ble_recent++;
        bool show = mode == MODE_BLE ? n->kind == EV_BLE : true;
        int b = best_bin(n, NULL);
        if (show && b >= 0 && n != tgt && v.npts < DUO_MAXPTS) {
            v.pts[v.npts].bearing = b * 10 + 5;
            v.pts[v.npts].rssi = (int8_t)lroundf(isnan(n->m_avg) ? -95 : n->m_avg);
            v.pts[v.npts].kind = n->kind;
            v.npts++;
        }
    }
    for (int b = 0; b < NBIN; b++) v.prof[b] = NAN;
    v.best_deg = -1;
    if (tgt) {
        v.has_tgt = 1;
        v.tgt_kind = tgt->kind;
        if (tgt->kind == EV_WIFI) v.thr = v.thr_wifi;
        strlcpy(v.tgt_name, tgt->name, sizeof(v.tgt_name));
        v.m = tgt->m_avg;
        v.m_age = tgt->m_last ? t - tgt->m_last : 999999;
        v.d_age = tgt->d_ms ? t - tgt->d_ms : 999999;
        v.tgt_id = ((uint32_t)tgt->mac[2] << 24 | (uint32_t)tgt->mac[3] << 16 | tgt->mac[4] << 8 | tgt->mac[5]) ^ tgt->kind;
        v.s = tgt->s_avg;
        v.diff = tgt->d_avg;
        uint16_t s = now_s();
        for (int b = 0; b < NBIN; b++)
            if (tgt->bn[b] && (uint16_t)(s - tgt->bt[b]) <= BIN_TTL_S) v.prof[b] = tgt->bsum[b] / tgt->bn[b];
        float bd;
        int b = best_bin(tgt, &bd);
        if (b >= 0) { v.best_deg = b * 10 + 5; v.best_diff = bd; }
    } else v.diff = v.m = v.s = NAN;
    xSemaphoreTake(view_mx, portMAX_DELAY);
    view = v;
    xSemaphoreGive(view_mx);
}

void duo_get_view(duo_view_t *v)
{
    if (!view_mx) { memset(v, 0, sizeof(*v)); return; }
    xSemaphoreTake(view_mx, portMAX_DELAY);
    *v = view;
    xSemaphoreGive(view_mx);
}

static void dump_nodes(int max)
{
    static node_t *ord[NDEV];
    int k = 0;
    uint32_t t = now_ms();
    for (int i = 0; i < NDEV; i++)
        if (nodes[i].used && t - nodes[i].last_ms < 30000) ord[k++] = &nodes[i];
    for (int i = 1; i < k; i++)                   /* strongest first */
        for (int j = i; j > 0; j--) {
            float a = isnan(ord[j]->m_avg) ? -200 : ord[j]->m_avg, b = isnan(ord[j - 1]->m_avg) ? -200 : ord[j - 1]->m_avg;
            if (a <= b) break;
            node_t *x = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = x;
        }
    for (int i = 0; i < k && i < max; i++) {
        node_t *n = ord[i];
        float bd;
        int b = best_bin(n, &bd);
        printf("N,%lu,%s,%02x:%02x:%02x:%02x:%02x:%02x,%s,%.0f,%.0f,%+.1f,%d,%+.1f,%lu%s\n", (unsigned long)t, n->ap ? "ap" : kname(n->kind),
               n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4], n->mac[5], n->name, n->m_avg, n->s_avg, n->d_last,
               b >= 0 ? b * 10 + 5 : -1, b >= 0 ? bd : NAN, (unsigned long)n->pairs, n == tgt ? ",TARGET" : "");
    }
}

static void set_mode(int m)
{
    if (m == mode) return;
    mode = m;
    xt_set_ble_only(m == MODE_BLE);
    printf("I,%lu,duo: mode %s\n", (unsigned long)now_ms(), m == MODE_BLE ? "BLE only" : "normal (Wi-Fi all channels + BLE 10%)");
    if (duo_role == ROLE_MASTER) link_send("C,%u,%d", xt_channel(), mode);
}

/* ======================= master ======================= */
static void master_wifi(const ev_t *e)
{
    node_t *n = node_get(e->a2, EV_WIFI, e->rssi);
    if (!n) return;
    uint8_t st = e->fc0 >> 4, t = (e->fc0 >> 2) & 3;
    if ((t == 0 && (st == 8 || st == 5)) || (t == 2 && (e->fc1 & 3) == 2)) n->ap = 1;
    if (t == 0 && (st == 8 || st == 5) && e->ssid_len > 0) strlcpy(n->name, e->ssid, sizeof(n->name));
    else if (t == 0 && st == 4 && e->ssid_len > 0 && strlen(n->name) == 6 && isxdigit((unsigned char)n->name[0]))
        snprintf(n->name, sizeof(n->name), "?%.15s", e->ssid);   /* probing phone: show what it looks for */
    push_m(n, e->rssi, now_ms());
}

static void master_rx(char *p)
{
    s_last_ms = now_ms();
    if ((p[0] == 'W' || p[0] == 'L') && p[1] == ',') {
        uint8_t m[6];
        int rssi;
        unsigned v[6];
        if (sscanf(p + 2, "%2x%2x%2x%2x%2x%2x,%d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &rssi) != 7) { crc_err++; return; }
        for (int i = 0; i < 6; i++) m[i] = v[i];
        s_frames_sec++;
        node_t *n = node_get(m, p[0] == 'L' ? EV_BLE : EV_WIFI, rssi);
        if (n) push_s(n, rssi, now_ms());
    } else if (p[0] == 'H') {
        unsigned long ms, boot;
        int ch, md;
        if (sscanf(p, "H,%lu,%d,%d,%lu", &ms, &ch, &md, &boot) == 4) {
            if (s_boot && boot != s_boot) printf("I,%lu,duo: slave rebooted\n", (unsigned long)now_ms());
            if (boot != s_boot) printf("I,%lu,duo: link to slave OK\n", (unsigned long)now_ms());
            s_ch = ch;
            s_mode = md;
            s_boot = boot;
        }
    }
}

static void master_hop(uint32_t t)
{
    static uint32_t t_hop;
    static int k, other = 13;
    static int cal_k;
    if (mode != MODE_NORMAL || t - t_hop < (cal_state == 1 ? CAL_DWELL_MS : DWELL_MS)) return;
    t_hop = t;
    int tc = xt_target_ch(), ch = 0;
    if (cal_state == 1) {                     /* calibrating: only busy channels, long dwell = many pairs */
        for (int i = 0; i < 13 && !ch; i++) {
            int c = (cal_k++ % 13) + 1;
            if (ch_seen[c] && t - ch_seen[c] < 60000) ch = c;
        }
    }
    if (ch) ;
    else if (!scan_on && tc) ch = tc;
    else if (tc && (k++ % 2) == 0) ch = tc;
    else {
        other = other % 13 + 1;
        if (other == tc) other = other % 13 + 1;
        ch = other;
    }
    if (ch != xt_channel()) xt_set_channel(ch);
    link_send("C,%d,%d", ch, mode);
}

static void master_second(uint32_t t)
{
    link_send("C,%u,%d", xt_channel(), mode);
    if (want_learn) {
        want_learn = false;
        uint8_t hs[6];
        bool has_hs = xt_target(hs);
        const char *bn = xt_ble_name();
        int k = 0, full = 0;
        for (int i = 0; i < NDEV; i++) {
            node_t *n = &nodes[i];
            if (!n->used || n->ign || t - n->last_ms > 30000) continue;
            if (has_hs && n->kind == EV_WIFI && !memcmp(n->mac, hs, 6)) continue;     /* never the test targets */
            if (n->kind == EV_BLE && bn[0] && ci_has(n->name, bn)) continue;
            if (xt_ignore_add(n->mac)) k++; else full++;
            if (n == tgt) tgt = NULL;
            n->used = 0;
        }
        xt_ignore_save();
        learned = k;
        learn_ms = t;
        printf("I,%lu,duo: learn: %d devices added to the ignore list%s (`ignore list`, `ignore clear`)\n", (unsigned long)t, k,
               full ? " - LIST FULL, some not added" : "");
    }
    if (want_clear) {
        want_clear = false;
        for (int i = 0; i < NDEV; i++) { memset(nodes[i].bsum, 0, sizeof(nodes[i].bsum)); memset(nodes[i].bn, 0, sizeof(nodes[i].bn)); }
        printf("I,%lu,duo: direction bins cleared\n", (unsigned long)t);
    }
    node_t *nt = pick_target();
    if (nt != tgt) {
        tgt = nt;
        if (tgt) printf("I,%lu,duo: target %s %s\n", (unsigned long)t, kname(tgt->kind), tgt->name);
    }
    int nw = 0, nb = 0;
    for (int i = 0; i < NDEV; i++)
        if (nodes[i].used && t - nodes[i].last_ms < 30000) { if (nodes[i].kind == EV_WIFI) nw++; else nb++; }
    float bd = NAN;
    int b = tgt ? best_bin(tgt, &bd) : -1;
    uint32_t age = !s_last_ms ? 999999 : (int32_t)(t - s_last_ms) < 0 ? 0 : t - s_last_ms;
    printf("X,%lu,master,%u,%d,%u,%.1f,%u,%.1f,%d,%+.1f,%.0f,%d,%+.1f,%lu,%d,%d,%lu,%s,%d,%d,%lu,%lu,%s\n", (unsigned long)t,
           xt_channel(), tgt != NULL, tgt ? tgt->cnt_m : 0, tgt ? tgt->m_avg : NAN, tgt ? tgt->cnt_s : 0,
           tgt ? tgt->s_avg : NAN, n_tdf, med_f(td_f, n_tdf), imu_present() ? imu_yaw : -1.0f, b >= 0 ? b * 10 + 5 : -1,
           b >= 0 ? bd : NAN, (unsigned long)age, s_ch, s_mode, (unsigned long)crc_err, mode == MODE_BLE ? "ble" : "normal",
           nw, nb, (unsigned long)s_frames_sec, (unsigned long)pairs_all_sec, tgt ? tgt->name : "-");
    static int k;
    if (want_dump) { want_dump = false; dump_nodes(NDEV); }
    else if (dv >= 1 && ++k % 5 == 0) dump_nodes(12);
    for (int i = 0; i < NDEV; i++) nodes[i].cnt_m = nodes[i].cnt_s = 0;
    n_tdf = 0;
    s_frames_sec = pairs_all_sec = 0;
}

/* ======================= slave ======================= */
static void slave_rx(char *p)
{
    m_last_ms = now_ms();
    if (p[0] != 'C') return;
    int ch, md;
    if (sscanf(p, "C,%d,%d", &ch, &md) != 2) return;
    if (md != mode) set_mode(md);
    if (mode == MODE_NORMAL && ch >= 1 && ch <= 13 && ch != xt_channel()) xt_set_channel(ch);
}

static void slave_second(uint32_t t)
{
    link_send("H,%lu,%u,%d,%lu", (unsigned long)t, xt_channel(), mode, (unsigned long)boot_id);
    uint32_t age = !m_last_ms ? 999999 : (int32_t)(t - m_last_ms) < 0 ? 0 : t - m_last_ms;
    printf("X,%lu,slave,%u,%s,%lu,%lu,%lu,%lu,%lu\n", (unsigned long)t, xt_channel(), mode == MODE_BLE ? "ble" : "normal",
           (unsigned long)sl_w, (unsigned long)sl_b, (unsigned long)sent, (unsigned long)age, (unsigned long)crc_err);
    static bool had_link;
    if (age < LINK_TIMEOUT && !had_link) printf("I,%lu,duo: link to master OK\n", (unsigned long)t);
    if (age >= LINK_TIMEOUT && had_link) printf("I,%lu,duo: link to master LOST (check D6/D7 crossed + GND)\n", (unsigned long)t);
    had_link = age < LINK_TIMEOUT;
    sl_w = sl_b = sent = 0;
}

/* ======================= hooks from main.c ======================= */
void duo_wifi(const ev_t *e)
{
    if (duo_role == ROLE_NONE) return;
    if ((e->fc1 & 0x08) || (e->a2[0] & 0x01)) return;      /* retries, multicast transmitter */
    if (((e->fc0 >> 2) & 3) == 1) return;                 /* control frames */
    if (duo_role == ROLE_MASTER) {
        if (e->ch >= 1 && e->ch <= 13) ch_seen[e->ch] = now_ms();
        master_wifi(e);
        return;
    }
    sl_w++;
    if (e->rssi < -95) return;
    link_send("W,%02x%02x%02x%02x%02x%02x,%d", e->a2[0], e->a2[1], e->a2[2], e->a2[3], e->a2[4], e->a2[5], e->rssi);
    sent++;
}

void duo_ble(const ev_t *e, const char *name)
{
    if (duo_role == ROLE_NONE) return;
    if (duo_role == ROLE_MASTER) {
        node_t *n = node_get(e->a2, EV_BLE, e->rssi);
        if (!n) return;
        if (name && name[0]) strlcpy(n->name, name, sizeof(n->name));
        push_m(n, e->rssi, now_ms());
        return;
    }
    sl_b++;
    link_send("L,%02x%02x%02x%02x%02x%02x,%d", e->a2[0], e->a2[1], e->a2[2], e->a2[3], e->a2[4], e->a2[5], e->rssi);
    sent++;
}

void duo_button(void) { want_toggle = true; }
void duo_learn(void) { want_learn = true; }
void duo_calibrate(void) { want_cal = true; }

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

static void cal_save(void)
{
    nvs_handle_t h;
    float b[2] = {beep_thr, wifi_mul};
    if (nvs_open("xt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "ref", (const float *)&offset_db, sizeof(float));
    nvs_set_blob(h, "thr3", b, sizeof(b));       /* new key: thresholds saved by older builds are not used */
    nvs_commit(h);
    nvs_close(h);
}

static void cal_load(void)
{
    nvs_handle_t h;
    float b[2], r;
    size_t sz = sizeof(r);
    if (nvs_open("xt", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "ref", &r, &sz) == ESP_OK && sz == sizeof(r) && isfinite(r)) offset_db = r;
    else if (sz = sizeof(b), nvs_get_blob(h, "cal", b, &sz) == ESP_OK && sz == sizeof(b) && isfinite(b[0]))
        offset_db = b[0];                        /* older build: keep its reference, drop its threshold */
    sz = sizeof(b);
    if (nvs_get_blob(h, "thr3", b, &sz) == ESP_OK && sz == sizeof(b) && isfinite(b[0]) && isfinite(b[1]) && b[1] > 0) {
        beep_thr = b[0];
        wifi_mul = b[1];
    }
    printf("I,%lu,duo: reference %+.1f dB, beep threshold BLE %.1f dB, Wi-Fi %.1f dB (x%.2f)\n", (unsigned long)now_ms(),
           offset_db, beep_thr, beep_thr * wifi_mul, wifi_mul);
    nvs_close(h);
}

static void cal_poll(uint32_t t)
{
    if (want_cal) {
        want_cal = false;
        cal_state = 1;
        cal_n = 0;
        cal_t0 = t;
        printf("I,%lu,duo: calibration started: point the antenna at the sky for %d s\n", (unsigned long)t, CAL_MS / 1000);
    }
    if (cal_state != 1 || t - cal_t0 < CAL_MS || (cal_n < CAL_MIN && t - cal_t0 < CAL_MAX_MS)) return;
    cal_done_ms = t;
    if (cal_n < 15) {
        cal_state = 3;
        printf("I,%lu,duo: calibration FAILED: only %d samples (no devices heard by both boards), old values kept\n", (unsigned long)t, cal_n);
    } else {
        qsort(cal_buf, cal_n, sizeof(float), cmp_f);
        float med = cal_buf[cal_n / 2];
        cal_p90 = cal_buf[cal_n * 9 / 10];
        offset_db = med;                      /* threshold stays (beep at +3 on the screen) */
        cal_state = 2;
        cal_save();
        want_clear = true;                    /* direction bins were built with the old reference */
        printf("I,%lu,duo: calibration OK: %d samples, reference %+.1f dB, p90 %+.1f (noise), beep threshold BLE %.1f dB, Wi-Fi %.1f dB (saved)\n",
               (unsigned long)t, cal_n, med, cal_p90, beep_thr, beep_thr * wifi_mul);
    }
    for (int i = 0; i < NDEV; i++)            /* drop the ignore-list devices let in for the calibration */
        if (nodes[i].used && nodes[i].ign) { if (&nodes[i] == tgt) tgt = NULL; nodes[i].used = 0; }
}

void duo_poll(uint32_t t)
{
    if (duo_role == ROLE_NONE) return;
    static char line[128];
    static int n;
    static uint8_t b[512];
    int got;
    while ((got = uart_read_bytes(LINK_UART, b, sizeof(b), 0)) > 0)
        for (int i = 0; i < got; i++) {
            char c = b[i];
            if (c == '\n' || c == '\r') {
                if (n) { line[n] = 0; rx_line(line); n = 0; }
            } else if (c >= 32 && c < 127 && n < (int)sizeof(line) - 1) line[n++] = c;
            else n = 0;                    /* binary garbage (boot log of the other board) */
        }
    if (duo_role == ROLE_MASTER) {
        if (want_toggle) { want_toggle = false; set_mode(mode == MODE_BLE ? MODE_NORMAL : MODE_BLE); }
        if (want_mode >= 0) { set_mode(want_mode); want_mode = -1; }
        master_hop(t);
        cal_poll(t);
        static uint32_t t_pair;
        if (t - t_pair >= PAIR_MS) { t_pair = t; pair_tick(t); build_view(t); }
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
        printf("I,%lu,duo role=%s mode=%s scan=%d v=%d offset=%.1f mirror=%d crc_err=%lu\n", (unsigned long)now_ms(),
               duo_role_name(), mode == MODE_BLE ? "ble" : "normal", scan_on, dv, offset_db, mirror, (unsigned long)crc_err);
        return;
    }
    if (!strcmp(argv[1], "v") && argc > 2) dv = atoi(argv[2]);
    else if (!strcmp(argv[1], "offset") && argc > 2) { offset_db = atof(argv[2]); cal_save(); }
    else if (!strcmp(argv[1], "clear")) want_clear = true;
    else if (!strcmp(argv[1], "mirror")) mirror = -mirror;
    else if (!strcmp(argv[1], "dev")) { want_dump = true; return; }
    else if (!strcmp(argv[1], "scan") && argc > 2) scan_on = !strcmp(argv[2], "on");
    else if (!strcmp(argv[1], "learn")) { want_learn = true; return; }
    else if (!strcmp(argv[1], "cal")) { want_cal = true; return; }
    else if (!strcmp(argv[1], "thr") && argc > 2) { beep_thr = atof(argv[2]); cal_save(); }
    else if (!strcmp(argv[1], "wifimul") && argc > 2 && atof(argv[2]) > 0) { wifi_mul = atof(argv[2]); cal_save(); }
    else if (!strcmp(argv[1], "aps") && argc > 2) hide_aps = strcmp(argv[2], "show") != 0;
    else if (!strcmp(argv[1], "mode") && argc > 2) { want_mode = !strcmp(argv[2], "ble") ? MODE_BLE : MODE_NORMAL; return; }
    else { printf("E,duo [v 0|1] [offset <dB>] [clear] [mirror] [dev] [scan on|off] [mode ble|normal] [learn] [cal] [thr <dB>] [wifimul <x>] [aps hide|show]\n"); return; }
    printf("I,%lu,duo v=%d offset=%.1f thr_ble=%.1f thr_wifi=%.1f (x%.2f) mirror=%d scan=%d aps=%s\n", (unsigned long)now_ms(), dv, offset_db, beep_thr, beep_thr * wifi_mul, wifi_mul, mirror, scan_on, hide_aps ? "hide" : "show");
}

void duo_init(void)
{
    if (duo_role == ROLE_NONE) return;
    view_mx = xSemaphoreCreateMutex();
    boot_id = esp_random() % 100000;
    uart_config_t c = {.baud_rate = LINK_BAUD, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    if (uart_driver_install(LINK_UART, 8192, 8192, 0, NULL, 0) != ESP_OK || uart_param_config(LINK_UART, &c) != ESP_OK ||
        uart_set_pin(LINK_UART, LINK_TX, LINK_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        printf("E,duo: uart init failed\n");
        return;
    }
    gpio_pullup_en(LINK_RX);
    if (duo_role == ROLE_MASTER) cal_load();
    printf("I,%lu,duo: role %s, link UART D6 TX / D7 RX %d baud\n", (unsigned long)now_ms(), duo_role_name(), LINK_BAUD);
    if (duo_role == ROLE_MASTER)
        printf("# D,ms,kind,name,m_med,s_med,diff,yaw\n"
               "# N,ms,kind,mac,name,m_avg,s_avg,diff,best_deg,best_diff,pairs\n"
               "# X,ms,master,ch,tgt_ok,m_n,m_avg,s_n,s_avg,pairs,diff_med,yaw,best_deg,best_diff,link_age_ms,s_ch,s_mode,"
               "crc_err,mode,n_wifi,n_ble,slave_frames,pairs_all,target\n");
    else
        printf("# X,ms,slave,ch,mode,wifi_frames,ble_frames,sent,master_age_ms,crc_err\n");
}
