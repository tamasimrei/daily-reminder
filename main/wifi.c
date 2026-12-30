// Wi-Fi for the reminder. Normally it joins the saved network and keeps retrying.
//
// With no network saved (new, or after a factory reset), setup is open: the unit runs
// its own Wi-Fi network with a "captive portal". Every DNS name leads to the unit, and
// every unknown page redirects to the setup page, so phones open it by themselves.
// The page tests a network before it's saved.
//
// Web handlers and Wi-Fi events only leave notes in the variables below. All the
// changes happen in wifi_poll(), called from the main loop.

#include "wifi.h"

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "lwip/sockets.h"
#include "portal_util.h"
#include "setup_wifi.h"             // SETUP_SSID and SETUP_PASSWORD, made by the build

// Not a private address: some Android phones won't open the page on one, and some
// home routers use 192.168.4.1. It only means this unit while on the setup network.
#define SETUP_IP            4, 3, 2, 1
#define SETUP_URL           "http://4.3.2.1/"
#define SETUP_CLOSE_MS      15000               // time for the page to show the result
#define TRY_TIMEOUT_MS      30000
#define TRY_ATTEMPTS        3
#define MAX_NETWORKS        20

static const char *TAG = "wifi";
static nvs_handle_t s_nvs;
static wifi_config_t s_saved;               // empty SSID = nothing saved
static volatile bool s_connected = false;   // written by the event task
static volatile bool s_setup = false;

// One attempt to join the network from the page.
typedef enum { TRY_NONE, TRY_REQUESTED, TRY_RUNNING, TRY_OK, TRY_BAD_PASSWORD, TRY_NOT_FOUND, TRY_FAILED } try_t;
static volatile try_t s_try = TRY_NONE;
static wifi_config_t s_new;                 // written by the web server only while no attempt is running
static volatile bool s_got_ip = false;      // written by the event task
static volatile int s_failure = 0;          // the same: why the last attempt ended, 0 = it hasn't
static int s_attempts;
static int64_t s_try_deadline;

static int64_t s_close_at;                  // 0 = not closing
static httpd_handle_t s_server;
static volatile bool s_dns_run = false;
static volatile bool s_dns_alive = false;

static int64_t millis(void) { return esp_timer_get_time() / 1000; }
static bool has_saved(void) { return s_saved.sta.ssid[0] != 0; }

bool wifi_setup_is_open(void) { return s_setup; }
bool wifi_is_connected(void) { return s_connected && !s_setup; }

static void warn_if(esp_err_t err, const char *what)
{
    if (err != ESP_OK) ESP_LOGW(TAG, "%s: %s", what, esp_err_to_name(err));
}

// ---------- Saved network ----------

// The driver's fields have no terminator when they're full.
static void save_network(void)
{
    char ssid[33] = "", pass[65] = "";
    memcpy(ssid, s_saved.sta.ssid, 32);
    memcpy(pass, s_saved.sta.password, 64);
    esp_err_t err = nvs_set_str(s_nvs, "wifi_ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(s_nvs, "wifi_pass", pass);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) ESP_LOGE(TAG, "Could not save the network: %s", esp_err_to_name(err));
}

static void load_network(void)
{
    char ssid[33] = "", pass[65] = "";
    size_t ssid_size = sizeof ssid, pass_size = sizeof pass;
    if (nvs_get_str(s_nvs, "wifi_ssid", ssid, &ssid_size) == ESP_OK) {
        nvs_get_str(s_nvs, "wifi_pass", pass, &pass_size);
        memcpy(s_saved.sta.ssid, ssid, 32);
        memcpy(s_saved.sta.password, pass, 64);
        return;
    }
    // Firmware from before the setup page had the network built in, and the driver
    // kept a copy. Move it here, so updating a unit doesn't mean setting it up again.
    wifi_config_t old = { 0 };
    if (esp_wifi_get_config(WIFI_IF_STA, &old) == ESP_OK && old.sta.ssid[0]) {
        if (strncmp((char *)old.sta.ssid, "your-wifi", 32) != 0) {      // the old placeholder
            memcpy(s_saved.sta.ssid, old.sta.ssid, 32);
            memcpy(s_saved.sta.password, old.sta.password, 64);
            save_network();
            ESP_LOGI(TAG, "Kept the network from the earlier firmware");
        }
        warn_if(esp_wifi_restore(), "Clearing the driver's copy");
    }
}

static void join(wifi_config_t *network)
{
    warn_if(esp_wifi_set_config(WIFI_IF_STA, network), "Setting the network");
    warn_if(esp_wifi_connect(), "Connecting");
}

// ---------- Setup page ----------

extern const char setup_html[] asm("_binary_setup_html_start");

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t get_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, setup_html);
}

// Phones probe a known address to see if they're online. This answer opens the page.
static esp_err_t redirect_to_page(httpd_req_t *req, httpd_err_code_t err)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", SETUP_URL);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "Open " SETUP_URL);     // iOS needs some content
}

static esp_err_t get_networks(httpd_req_t *req)
{
    uint16_t count = MAX_NETWORKS;
    wifi_ap_record_t *found = calloc(count, sizeof *found);
    bool busy = s_try == TRY_REQUESTED || s_try == TRY_RUNNING || s_try == TRY_OK;
    if (!found || busy || esp_wifi_scan_start(NULL, true) != ESP_OK
        || esp_wifi_scan_get_ap_records(&count, found) != ESP_OK) {
        free(found);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return send_json(req, "[]");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr_chunk(req, "[");
    bool first = true;
    for (int i = 0; i < count && err == ESP_OK; i++) {      // strongest first
        const char *ssid = (const char *)found[i].ssid;
        bool skip = ssid[0] == '\0';                        // hidden
        for (int j = 0; j < i && !skip; j++) skip = strcmp(ssid, (const char *)found[j].ssid) == 0;
        char name[32 * 6 + 1], item[sizeof name + 48];
        if (skip || !json_escape(ssid, name, sizeof name)) continue;
        snprintf(item, sizeof item, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"open\":%s}", first ? "" : ",", name,
                 found[i].rssi, found[i].authmode == WIFI_AUTH_OPEN ? "true" : "false");
        err = httpd_resp_sendstr_chunk(req, item);
        first = false;
    }
    free(found);
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(req, "]");
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(req, NULL);
    return err;
}

static esp_err_t bad_request(httpd_req_t *req)
{
    httpd_resp_set_status(req, "400 Bad Request");
    return send_json(req, "{}");
}

static esp_err_t post_save(httpd_req_t *req)
{
    char body[(32 + 64) * 3 + 32], ssid[33], pass[65];
    if (req->content_len >= sizeof body) return bad_request(req);
    size_t have = 0;
    while (have < req->content_len) {
        int n = httpd_req_recv(req, body + have, req->content_len - have);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) return ESP_FAIL;
        have += n;
    }
    body[have] = '\0';

    if (!form_value(body, "ssid", ssid, sizeof ssid) || !form_value(body, "pass", pass, sizeof pass)
        || !ssid[0] || (pass[0] && strlen(pass) < 8)) return bad_request(req);
    if (s_try == TRY_REQUESTED || s_try == TRY_RUNNING || s_try == TRY_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return send_json(req, "{}");
    }
    memset(&s_new, 0, sizeof s_new);
    memcpy(s_new.sta.ssid, ssid, strlen(ssid));
    memcpy(s_new.sta.password, pass, strlen(pass));
    s_try = TRY_REQUESTED;
    return send_json(req, "{}");
}

static esp_err_t get_status(httpd_req_t *req)
{
    static const char *const names[] = {
        [TRY_NONE] = "{\"state\":\"none\"}",
        [TRY_REQUESTED] = "{\"state\":\"connecting\"}",
        [TRY_RUNNING] = "{\"state\":\"connecting\"}",
        [TRY_OK] = "{\"state\":\"ok\"}",
        [TRY_BAD_PASSWORD] = "{\"state\":\"password\"}",
        [TRY_NOT_FOUND] = "{\"state\":\"missing\"}",
        [TRY_FAILED] = "{\"state\":\"failed\"}",
    };
    return send_json(req, names[s_try]);
}

static void start_server(void)
{
    // Phones ask for plenty of pages that don't exist. Don't log each one.
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = 5;        // leaves some of lwIP's 10 for DNS
    config.lru_purge_enable = true;
    config.stack_size = 6144;
    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Could not start the setup page");
        s_server = NULL;
        return;
    }
    const httpd_uri_t pages[] = {
        { .uri = "/",         .method = HTTP_GET,  .handler = get_page },
        { .uri = "/networks", .method = HTTP_GET,  .handler = get_networks },
        { .uri = "/status",   .method = HTTP_GET,  .handler = get_status },
        { .uri = "/save",     .method = HTTP_POST, .handler = post_save },
    };
    for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++) httpd_register_uri_handler(s_server, &pages[i]);
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, redirect_to_page);
}

static void dns_task(void *arg)
{
    static const uint8_t ip[4] = { SETUP_IP };
    static uint8_t packet[512];
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    struct timeval wait = { .tv_usec = 200 * 1000 };        // how often it checks s_dns_run
    if (sock < 0 || setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait) != 0
        || bind(sock, (struct sockaddr *)&address, sizeof address) != 0) {
        ESP_LOGE(TAG, "DNS failed: the page won't open by itself. Open " SETUP_URL);
        s_dns_run = false;
    }
    while (s_dns_run) {
        struct sockaddr_storage from;
        socklen_t from_size = sizeof from;
        int len = recvfrom(sock, packet, sizeof packet, 0, (struct sockaddr *)&from, &from_size);
        if (len <= 0) continue;
        size_t reply = dns_reply(packet, len, sizeof packet, ip);
        if (reply) sendto(sock, packet, reply, 0, (struct sockaddr *)&from, from_size);
    }
    if (sock >= 0) close(sock);
    s_dns_alive = false;
    vTaskDelete(NULL);
}

// ---------- Opening and closing setup ----------

static void open_setup(void)
{
    ESP_LOGI(TAG, "Setup is open: join \"" SETUP_SSID "\" (see the label), then " SETUP_URL);
    s_try = TRY_NONE;
    s_close_at = 0;
    s_setup = true;
    if (s_server) return;               // already open, now ready for another try

    wifi_config_t ap = { .ap = {
        .ssid = SETUP_SSID,
        .ssid_len = sizeof(SETUP_SSID) - 1,
        .password = SETUP_PASSWORD,
        .authmode = WIFI_AUTH_WPA2_PSK,
        .max_connection = 4,
    } };
    warn_if(esp_wifi_set_mode(WIFI_MODE_APSTA), "Starting the setup network");
    warn_if(esp_wifi_set_config(WIFI_IF_AP, &ap), "Naming the setup network");
    warn_if(esp_wifi_start(), "Starting Wi-Fi");
    start_server();
    while (s_dns_alive) vTaskDelay(1);  // an earlier one, still closing
    s_dns_run = s_dns_alive = true;
    if (xTaskCreate(dns_task, "setup_dns", 3072, NULL, 5, NULL) != pdPASS) s_dns_run = s_dns_alive = false;
}

static void close_setup(void)
{
    ESP_LOGI(TAG, "Setup is closed");
    if (s_server) httpd_stop(s_server);
    s_server = NULL;
    s_dns_run = false;
    s_setup = false;                    // before the mode changes, so a drop reconnects
    warn_if(esp_wifi_set_mode(WIFI_MODE_STA), "Stopping the setup network");
    if (!s_connected) join(&s_saved);
}

static void finish_try(try_t result)
{
    if (result != TRY_OK) esp_wifi_disconnect();
    s_try = result;
}

static void poll_try(void)
{
    if (s_try == TRY_REQUESTED) {
        ESP_LOGI(TAG, "Trying the network from the setup page");
        s_got_ip = false;
        s_failure = 0;
        s_attempts = 1;
        s_try_deadline = millis() + TRY_TIMEOUT_MS;
        s_try = TRY_RUNNING;
        join(&s_new);
    } else if (s_try == TRY_RUNNING && s_got_ip) {
        s_saved = s_new;
        save_network();
        s_close_at = millis() + SETUP_CLOSE_MS;
        finish_try(TRY_OK);
    } else if (s_try == TRY_RUNNING && s_failure) {
        int reason = s_failure;
        s_failure = 0;
        ESP_LOGW(TAG, "Couldn't connect, reason %d", reason);
        if (s_attempts++ < TRY_ATTEMPTS) {
            warn_if(esp_wifi_connect(), "Connecting");
        } else if (reason == WIFI_REASON_NO_AP_FOUND) {
            finish_try(TRY_NOT_FOUND);
        } else if (reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_HANDSHAKE_TIMEOUT
                   || reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
            finish_try(TRY_BAD_PASSWORD);
        } else {
            finish_try(TRY_FAILED);
        }
    } else if (s_try == TRY_RUNNING && millis() > s_try_deadline) {
        finish_try(TRY_FAILED);
    }
}

void wifi_factory_reset(void)
{
    memset(&s_saved, 0, sizeof s_saved);
    esp_err_t ssid = nvs_erase_key(s_nvs, "wifi_ssid"), pass = nvs_erase_key(s_nvs, "wifi_pass");
    esp_err_t err = nvs_commit(s_nvs);
    if (ssid != ESP_OK && ssid != ESP_ERR_NVS_NOT_FOUND) err = ssid;
    if (pass != ESP_OK && pass != ESP_ERR_NVS_NOT_FOUND) err = pass;
    if (err == ESP_OK) ESP_LOGI(TAG, "Saved network erased");
    else ESP_LOGE(TAG, "Could not erase the network: %s", esp_err_to_name(err));

    s_setup = true;                     // from here on, don't reconnect by itself
    esp_wifi_disconnect();              // an error only means it wasn't connected
    s_connected = false;
    open_setup();
}

void wifi_poll(void)
{
    if (!s_setup) return;
    if (s_close_at && millis() > s_close_at) close_setup();
    else poll_try();
}

// ---------- Start ----------

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        int reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        s_connected = false;
        if (!s_setup) {
            ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (reason %d)", reason);
            esp_wifi_connect();
        } else if (reason != WIFI_REASON_ASSOC_LEAVE) {     // that one is our own disconnect
            s_failure = reason;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "Wi-Fi connected, syncing the clock");
        s_connected = true;
        s_got_ip = true;
        esp_netif_sntp_start();         // then resyncs by itself
    }
}

void wifi_begin(nvs_handle_t nvs)
{
    s_nvs = nvs;
    esp_netif_create_default_wifi_sta();
    esp_netif_inherent_config_t ap = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    const esp_netif_ip_info_t ip = {
        .ip = { .addr = ESP_IP4TOADDR(4, 3, 2, 1) },
        .gw = { .addr = ESP_IP4TOADDR(4, 3, 2, 1) },
        .netmask = { .addr = ESP_IP4TOADDR(255, 255, 255, 0) },
    };
    ap.ip_info = &ip;
    esp_netif_create_wifi(WIFI_IF_AP, &ap);
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_ap_handlers());

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    load_network();
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));    // we save the network ourselves

    if (!has_saved()) {
        open_setup();
        return;
    }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    join(&s_saved);
}
