/* XIAO ESP32S3 detection test firmware (bhl-project, tests T1-T6 of KB note r12).
 *
 * One board, modes switched from the USB serial console (type `help`):
 *   sniff  - promiscuous sniffer on one channel, target = hotspot BSSID (auto-lock on SSID OFIARA_TEST)  T1/T2/T6
 *   probe  - sniffer + probe-request tracking, random-MAC stats, ignore list                           T3
 *   ap     - SoftAP SOS_RATOWNICY + captive portal + sniffer, auto-lock on the phone that joins           T4
 *   ble on - passive BLE scan, alone or together with any Wi-Fi mode (coexistence)                     T5
 *   meas   - median/IQR of N target frames for reflector tuning                                        T6
 *
 * Output: one CSV-ish line per event, first field = record type (see README.md).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_wifi.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include <stdarg.h>
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "ping/ping_sock.h"
#include "lwip/ip_addr.h"
#include "common.h"

#define LED_GPIO      21        /* XIAO user LED, active low */
#define MAX_WIN       1024      /* RSSI samples kept per 1 s window */
#define MAX_MACS      512       /* probe-mode session table */
#define MAX_IGNORE    128
#define MAX_MEAS      500

QueueHandle_t evq;
volatile uint32_t evq_drops;

enum { M_OFF, M_SNIFF, M_PROBE, M_AP };
static const char *MODE_NAME[] = {"off", "sniff", "probe", "ap"};

/* ---- config (written by console task, read by processing task) ---- */
static volatile int mode = M_OFF;
static volatile uint8_t cur_ch = 6;
static volatile bool hopping;
static char tgt_ssid[33] = "OFIARA_TEST";
static char ap_ssid[33] = "SOS_RATOWNICY";
static char ble_name[33] = "OFIARA";
static uint8_t target[6];
static volatile bool target_set;
static volatile bool ap_autolock = true;
static volatile int verbose = 1;          /* 0 stats only, 1 + target lines, 2 + every frame/advert */
static volatile int rssi_min = -127;      /* line filter for v2 and probe P lines */
static uint8_t ignore_list[MAX_IGNORE][6];
static int n_ignore;
static bool wifi_started;

/* ---- measurement (T6) ---- */
static volatile bool meas_active;
static char meas_label[24];
static int meas_n, meas_got;
static int8_t meas_buf[MAX_MEAS];
static uint32_t meas_t0;

/* ---- per-second stats (processing task only) ---- */
typedef struct {
    uint32_t wifi, mgmt, data, tgt, tgt_gaps, tgt_dups, ble, ble_tgt, probes;
    int n_rssi, n_ble_rssi;
    int8_t rssi[MAX_WIN], ble_rssi[MAX_WIN];
} win_t;
static win_t win;

/* ---- probe-mode session table (T3) ---- */
typedef struct {
    uint8_t mac[6];
    uint32_t first, last, count;
    int8_t max_rssi;
    uint32_t win_id;
    char ssid[33];
} macent_t;
static macent_t macs[MAX_MACS];
static int n_macs, macs_overflow;
static uint32_t win10_id = 1, win10_t0, win10_probes;

static int last_seq[2] = {-1, -1};     /* target seq, mgmt / data */

uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void mac_str(const uint8_t *m, char *s)
{
    sprintf(s, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static bool mac_parse(const char *s, uint8_t *m)
{
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) m[i] = v[i];
    return true;
}

static bool ignored(const uint8_t *m)
{
    for (int i = 0; i < n_ignore; i++)
        if (!memcmp(ignore_list[i], m, 6)) return true;
    return false;
}

static void led(bool on) { gpio_set_level(LED_GPIO, on ? 0 : 1); }

/* ======================= sniffer callback (Wi-Fi task, keep it short) ======================= */
static void sniff_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *p = buf;
    const uint8_t *d = p->payload;
    uint16_t len = p->rx_ctrl.sig_len;
    if (len < 24) return;
    ev_t e;
    e.kind = EV_WIFI;
    e.ms = now_ms();
    e.rssi = p->rx_ctrl.rssi;
    e.ch = p->rx_ctrl.channel;
    e.fc0 = d[0];
    e.fc1 = d[1];
    e.len = len;
    memcpy(e.a1, d + 4, 6);
    memcpy(e.a2, d + 10, 6);
    memcpy(e.a3, d + 16, 6);
    e.seq = (uint16_t)(d[22] | (d[23] << 8)) >> 4;
    e.ssid_len = -1;
    e.ds_ch = 0;
    if (type == WIFI_PKT_MGMT) {
        uint8_t st = d[0] >> 4;
        int ie = (st == 8 || st == 5) ? 36 : (st == 4 ? 24 : -1);   /* beacon/probe resp : probe req */
        int end = len - 4;                                           /* sig_len includes FCS */
        /* walk the IEs: 0 = SSID, 3 = DS Parameter Set (the AP's real channel; a strong AP is
         * also heard on neighbouring channels, so rx_ctrl.channel alone is misleading) */
        while (ie > 0 && ie + 2 <= end) {
            uint8_t id = d[ie], l = d[ie + 1];
            if (ie + 2 + l > end) break;
            if (id == 0 && l <= 32 && e.ssid_len < 0) {
                memcpy(e.ssid, d + ie + 2, l);
                e.ssid[l] = 0;
                e.ssid_len = l;
            } else if (id == 3 && l == 1) {
                e.ds_ch = d[ie + 2];
                break;
            }
            ie += 2 + l;
        }
    }
    if (xQueueSend(evq, &e, 0) != pdTRUE) evq_drops++;
}

/* ======================= stats helpers ======================= */
static int cmp_i8(const void *a, const void *b) { return *(const int8_t *)a - *(const int8_t *)b; }

/* sorts in place; returns median, p25, p75 */
static void pct(int8_t *v, int n, int *med, int *p25, int *p75)
{
    if (n == 0) { *med = *p25 = *p75 = 0; return; }
    qsort(v, n, 1, cmp_i8);
    *med = v[n / 2];
    *p25 = v[n / 4];
    *p75 = v[(3 * n) / 4];
}

/* ---- AP-side ping of the target station: a power-saving phone must wake up to answer,
 *      so every reply is a frame we can measure even when nobody touches the phone ---- */
static esp_ip4_addr_t sta_ip;
static volatile bool sta_ip_valid;
static volatile int ping_ms;                 /* 0 = off */
static esp_ping_handle_t ping_h;
static volatile uint32_t ping_ok, ping_to, ping_rtt_sum;

static void ping_success(esp_ping_handle_t h, void *a)
{
    uint32_t t = 0;
    esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof(t));
    ping_ok++;
    ping_rtt_sum += t;
}
static void ping_timeout(esp_ping_handle_t h, void *a) { ping_to++; }

static void ping_stop(void)
{
    if (ping_h) {
        esp_ping_stop(ping_h);
        esp_ping_delete_session(ping_h);
        ping_h = NULL;
    }
}

static void ping_restart(void)
{
    ping_stop();
    if (!ping_ms || !sta_ip_valid || mode != M_AP) return;
    esp_ping_config_t c = ESP_PING_DEFAULT_CONFIG();
    c.count = ESP_PING_COUNT_INFINITE;
    c.interval_ms = ping_ms;
    c.timeout_ms = ping_ms;               /* late replies still produce frames; they just count as timeouts */
    c.data_size = 16;
    IP_ADDR4(&c.target_addr, esp_ip4_addr1_16(&sta_ip), esp_ip4_addr2_16(&sta_ip), esp_ip4_addr3_16(&sta_ip),
             esp_ip4_addr4_16(&sta_ip));
    esp_ping_callbacks_t cb = {.on_ping_success = ping_success, .on_ping_timeout = ping_timeout};
    if (esp_ping_new_session(&c, &cb, &ping_h) == ESP_OK && esp_ping_start(ping_h) == ESP_OK)
        printf("I,%lu,pinging " IPSTR " every %d ms\n", (unsigned long)now_ms(), IP2STR(&sta_ip), ping_ms);
    else
        printf("E,ping start failed\n");
}

static void print_s_header(void)
{
    printf("# S,ms,mode,ch,wifi_fps,mgmt,data,tgt_fps,tgt_med,tgt_p25,tgt_p75,tgt_seq_gaps,tgt_dups,"
           "ble_aps,ble_tgt_aps,ble_tgt_med,http_hits,http_pings,qdrops,heap,ping_ok,ping_timeout,ping_rtt_ms\n");
}

static void flush_window(void)
{
    static uint32_t last_drops, last_hits, last_pings, last_pok, last_pto, last_rtt;
    int med = 0, p25 = 0, p75 = 0, bmed = 0, b25, b75;
    pct(win.rssi, win.n_rssi, &med, &p25, &p75);
    pct(win.ble_rssi, win.n_ble_rssi, &bmed, &b25, &b75);
    uint32_t dr = evq_drops, hh = http_hits, hp = http_pings, pok = ping_ok, pto = ping_to, prt = ping_rtt_sum;
    uint32_t dok = pok - last_pok;
    printf("S,%lu,%s%s,%u,%lu,%lu,%lu,%lu,%d,%d,%d,%lu,%lu,%lu,%lu,%d,%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
           (unsigned long)now_ms(), MODE_NAME[mode], ble_scan_running() ? "+ble" : "", cur_ch,
           (unsigned long)win.wifi, (unsigned long)win.mgmt, (unsigned long)win.data, (unsigned long)win.tgt,
           med, p25, p75, (unsigned long)win.tgt_gaps, (unsigned long)win.tgt_dups,
           (unsigned long)win.ble, (unsigned long)win.ble_tgt, bmed,
           (unsigned long)(hh - last_hits), (unsigned long)(hp - last_pings), (unsigned long)(dr - last_drops),
           (unsigned long)esp_get_free_heap_size(), (unsigned long)dok, (unsigned long)(pto - last_pto),
           (unsigned long)(dok ? (prt - last_rtt) / dok : 0));
    last_drops = dr; last_hits = hh; last_pings = hp; last_pok = pok; last_pto = pto; last_rtt = prt;
    memset(&win, 0, sizeof(win));
}

static void flush_probe_window(void)
{
    int uniq = 0, rnd = 0;
    for (int i = 0; i < n_macs; i++)
        if (macs[i].win_id == win10_id) { uniq++; if (macs[i].mac[0] & 0x02) rnd++; }
    printf("U,%lu,%lu,%d,%d,%d,%lu,%d,%d\n", (unsigned long)now_ms(), (unsigned long)(now_ms() - win10_t0),
           uniq, rnd, uniq - rnd, (unsigned long)win10_probes, n_macs, macs_overflow);
    win10_id++;
    win10_t0 = now_ms();
    win10_probes = 0;
}

static void meas_add(int8_t rssi)
{
    if (!meas_active) return;
    meas_buf[meas_got++] = rssi;
    if (meas_got >= meas_n) {
        int med, p25, p75;
        pct(meas_buf, meas_got, &med, &p25, &p75);
        printf("M,%lu,%s,%d,%d,%d,%d,%d,%d,%lu,%.1f\n", (unsigned long)now_ms(), meas_label, meas_got, med, p25, p75,
               meas_buf[0], meas_buf[meas_got - 1], (unsigned long)(now_ms() - meas_t0), imu_present() ? imu_yaw : -1.0f);
        meas_active = false;
    }
}

/* ======================= reflector tuning (gain test) =======================
 * G line every tune_period ms: median RSSI of the target over the last tune_win ms and gain vs a baseline.
 * Lines also go to the hardware UART (D6 = GPIO43 TX, 115200 8N1), so a USB-UART adapter can read them too. */
#define TUNE_RING 512
static struct { uint32_t ms; int8_t r; } tring[TUNE_RING];
static int tring_n, tring_i;
static volatile bool tune_on;
static volatile int tune_win = 2000, tune_period = 500;
static volatile bool tune_base_set, tune_base_req;
static volatile float tune_base;
static bool uart_ok;

static void uart_mirror_init(void)
{
    uart_config_t c = {.baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    if (uart_driver_install(UART_NUM_1, 1024, 2048, 0, NULL, 0) == ESP_OK && uart_param_config(UART_NUM_1, &c) == ESP_OK &&
        uart_set_pin(UART_NUM_1, 43, 44, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK)
        uart_ok = true;
}

/* print to the USB console and mirror to the hardware UART */
static void out(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(b)) n = sizeof(b) - 1;
    fputs(b, stdout);
    if (uart_ok) uart_write_bytes(UART_NUM_1, b, n);
}

static void tune_push(int8_t r)
{
    tring[tring_i].ms = now_ms();
    tring[tring_i].r = r;
    tring_i = (tring_i + 1) % TUNE_RING;
    if (tring_n < TUNE_RING) tring_n++;
}

static void tune_report(void)
{
    static int8_t v[TUNE_RING];
    uint32_t t = now_ms();
    int n = 0;
    for (int k = 0; k < tring_n; k++) {
        int i = (tring_i - 1 - k + TUNE_RING) % TUNE_RING;
        if (t - tring[i].ms > (uint32_t)tune_win) break;
        v[n++] = tring[i].r;
    }
    if (n == 0) {
        out("G,%lu,0,nan,nan,nan,nan,%s,ch%u%s\n", (unsigned long)t, tune_base_set ? "base" : "nobase", cur_ch,
            target_set ? " (no frames from target)" : (hopping ? " (searching hotspot)" : " (no target)"));
        return;
    }
    qsort(v, n, 1, cmp_i8);
    /* median as float (mean of the two middle values) for 0.5 dB resolution */
    float med = (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0f;
    if (tune_base_req) {
        tune_base = med;
        tune_base_set = true;
        tune_base_req = false;
        out("I,%lu,tune baseline = %.1f dBm (n=%d)\n", (unsigned long)t, med, n);
    }
    char g[16] = "nan";
    if (tune_base_set) snprintf(g, sizeof(g), "%+.1f", med - tune_base);
    out("G,%lu,%d,%.1f,%d,%d,%s,%.1f,ch%u\n", (unsigned long)t, n, med, v[n / 4], v[(3 * n) / 4], g,
        tune_base_set ? tune_base : 0.0f, cur_ch);
}

static void set_target(const uint8_t *m, const char *why);
static void wifi_apply(int m);
static volatile uint8_t tgt_ch;

/* ---- helpers for duo.c (all called from the processing task) ---- */
uint8_t xt_channel(void) { return cur_ch; }
bool xt_hopping(void) { return hopping; }
uint8_t xt_target_ch(void) { return target_set ? tgt_ch : 0; }
const char *xt_ble_name(void) { return ble_name; }
void xt_set_channel(uint8_t ch)
{
    hopping = false;
    cur_ch = ch;
    if (mode != M_OFF) esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
}
void xt_set_ble_only(bool on)
{
    if (on) {
        wifi_apply(M_OFF);
        ble_scan_params(60, 60);      /* continuous */
    } else {
        wifi_apply(M_SNIFF);
        ble_scan_params(100, 10);     /* 10 % duty: Wi-Fi keeps most of the radio time */
    }
    ble_scan_enable(true);
}
bool xt_target(uint8_t *mac) { if (target_set) memcpy(mac, target, 6); return target_set; }
void xt_follow(uint8_t ch, const uint8_t *mac)
{
    if (hopping || ch != cur_ch) {
        hopping = false;
        cur_ch = ch;
        esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
        printf("I,%lu,following master: ch %u\n", (unsigned long)now_ms(), cur_ch);
    }
    if (mac && (!target_set || memcmp(mac, target, 6))) set_target(mac, "from master");
}

static void set_target(const uint8_t *m, const char *why)
{
    char s[18];
    memcpy(target, m, 6);
    target_set = true;
    last_seq[0] = last_seq[1] = -1;
    mac_str(m, s);
    printf("I,%lu,target locked %s (%s)\n", (unsigned long)now_ms(), s, why);
}

/* ======================= event processing ======================= */
static const char *ftype(uint8_t fc0)
{
    uint8_t t = (fc0 >> 2) & 3, st = fc0 >> 4;
    if (t == 0) {
        switch (st) {
        case 8: return "BCN";
        case 4: return "PRQ";
        case 5: return "PRS";
        case 0: return "ASQ";
        case 11: return "AUTH";
        case 13: return "ACT";
        default: return "MGT";
        }
    }
    if (t == 2) return (st & 0x8) ? "QOS" : "DATA";
    return "CTL";
}

static void handle_wifi(const ev_t *e)
{
    uint8_t t = (e->fc0 >> 2) & 3, st = e->fc0 >> 4;
    char m[18];
    win.wifi++;
    if (t == 0) win.mgmt++; else if (t == 2) win.data++;
    duo_wifi(e);

    /* hotspot auto-lock / channel finder */
    if (t == 0 && st == 8 && e->ssid_len >= 0 && !strcmp(e->ssid, tgt_ssid)) {
        uint8_t real = (e->ds_ch >= 1 && e->ds_ch <= 13) ? e->ds_ch : e->ch;
        tgt_ch = real;
        if (duo_role != ROLE_NONE) {
            /* two-board scanner: the master hops on its own schedule, only remember the hotspot */
        } else if (hopping) {
            hopping = false;
            cur_ch = real;
            esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
            printf("I,%lu,found '%s' on ch %u (heard while on ch %u), hopping stopped\n", (unsigned long)now_ms(),
                   tgt_ssid, real, e->ch);
        } else if (real != cur_ch && mode != M_AP) {
            static uint32_t warned;
            static bool warned_once;
            if (!warned_once || now_ms() - warned > 10000) {
                warned_once = true;
                warned = now_ms();
                printf("I,%lu,WARNING '%s' is on ch %u but we listen on ch %u (only leakage heard): run find or ch %u\n",
                       (unsigned long)now_ms(), tgt_ssid, real, cur_ch, real);
            }
        }
        if (!target_set && mode != M_AP) set_target(e->a2, "beacon SSID match");
    }

    bool is_tgt = target_set && !memcmp(e->a2, target, 6);
    if (is_tgt) {
        win.tgt++;
        if (win.n_rssi < MAX_WIN) win.rssi[win.n_rssi++] = e->rssi;
        int cls = (t == 2);
        if (e->fc1 & 0x08) win.tgt_dups++;                       /* retry bit */
        else if (last_seq[cls] >= 0) {
            int dlt = (e->seq - last_seq[cls]) & 0xFFF;
            if (dlt == 0) win.tgt_dups++;
            else if (dlt < 256) win.tgt_gaps += dlt - 1;
        }
        if (!(e->fc1 & 0x08)) last_seq[cls] = e->seq;
        meas_add(e->rssi);
        tune_push(e->rssi);
        static bool l;
        led(l = !l);
    }

    if (mode == M_PROBE && t == 0 && st == 4 && !ignored(e->a2)) {
        win.probes++;
        win10_probes++;
        int i;
        for (i = 0; i < n_macs && memcmp(macs[i].mac, e->a2, 6); i++) {}
        if (i == n_macs) {
            if (n_macs < MAX_MACS) {
                macent_t *x = &macs[n_macs++];
                memset(x, 0, sizeof(*x));
                memcpy(x->mac, e->a2, 6);
                x->first = e->ms;
                x->max_rssi = -127;
            } else { macs_overflow++; i = -1; }
        }
        if (i >= 0) {
            macent_t *x = &macs[i];
            x->last = e->ms;
            x->count++;
            x->win_id = win10_id;
            if (e->rssi > x->max_rssi) x->max_rssi = e->rssi;
            if (e->ssid_len > 0) strcpy(x->ssid, e->ssid);
        }
        if (e->rssi >= rssi_min) {
            mac_str(e->a2, m);
            printf("P,%lu,%s,%d,%d,%u,%u,%s\n", (unsigned long)e->ms, m, (e->a2[0] & 0x02) ? 1 : 0, e->rssi, e->ch,
                   e->seq, e->ssid_len > 0 ? e->ssid : "");
        }
        return;
    }

    if ((is_tgt && verbose >= 1) || (verbose >= 2 && e->rssi >= rssi_min && !ignored(e->a2))) {
        mac_str(e->a2, m);
        printf("F,%lu,%s,%s,%u,%d,%u,%s,%u,%u,%.1f\n", (unsigned long)e->ms, ftype(e->fc0), m, e->seq, e->rssi, e->ch,
               e->ssid_len > 0 ? e->ssid : "", e->ds_ch, e->len, imu_present() ? imu_yaw : -1.0f);
    }
}

/* BLE device table: remembers the name per address, because with active scan the name usually comes only
 * in the scan response, while the normal adverts from the same address carry no name. */
#define MAX_BLE 256
typedef struct {
    uint8_t addr[6], type;
    int8_t max_rssi, last_rssi;
    uint32_t count, last_ms;
    char name[33];
} bledev_t;
static bledev_t bledevs[MAX_BLE];
static int n_bledevs;

static bool ci_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return true;
    return false;
}

static void handle_ble(const ev_t *e)
{
    win.ble++;
    if (ignored(e->a2)) return;
    bledev_t *d = NULL;
    for (int i = 0; i < n_bledevs; i++)
        if (!memcmp(bledevs[i].addr, e->a2, 6)) { d = &bledevs[i]; break; }
    if (!d) {
        if (n_bledevs < MAX_BLE) d = &bledevs[n_bledevs++];
        else {                                    /* full: evict least recently seen, unnamed first */
            d = &bledevs[0];
            for (int i = 1; i < MAX_BLE; i++) {
                bledev_t *c = &bledevs[i];
                bool cn = c->name[0] != 0, dn = d->name[0] != 0;
                if ((!cn && dn) || (cn == dn && c->last_ms < d->last_ms)) d = c;
            }
        }
        memset(d, 0, sizeof(*d));
        memcpy(d->addr, e->a2, 6);
        d->type = e->a1[0];
        d->max_rssi = -127;
    }
    if (d) {
        d->count++;
        d->last_rssi = e->rssi;
        d->last_ms = e->ms;
        if (e->rssi > d->max_rssi) d->max_rssi = e->rssi;
        if (e->ssid_len > 0) strcpy(d->name, e->ssid);
    }
    const char *name = (d && d->name[0]) ? d->name : (e->ssid_len > 0 ? e->ssid : "");
    duo_ble(e, name);
    bool is_tgt = ble_name[0] && name[0] && ci_contains(name, ble_name);
    if (is_tgt) {
        win.ble_tgt++;
        if (win.n_ble_rssi < MAX_WIN) win.ble_rssi[win.n_ble_rssi++] = e->rssi;
        if (!target_set) meas_add(e->rssi);       /* meas uses BLE when no Wi-Fi target is set */
        static bool l;
        led(l = !l);
    }
    if ((is_tgt && verbose >= 1) || (verbose >= 2 && e->rssi >= rssi_min)) {
        char m[18];
        mac_str(e->a2, m);
        printf("B,%lu,%s,%u,%d,%s\n", (unsigned long)e->ms, m, e->a1[0], e->rssi, name);
    }
}

static void cmd_bletop(int n)
{
    static uint8_t idx[MAX_BLE];
    int k = n_bledevs;
    for (int i = 0; i < k; i++) idx[i] = i;
    for (int i = 1; i < k; i++) {             /* insertion sort by max_rssi desc */
        uint8_t v = idx[i];
        int j = i - 1;
        while (j >= 0 && bledevs[idx[j]].max_rssi < bledevs[v].max_rssi) { idx[j + 1] = idx[j]; j--; }
        idx[j + 1] = v;
    }
    uint32_t t = now_ms();
    printf("# BT,addr,addr_type,max_rssi,last_rssi,count,last_seen_s_ago,name\n");
    for (int i = 0; i < k && i < n; i++) {
        bledev_t *d = &bledevs[idx[i]];
        char m[18];
        mac_str(d->addr, m);
        printf("BT,%s,%u,%d,%d,%lu,%lu,%s\n", m, d->type, d->max_rssi, d->last_rssi, (unsigned long)d->count,
               (unsigned long)((t - d->last_ms) / 1000), d->name);
    }
    printf("I,%lu,%d ble devices in table (max %d)\n", (unsigned long)t, n_bledevs, MAX_BLE);
}

static void proc_task(void *arg)
{
    uint32_t t_win = now_ms(), t_hop = now_ms();
    ev_t e;
    for (;;) {
        if (xQueueReceive(evq, &e, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (e.kind == EV_WIFI) handle_wifi(&e);
            else handle_ble(&e);
        }
        uint32_t t = now_ms();
        if (hopping && t - t_hop >= 150) {
            t_hop = t;
            cur_ch = cur_ch % 13 + 1;
            esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
        }
        static uint32_t t_tune;
        if (tune_on && t - t_tune >= (uint32_t)tune_period) { t_tune = t; tune_report(); }
        if (t - t_win >= 1000) {
            t_win = t;
            if (tune_on || duo_role) memset(&win, 0, sizeof(win));   /* tune / duo: own lines only */
            else if (mode != M_OFF || ble_scan_running()) flush_window();
            else memset(&win, 0, sizeof(win));
        }
        if (mode == M_PROBE && t - win10_t0 >= 10000) flush_probe_window();
        duo_poll(t);
    }
}

/* ======================= Wi-Fi mode switching ======================= */
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    char m[18];
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *ev = data;
        mac_str(ev->mac, m);
        printf("I,%lu,station joined %s aid=%u%s\n", (unsigned long)now_ms(), m, ev->aid,
               (ev->mac[0] & 0x02) ? " (RANDOM/private MAC!)" : "");
        if (ap_autolock) {
            set_target(ev->mac, "joined SoftAP");
            sta_ip_valid = false;
            ping_stop();
        }
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *ev = data;
        mac_str(ev->mac, m);
        printf("I,%lu,station left %s reason=%u\n", (unsigned long)now_ms(), m, ev->reason);
    }
}

static void ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id != IP_EVENT_ASSIGNED_IP_TO_CLIENT) return;
    ip_event_assigned_ip_to_client_t *e = data;
    char m[18];
    mac_str(e->mac, m);
    printf("I,%lu,dhcp %s -> " IPSTR "\n", (unsigned long)now_ms(), m, IP2STR(&e->ip));
    if (target_set && !memcmp(e->mac, target, 6)) {
        sta_ip = e->ip;
        sta_ip_valid = true;
        ping_restart();
    }
}

static void wifi_apply(int m)
{
    ping_stop();
    sta_ip_valid = false;
    esp_wifi_set_promiscuous(false);
    hopping = false;
    if (wifi_started) { esp_wifi_stop(); wifi_started = false; }
    mode = M_OFF;
    if (m == M_OFF) { printf("I,%lu,wifi off\n", (unsigned long)now_ms()); return; }

    if (m == M_AP) {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        wifi_config_t c = {0};
        strlcpy((char *)c.ap.ssid, ap_ssid, sizeof(c.ap.ssid));
        c.ap.ssid_len = strlen(ap_ssid);
        c.ap.channel = cur_ch;
        c.ap.authmode = WIFI_AUTH_OPEN;
        c.ap.max_connection = 4;
        c.ap.beacon_interval = 100;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &c));
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_started = true;
    wifi_promiscuous_filter_t f = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA};
    esp_wifi_set_promiscuous_filter(&f);
    esp_wifi_set_promiscuous_rx_cb(sniff_cb);
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    if (m != M_AP) esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
    if (m == M_AP) {
        portal_start();
        uint8_t bssid[6];
        int8_t txp = 0;
        char bs[18];
        esp_wifi_get_mac(WIFI_IF_AP, bssid);
        esp_wifi_get_max_tx_power(&txp);
        mac_str(bssid, bs);
        printf("I,%lu,ap bssid %s max_tx_power %.2f dBm\n", (unsigned long)now_ms(), bs, txp * 0.25f);
    }
    if (m == M_PROBE) { win10_id++; win10_t0 = now_ms(); win10_probes = 0; }
    mode = m;
    printf("I,%lu,mode %s ch %u%s%s\n", (unsigned long)now_ms(), MODE_NAME[m], cur_ch,
           m == M_AP ? " ssid " : "", m == M_AP ? ap_ssid : "");
    if (m == M_PROBE) printf("# P,ms,addr2,random,rssi,ch,seq,ssid | U,ms,win_ms,unique,random,global,probes,table,overflow\n");
    print_s_header();
}

/* ======================= ignore list (NVS) ======================= */
static void ignore_save(void)
{
    nvs_handle_t h;
    if (nvs_open("xt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "ign", ignore_list, n_ignore * 6);
    nvs_commit(h);
    nvs_close(h);
}

static void ignore_load(void)
{
    nvs_handle_t h;
    if (nvs_open("xt", NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof(ignore_list);
    if (nvs_get_blob(h, "ign", ignore_list, &sz) == ESP_OK) n_ignore = sz / 6;
    nvs_close(h);
}

bool xt_ignored(const uint8_t *m) { return ignored(m); }
bool xt_ignore_add(const uint8_t *m)
{
    if (ignored(m) || n_ignore >= MAX_IGNORE) return false;
    memcpy(ignore_list[n_ignore++], m, 6);
    return true;
}
void xt_ignore_save(void) { ignore_save(); }

/* ======================= console ======================= */
static const char HELP[] =
    "commands:\n"
    "  sniff | probe | ap [ssid] | off   Wi-Fi mode (sniffer always on except off)\n"
    "  ch <1-13>                          channel (ap mode restarts the AP)\n"
    "  find                               hop ch 1-13 until hotspot SSID beacon seen, then lock\n"
    "  ssid <name>                        hotspot SSID for auto-lock (now: %s)\n"
    "  target <mac> | clear               set / clear the target transmitter\n"
    "  autolock on|off                    ap mode: lock onto the station that joins\n"
    "  stalist                            stations on our SoftAP\n"
    "  tune on [win_ms] | off             reflector gain test: G line every 0.5 s (also on UART D6, 115200)\n"
    "  tune base [dBm|clear]              set baseline = current median (or a value); G shows gain vs it\n"
    "  role                               print this board's role (master / slave / none)\n"
    "  duo [v 0|1|2] [offset dB] [clear] [mirror]  master/slave link: D lines, diff offset, reset direction, flip arrow\n"
    "  oled sh1106|ssd1306                OLED controller (1.3\" = sh1106, 0.96\" = ssd1306)\n"
    "  imu zero|cal|on|off                MPU-6050 (if present): zero yaw, recalibrate gyro, Y lines on/off\n"
    "  ping <ms> [ip] | ping off          ap mode: ping the target station (wakes a sleeping phone)\n"
    "  ble on|off                         passive BLE scan (combine with sniff for coexistence test)\n"
    "  blescan <itvl_ms> <win_ms>         BLE scan duty cycle (default 60 60 = continuous)\n"
    "  blename <text>                     BLE target: name contains text, any case (now: %s), '-' = none\n"
    "  bletop [n] | bletop clear          nearby BLE devices sorted by strongest RSSI (find your phone)\n"
    "  bleactive on|off                   active scan (default, gets names from scan responses) / passive\n"
    "  meas <label> [n]                   median/IQR of next n target frames (default 20)\n"
    "  v 0|1|2                            0 stats, 1 +target lines, 2 +every frame/advert\n"
    "  rssimin <dBm>                      filter for v2 and probe lines\n"
    "  ignore add <mac>|del <mac>|list|clear   ignore list (saved in flash)\n"
    "  macs                               probe-mode MAC table (lifetime of each address)\n"
    "  macs clear                         reset the table\n"
    "  fx [mute] [loud|quiet] [quiet <1-100>] [pwm <Hz>] [bri 1-255] [range <rmin> <rmax>] [buz high|low] [log 0|1] [test]\n"
    "                                     master LED bar + buzzer (fx log 1: F line per beep)\n"
    "  status | help | reboot\n";

static void cmd_status(void)
{
    char s[18] = "-";
    if (target_set) mac_str(target, s);
    printf("I,%lu,status mode=%s ch=%u hop=%d target=%s tgt_ssid=%s ap_ssid=%s ble=%d ble_name=%s v=%d "
           "rssimin=%d ignore=%d imu=%d heap=%lu\n",
           (unsigned long)now_ms(), MODE_NAME[mode], cur_ch, hopping, s, tgt_ssid, ap_ssid, ble_scan_running(),
           ble_name, verbose, rssi_min, n_ignore, imu_present(), (unsigned long)esp_get_free_heap_size());
}

static void cmd_macs(void)
{
    char s[18];
    printf("# MAC,addr,random,count,first_ms,last_ms,lifetime_s,max_rssi,last_ssid\n");
    for (int i = 0; i < n_macs; i++) {
        macent_t *x = &macs[i];
        mac_str(x->mac, s);
        printf("MAC,%s,%d,%lu,%lu,%lu,%lu,%d,%s\n", s, (x->mac[0] & 0x02) ? 1 : 0, (unsigned long)x->count,
               (unsigned long)x->first, (unsigned long)x->last, (unsigned long)((x->last - x->first) / 1000),
               x->max_rssi, x->ssid);
    }
    printf("I,%lu,%d macs (overflow %d)\n", (unsigned long)now_ms(), n_macs, macs_overflow);
}

static void handle_cmd(char *line)
{
    char *argv[4] = {0};
    int argc = 0;
    /* rest = everything after the command word (SSIDs/names may contain spaces) */
    char rest[128];
    const char *r = line;
    while (*r == ' ') r++;
    while (*r && *r != ' ') r++;
    while (*r == ' ') r++;
    strlcpy(rest, r, sizeof(rest));
    for (char *t = strtok(line, " \t"); t && argc < 4; t = strtok(NULL, " \t")) argv[argc++] = t;
    if (!argc) return;
    const char *c = argv[0];
    uint8_t m[6];

    if (!strcmp(c, "help") || !strcmp(c, "?")) printf(HELP, tgt_ssid, ble_name);
    else if (!strcmp(c, "status")) cmd_status();
    else if (!strcmp(c, "role")) printf("I,%lu,role %s\n", (unsigned long)now_ms(), duo_role_name());
    else if (!strcmp(c, "duo")) duo_cmd(argc, argv);
    else if (!strcmp(c, "fx")) fx_cmd(argc, argv);
    else if (!strcmp(c, "oled") && argc > 1) oled_set_type(strcmp(argv[1], "ssd1306") != 0);
    else if (!strcmp(c, "sniff")) wifi_apply(M_SNIFF);
    else if (!strcmp(c, "probe")) wifi_apply(M_PROBE);
    else if (!strcmp(c, "off")) wifi_apply(M_OFF);
    else if (!strcmp(c, "ap")) {
        if (argc > 1) strlcpy(ap_ssid, rest, sizeof(ap_ssid));
        target_set = false;
        wifi_apply(M_AP);
    } else if (!strcmp(c, "ch") && argc > 1) {
        int ch = atoi(argv[1]);
        if (ch < 1 || ch > 13) { printf("E,bad channel\n"); return; }
        cur_ch = ch;
        hopping = false;
        if (mode == M_AP) wifi_apply(M_AP);
        else if (mode != M_OFF) esp_wifi_set_channel(cur_ch, WIFI_SECOND_CHAN_NONE);
        printf("I,%lu,ch %u\n", (unsigned long)now_ms(), cur_ch);
    } else if (!strcmp(c, "find")) {
        if (mode == M_AP || mode == M_OFF) { printf("E,find needs sniff or probe mode\n"); return; }
        target_set = false;
        hopping = true;
        printf("I,%lu,hopping ch 1-13 looking for '%s'\n", (unsigned long)now_ms(), tgt_ssid);
    } else if (!strcmp(c, "ssid") && argc > 1) {
        strlcpy(tgt_ssid, rest, sizeof(tgt_ssid));
        target_set = false;
        printf("I,%lu,hotspot ssid '%s' (target cleared, re-locks on next beacon)\n", (unsigned long)now_ms(), tgt_ssid);
    } else if (!strcmp(c, "target") && argc > 1) {
        if (!strcmp(argv[1], "clear")) { target_set = false; printf("I,%lu,target cleared\n", (unsigned long)now_ms()); }
        else if (mac_parse(argv[1], m)) set_target(m, "manual");
        else printf("E,bad mac\n");
    } else if (!strcmp(c, "autolock") && argc > 1) {
        ap_autolock = !strcmp(argv[1], "on");
        printf("I,%lu,autolock %d\n", (unsigned long)now_ms(), ap_autolock);
    } else if (!strcmp(c, "stalist")) {
        wifi_sta_list_t l;
        if (mode != M_AP || esp_wifi_ap_get_sta_list(&l) != ESP_OK) { printf("E,not in ap mode\n"); return; }
        char s[18];
        for (int i = 0; i < l.num; i++) {
            mac_str(l.sta[i].mac, s);
            printf("STA,%s,%d,%d\n", s, l.sta[i].rssi, (l.sta[i].mac[0] & 0x02) ? 1 : 0);
        }
        printf("I,%lu,%d stations\n", (unsigned long)now_ms(), l.num);
    } else if (!strcmp(c, "ble") && argc > 1) {
        ble_scan_enable(!strcmp(argv[1], "on"));
        print_s_header();
    } else if (!strcmp(c, "ping") && argc > 1) {
        if (!strcmp(argv[1], "off")) { ping_ms = 0; ping_stop(); printf("I,%lu,ping off\n", (unsigned long)now_ms()); return; }
        int ms = atoi(argv[1]);
        if (ms < 20 || ms > 10000) { printf("E,usage: ping <interval_ms 20-10000> [ip] | ping off\n"); return; }
        ping_ms = ms;
        if (argc > 2) {
            unsigned a, b, cc, d;
            if (sscanf(argv[2], "%u.%u.%u.%u", &a, &b, &cc, &d) != 4) { printf("E,bad ip\n"); return; }
            esp_netif_set_ip4_addr(&sta_ip, a, b, cc, d);
            sta_ip_valid = true;
        }
        if (!sta_ip_valid && target_set && mode == M_AP) {      /* phone joined earlier: ask the DHCP server */
            wifi_sta_list_t l;
            wifi_sta_mac_ip_list_t il;
            if (esp_wifi_ap_get_sta_list(&l) == ESP_OK && esp_wifi_ap_get_sta_list_with_ip(&l, &il) == ESP_OK)
                for (int i = 0; i < il.num; i++)
                    if (!memcmp(il.sta[i].mac, target, 6) && il.sta[i].ip.addr) { sta_ip = il.sta[i].ip; sta_ip_valid = true; }
        }
        if (!sta_ip_valid) printf("I,%lu,ping armed (%d ms): starts when the target station gets its DHCP address\n", (unsigned long)now_ms(), ms);
        ping_restart();
    } else if (!strcmp(c, "tune") && argc > 1) {
        if (!strcmp(argv[1], "on")) {
            if (argc > 2) tune_win = atoi(argv[2]) < 200 ? 200 : atoi(argv[2]);
            tune_on = true;
            out("# G,ms,n_frames_in_window,median_dbm,p25,p75,gain_db_vs_base,base_dbm,channel\n");
            out("I,%lu,tune on, window %d ms, report every %d ms\n", (unsigned long)now_ms(), tune_win, tune_period);
        } else if (!strcmp(argv[1], "off")) { tune_on = false; out("I,%lu,tune off\n", (unsigned long)now_ms()); }
        else if (!strcmp(argv[1], "base")) {
            if (argc > 2 && !strcmp(argv[2], "clear")) { tune_base_set = false; out("I,%lu,tune baseline cleared\n", (unsigned long)now_ms()); }
            else if (argc > 2) { tune_base = atof(argv[2]); tune_base_set = true; out("I,%lu,tune baseline = %.1f dBm (manual)\n", (unsigned long)now_ms(), tune_base); }
            else tune_base_req = true;     /* taken from the next report's median */
        } else printf("E,usage: tune on [window_ms] | off | base [dBm|clear]\n");
    } else if (!strcmp(c, "imu") && argc > 1) {
        if (!imu_present()) { printf("E,no imu on this board\n"); return; }
        if (!strcmp(argv[1], "zero")) { imu_zero(); printf("I,%lu,imu yaw zeroed\n", (unsigned long)now_ms()); }
        else if (!strcmp(argv[1], "cal")) imu_calibrate();
        else if (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")) imu_print = !strcmp(argv[1], "on");
        else printf("E,usage: imu zero|cal|on|off\n");
    } else if (!strcmp(c, "blescan") && argc > 2) {
        int it = atoi(argv[1]), w = atoi(argv[2]);
        if (it < 3 || it > 10000 || w < 3 || w > it) { printf("E,usage: blescan <interval_ms> <window_ms>, window<=interval\n"); return; }
        ble_scan_params(it, w);
        printf("I,%lu,ble scan interval %d ms window %d ms (duty %d%%)\n", (unsigned long)now_ms(), it, w, 100 * w / it);
    } else if (!strcmp(c, "bletop")) {
        if (argc > 1 && !strcmp(argv[1], "clear")) { n_bledevs = 0; printf("I,%lu,ble table cleared\n", (unsigned long)now_ms()); }
        else cmd_bletop(argc > 1 ? atoi(argv[1]) : 15);
    } else if (!strcmp(c, "bleactive") && argc > 1) {
        ble_scan_set_passive(strcmp(argv[1], "on") != 0);
        printf("I,%lu,ble scan %s\n", (unsigned long)now_ms(), strcmp(argv[1], "on") ? "passive" : "active");
    } else if (!strcmp(c, "blename") && argc == 1) {
        printf("I,%lu,ble name filter '%s' (set: blename <part of name>, '-' = none)\n", (unsigned long)now_ms(), ble_name);
    } else if (!strcmp(c, "blename") && argc > 1) {
        if (!strcmp(argv[1], "-")) ble_name[0] = 0;
        else strlcpy(ble_name, rest, sizeof(ble_name));
        printf("I,%lu,ble name prefix '%s'\n", (unsigned long)now_ms(), ble_name);
    } else if (!strcmp(c, "meas") && argc > 1) {
        int n = argc > 2 ? atoi(argv[2]) : 20;
        if (n < 1 || n > MAX_MEAS) n = 20;
        strlcpy(meas_label, argv[1], sizeof(meas_label));
        meas_n = n;
        meas_got = 0;
        meas_t0 = now_ms();
        meas_active = true;
        printf("I,%lu,measuring '%s' n=%d (wifi target if set, else ble name match)\n", (unsigned long)now_ms(), meas_label, n);
        printf("# M,ms,label,n,median,p25,p75,min,max,elapsed_ms,yaw\n");
    } else if (!strcmp(c, "v") && argc > 1) {
        verbose = atoi(argv[1]);
        printf("I,%lu,verbose %d\n", (unsigned long)now_ms(), verbose);
    } else if (!strcmp(c, "rssimin") && argc > 1) {
        rssi_min = atoi(argv[1]);
        printf("I,%lu,rssimin %d\n", (unsigned long)now_ms(), rssi_min);
    } else if (!strcmp(c, "ignore") && argc > 1) {
        const char *s = argv[1];
        if (!strcmp(s, "list")) {
            char t[18];
            for (int i = 0; i < n_ignore; i++) { mac_str(ignore_list[i], t); printf("IGN,%s\n", t); }
            printf("I,%lu,%d ignored\n", (unsigned long)now_ms(), n_ignore);
        } else if (!strcmp(s, "clear")) { n_ignore = 0; ignore_save(); printf("I,%lu,ignore list cleared\n", (unsigned long)now_ms()); }
        else if (argc > 2 && mac_parse(argv[2], m)) {
            if (!strcmp(s, "add") && !ignored(m) && n_ignore < MAX_IGNORE) memcpy(ignore_list[n_ignore++], m, 6);
            else if (!strcmp(s, "del"))
                for (int i = 0; i < n_ignore; i++)
                    if (!memcmp(ignore_list[i], m, 6)) { memmove(ignore_list[i], ignore_list[i + 1], (n_ignore - i - 1) * 6); n_ignore--; break; }
            ignore_save();
            printf("I,%lu,%d ignored\n", (unsigned long)now_ms(), n_ignore);
        } else printf("E,usage: ignore add|del <mac> | list | clear\n");
    } else if (!strcmp(c, "macs")) {
        if (argc > 1 && !strcmp(argv[1], "clear")) { n_macs = 0; macs_overflow = 0; printf("I,%lu,mac table cleared\n", (unsigned long)now_ms()); }
        else cmd_macs();
    } else if (!strcmp(c, "reboot")) esp_restart();
    else printf("E,unknown command '%s' (help)\n", c);
}

static void console_task(void *arg)
{
    char line[128];
    int n = 0;
    for (;;) {
        int ch = fgetc(stdin);
        if (ch == EOF) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (ch == '\r' || ch == '\n') {
            if (n) {
                line[n] = 0;
                printf("> %s\n", line);
                handle_cmd(line);
                n = 0;
            }
        } else if ((ch == 8 || ch == 127) && n) n--;
        else if (n < (int)sizeof(line) - 1 && isprint(ch)) line[n++] = ch;
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);
    led(false);

    /* blocking stdin on the USB serial/JTAG console */
    usb_serial_jtag_driver_config_t uc = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_serial_jtag_driver_install(&uc);
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdin, NULL, _IONBF, 0);
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    ignore_load();
    evq = xQueueCreate(256, sizeof(ev_t));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wc));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, ip_event, NULL));

    imu_init();
    xTaskCreatePinnedToCore(proc_task, "proc", 6144, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(console_task, "console", 6144, NULL, 3, NULL, 1);

    printf("\nI,%lu,xiao-test ready role=%s (bhl-project). Type 'help'.\n", (unsigned long)now_ms(), duo_role_name());
    if (duo_role == ROLE_NONE) uart_mirror_init();     /* duo builds use the UART for the board-to-board link */
    else duo_init();
    if (duo_role == ROLE_MASTER) { oled_init(); button_init(); fx_init(); }
    wifi_apply(M_SNIFF);
    if (duo_role != ROLE_NONE) {
        /* normal mode: Wi-Fi on all channels (master hops, slave follows) + BLE at 10 % duty */
        verbose = 0;
        hopping = false;
        imu_print = false;
        ble_scan_params(100, 10);
        ble_scan_enable(true);
        printf("I,%lu,%s: normal mode, scanning all Wi-Fi channels + BLE 10%%, hotspot '%s' tracked first\n",
               (unsigned long)now_ms(), duo_role_name(), tgt_ssid);
    }
#ifdef CONFIG_XT_BOOT_TUNE
    /* gain-test build: find the hotspot by itself and stream G lines, no commands needed */
    verbose = 0;
    hopping = true;
    tune_on = true;
    imu_print = false;
    out("I,%lu,gain test: searching '%s', then streaming G lines (USB + UART D6 115200)\n", (unsigned long)now_ms(), tgt_ssid);
    out("# G,ms,n_frames_in_window,median_dbm,p25,p75,gain_db_vs_base,base_dbm,channel\n");
#endif
    cmd_status();
}
