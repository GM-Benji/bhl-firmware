/* SOS captive portal for the SoftAP test (T4): DNS answers every A query with 192.168.4.1,
 * HTTP serves one page that polls /ping every 200 ms (pdr.md §3.2: keeps the phone sending data frames). */
#include <string.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "common.h"

static const char *TAG = "portal";
volatile uint32_t http_hits, http_pings;

static const char PAGE[] =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width'>"
    "<title>SOS</title><style>body{font-family:sans-serif;text-align:center;padding:2em}"
    "button{font-size:1.4em;padding:.5em 1em}</style></head><body>"
    "<h1>SOS &ndash; ratownicy</h1>"
    "<p>Ratownicy cię szukają. Zostaw tę stronę otwartą i nie wyłączaj ekranu.</p>"
    "<p>Rescuers are looking for you. Keep this page open and the screen on.</p>"
    "<p id=s>-</p><button id=b onclick='on=!on;upd()'>polling: ON</button>"
    "<script>let on=true,n=0,ok=0;const s=document.getElementById('s'),b=document.getElementById('b');"
    "function upd(){b.textContent='polling: '+(on?'ON':'OFF');s.textContent='pings ok: '+ok}"
    "setInterval(()=>{if(on)fetch('/ping?'+(n++),{cache:'no-store'}).then(()=>{ok++;upd()}).catch(()=>{})},200)"
    "</script></body></html>";

static esp_err_t ping_get(httpd_req_t *r)
{
    http_pings++;
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return httpd_resp_send(r, "ok", 2);
}

static esp_err_t any_get(httpd_req_t *r)
{
    http_hits++;
    if (strcmp(r->uri, "/") == 0 || strncmp(r->uri, "/?", 2) == 0 || strcmp(r->uri, "/index.html") == 0) {
        httpd_resp_set_type(r, "text/html");
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        return httpd_resp_send(r, PAGE, sizeof(PAGE) - 1);
    }
    /* Connectivity checks (generate_204, hotspot-detect.html, ...) get a redirect -> phone opens the portal. */
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/");
    return httpd_resp_send(r, NULL, 0);
}

static void dns_task(void *arg)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        vTaskDelete(NULL);
    }
    uint8_t b[512];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s, b, sizeof(b), 0, (struct sockaddr *)&from, &fl);
        if (n < 12 || (b[2] & 0x80)) continue;          /* too short or not a query */
        int i = 12;
        while (i < n && b[i]) i += b[i] + 1;              /* skip QNAME */
        i += 5;                                            /* 0 byte + QTYPE + QCLASS */
        if (i > n) continue;
        uint16_t qtype = (b[i - 4] << 8) | b[i - 3];
        b[2] = 0x84 | (b[2] & 0x01);                       /* QR, AA, keep RD */
        b[3] = 0x80;                                       /* RA, NOERROR */
        b[4] = 0; b[5] = 1;                                /* one question */
        b[6] = 0; b[7] = 0; b[8] = b[9] = b[10] = b[11] = 0;
        int o = i;
        if (qtype == 1 && o + 16 <= (int)sizeof(b)) {      /* A record -> 192.168.4.1 */
            const uint8_t ans[16] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 10, 0, 4, 192, 168, 4, 1};
            memcpy(b + o, ans, 16);
            o += 16;
            b[7] = 1;
        }
        sendto(s, b, o, 0, (struct sockaddr *)&from, fl);
    }
}

void portal_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    httpd_handle_t h = NULL;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.uri_match_fn = httpd_uri_match_wildcard;
    c.lru_purge_enable = true;
    c.max_open_sockets = 7;
    if (httpd_start(&h, &c) != ESP_OK) { ESP_LOGE(TAG, "httpd_start failed"); return; }
    httpd_uri_t ping = {.uri = "/ping", .method = HTTP_GET, .handler = ping_get};
    httpd_uri_t any = {.uri = "/*", .method = HTTP_GET, .handler = any_get};
    httpd_register_uri_handler(h, &ping);
    httpd_register_uri_handler(h, &any);
    xTaskCreatePinnedToCore(dns_task, "dns", 3072, NULL, 4, NULL, 0);
    printf("I,%lu,portal up: http://192.168.4.1/ (DNS catch-all)\n", (unsigned long)now_ms());
}
