/* Passive, continuous BLE scan with NimBLE. Every advert goes to evq as an EV_BLE event. */
#include <string.h>
#include "esp_log.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "common.h"

static const char *TAG = "ble";
static bool inited, synced;
static volatile bool want;
static uint8_t own_addr_type;
static uint16_t scan_itvl = 0x60, scan_win = 0x60;   /* 0.625 ms units */
static bool scan_passive = false;   /* active: also get scan responses (names often live there) */

static void scan_start(void);

static int gap_cb(struct ble_gap_event *e, void *arg)
{
    if (e->type == BLE_GAP_EVENT_DISC) {
        ev_t ev = {0};
        ev.kind = EV_BLE;
        ev.ms = now_ms();
        ev.rssi = e->disc.rssi;
        for (int i = 0; i < 6; i++) ev.a2[i] = e->disc.addr.val[5 - i];   /* print order */
        ev.a1[0] = e->disc.addr.type;
        ev.ssid_len = -1;
        struct ble_hs_adv_fields f;
        if (ble_hs_adv_parse_fields(&f, e->disc.data, e->disc.length_data) == 0 && f.name && f.name_len) {
            int n = f.name_len > 32 ? 32 : f.name_len;
            memcpy(ev.ssid, f.name, n);
            ev.ssid[n] = 0;
            ev.ssid_len = n;
        }
        if (xQueueSend(evq, &ev, 0) != pdTRUE) evq_drops++;
    } else if (e->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        if (want) scan_start();
    }
    return 0;
}

static void scan_start(void)
{
    if (!synced || ble_gap_disc_active()) return;
    struct ble_gap_disc_params p = {0};
    p.passive = scan_passive;
    p.filter_duplicates = 0;      /* we want every advert, for rate + RSSI */
    p.itvl = scan_itvl;           /* default 60 ms */
    p.window = scan_win;          /* default == interval: continuous scan (starves Wi-Fi) */
    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &p, gap_cb, NULL);
    if (rc) ESP_LOGE(TAG, "ble_gap_disc rc=%d", rc);
    else printf("I,%lu,ble scan started itvl=%u ms win=%u ms %s\n", (unsigned long)now_ms(), scan_itvl * 5 / 8, scan_win * 5 / 8, scan_passive ? "passive" : "active");
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &own_addr_type);
    synced = true;
    if (want) scan_start();
}

static void on_reset(int reason) { synced = false; ESP_LOGW(TAG, "host reset %d", reason); }

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_scan_enable(bool on)
{
    want = on;
    if (on && !inited) {
        esp_err_t err = nimble_port_init();
        if (err != ESP_OK) { ESP_LOGE(TAG, "nimble_port_init %s", esp_err_to_name(err)); want = false; return; }
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.reset_cb = on_reset;
        nimble_port_freertos_init(host_task);
        inited = true;          /* scan starts from on_sync */
        return;
    }
    if (on) scan_start();
    else if (synced && ble_gap_disc_active()) {
        ble_gap_disc_cancel();
        printf("I,%lu,ble scan stopped\n", (unsigned long)now_ms());
    }
}

bool ble_scan_running(void) { return want; }

void ble_scan_params(int itvl_ms, int win_ms)
{
    scan_itvl = itvl_ms * 8 / 5;
    scan_win = win_ms * 8 / 5;
    if (want && synced && ble_gap_disc_active()) {   /* restart with new params */
        ble_gap_disc_cancel();
        scan_start();
    }
}

void ble_scan_set_passive(bool passive)
{
    scan_passive = passive;
    if (want && synced && ble_gap_disc_active()) {
        ble_gap_disc_cancel();
        scan_start();
    }
}
