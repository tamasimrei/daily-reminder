// Daily reminder for ESP32-C3 (native ESP-IDF, v5.1 or newer)
//
// Copyright (c) 2026 Tom Imrei. MIT License, see LICENSE.
// Use entirely at your own risk: the author accepts no responsibility for
// missed or wrong reminders, or any harm from relying on it. See "Use at your
// own risk" in README.md.
//
// Reminder LED (external, GPIO4)
//   off             done today, not time yet, or the clock isn't set
//   on              time to do it, or no press since first start or factory
//                   reset (at any hour, once the clock is synced)
//   flashing 1/s    more than 26 hours since the last button press
//   4 flashes 2/s   button press registered ("done"), then off
//   1 s flicker     button held 8 s: today's "done" is reset
//   rapid flashing  button held 30 s: everything is erased, let go
//   slow flashing   new or erased: Wi-Fi setup, until the clock is synced
//
// Status LED (onboard, GPIO8)
//   slow flashing   powered on, no Wi-Fi yet
//   on              Wi-Fi connected, waiting for the time (NTP)
//   off             clock set
//
// Wiring:  GPIO4 -> 330 ohm resistor -> LED long leg, LED short leg -> GND
//          GPIO5 -> button -> GND  (uses the internal pull-up)
//          GPIO8 is the Super Mini's onboard LED (active-low), nothing to wire

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "wifi.h"

// ---------- Settings ----------
#define TZ_INFO   "PST8PDT,M3.2.0,M11.1.0"  // US Pacific, automatic DST

#define REMIND_HOUR     7   // LED turns on at 7:00 local time
#define REMIND_MINUTE   0
#define DAY_START_HOUR  3   // a press from 3:00 on counts for the new day
#define OVERDUE_SECONDS (26 * 3600)
#define LONG_PRESS_MS   8000        // hold the button this long to reset today's "done"
#define SETUP_PRESS_MS  30000       // keep holding this long to erase everything and set up Wi-Fi

#define LED_PIN    GPIO_NUM_4
#define BUTTON_PIN GPIO_NUM_5
#define STATUS_LED_PIN      GPIO_NUM_8
#define STATUS_LED_ON_LEVEL 0       // onboard LED is wired to 3.3 V, so low = on
// ------------------------------

static const char *TAG = "reminder";
static nvs_handle_t s_nvs;
static volatile bool s_ntp_synced = false;      // set from the SNTP callback, this boot only
static int64_t s_ack_started = -1;              // millis() of the last "done" press, -1 = none

// --- logic begin ---
typedef enum { LED_OFF, LED_ON, LED_FLASH, LED_NO_CLOCK, LED_SETUP, LED_LET_GO } led_mode_t;

static time_t s_last_done = 0;    // 0 = never recorded
static time_t s_prev_done = 0;    // the press before s_last_done, for reset

static bool clock_is_set(time_t now) { return now > 1700000000; }

// Local time hour:minute on the current "reminder day", which starts at DAY_START_HOUR.
static time_t reminder_day_time(time_t now, int hour, int minute)
{
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_hour < DAY_START_HOUR) t.tm_mday -= 1;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_sec = 0;
    t.tm_isdst = -1;               // let mktime work out DST
    return mktime(&t);
}

static bool done_today(time_t now)
{
    return s_last_done >= reminder_day_time(now, DAY_START_HOUR, 0);
}

static led_mode_t choose_mode(time_t now)
{
    if (!clock_is_set(now)) return LED_NO_CLOCK;
    if (s_last_done == 0) return LED_ON;     // new or erased: on at any hour until the first press
    if (done_today(now)) return LED_OFF;
    if (now - s_last_done > OVERDUE_SECONDS) return LED_FLASH;
    if (now >= reminder_day_time(now, REMIND_HOUR, REMIND_MINUTE)) return LED_ON;
    return LED_OFF;
}
// --- logic end ---

static int64_t millis(void) { return esp_timer_get_time() / 1000; }

static void format_time(time_t when, char *text, size_t size)
{
    struct tm t;
    localtime_r(&when, &t);
    strftime(text, size, "%Y-%m-%d %H:%M:%S", &t);
}

// Saves both times so a reset can go back to the previous press (survives power loss).
static void save_done(void)
{
    esp_err_t err = nvs_set_i64(s_nvs, "last_done", (int64_t)s_last_done);
    if (err == ESP_OK) err = nvs_set_i64(s_nvs, "prev_done", (int64_t)s_prev_done);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) ESP_LOGE(TAG, "Could not save: %s", esp_err_to_name(err));
}

static void record_done(time_t when)
{
    if (done_today(when)) return;  // keep the time of the first press
    s_prev_done = s_last_done;
    s_last_done = when;
    save_done();

    char text[32];
    format_time(when, text, sizeof text);
    ESP_LOGI(TAG, "Done at %s", text);
}

// Undo today's "done": go back to the press before it, so overdue flashing still works.
static void reset_done(time_t now)
{
    if (!clock_is_set(now) || !done_today(now)) {
        ESP_LOGI(TAG, "Reset: nothing done today");
        return;
    }
    s_last_done = s_prev_done;
    s_prev_done = 0;               // only one step of undo
    save_done();
    ESP_LOGI(TAG, "Reset: today's press cleared");
}

static void erase_done(void)
{
    s_last_done = s_prev_done = 0;
    save_done();
    ESP_LOGI(TAG, "All presses erased");
}

// Feedback patterns on the reminder LED, played without blocking the loop.
typedef struct { int flashes; int period_ms; } ack_pattern_t;
static const ack_pattern_t ACK_DONE = { 4, 500 };   // 4 flashes, 2 per second
static const ack_pattern_t ACK_RESET = { 10, 100 };  // 1 s fast flicker
static ack_pattern_t s_ack;

static void acknowledge(ack_pattern_t pattern)
{
    s_ack = pattern;
    s_ack_started = millis();
}

static void show_reminder_led(led_mode_t mode)
{
    int64_t ms = millis();
    bool on = false;
    int64_t since_ack = ms - s_ack_started;
    if (s_ack_started >= 0 && since_ack < (int64_t)s_ack.flashes * s_ack.period_ms) {
        on = (since_ack % s_ack.period_ms) < s_ack.period_ms / 2;
    } else {
        switch (mode) {
        case LED_OFF:      on = false; break;
        case LED_ON:       on = true; break;
        case LED_FLASH:    on = (ms % 1000) < 500; break;   // once a second
        case LED_NO_CLOCK: on = false; break;               // shown on the status LED
        case LED_SETUP:    on = (ms % 2000) < 1000; break;   // every 2 seconds
        case LED_LET_GO:   on = (ms % 100) < 50; break;     // ten times a second
        }
    }
    gpio_set_level(LED_PIN, on);
}

// Uses s_ntp_synced, not clock_is_set(): the RTC keeps the time across software,
// USB and flashing resets, so the clock can be set before Wi-Fi is up.
static void show_status_led(void)
{
    bool on;
    if (s_ntp_synced)             on = false;                     // time synced
    else if (wifi_is_connected()) on = true;                      // waiting for NTP
    else                          on = (millis() % 2000) < 1000;  // no Wi-Fi: slow flash
    gpio_set_level(STATUS_LED_PIN, on ? STATUS_LED_ON_LEVEL : !STATUS_LED_ON_LEVEL);
}

// --- button begin ---
typedef enum { BUTTON_NONE, BUTTON_SHORT, BUTTON_LONG, BUTTON_SETUP, BUTTON_SETUP_RELEASED } button_event_t;

// Debounced; `level` is 0 while pressed.
//   BUTTON_SHORT           let go before LONG_PRESS_MS
//   BUTTON_LONG            once, on reaching LONG_PRESS_MS while still held
//   BUTTON_SETUP           once, on reaching SETUP_PRESS_MS in the same hold: factory reset
//   BUTTON_SETUP_RELEASED  let go after BUTTON_SETUP
// Letting go between LONG_PRESS_MS and SETUP_PRESS_MS does nothing more.
static button_event_t button_event(int level, int64_t ms)
{
    static int stable = 1, last_read = 1;
    static int64_t changed_at = 0, pressed_at = 0;
    static button_event_t reached = BUTTON_NONE;    // the longest hold reached so far
    if (level != last_read) {
        last_read = level;
        changed_at = ms;
    }
    if (level != stable && ms - changed_at > 30) {
        stable = level;
        if (stable == 0) {
            pressed_at = ms;
            reached = BUTTON_NONE;
        } else if (reached == BUTTON_NONE) {
            return BUTTON_SHORT;
        } else if (reached == BUTTON_SETUP) {
            return BUTTON_SETUP_RELEASED;
        }
    }
    if (stable == 0 && reached == BUTTON_NONE && ms - pressed_at >= LONG_PRESS_MS) {
        return reached = BUTTON_LONG;
    }
    if (stable == 0 && reached == BUTTON_LONG && ms - pressed_at >= SETUP_PRESS_MS) {
        return reached = BUTTON_SETUP;
    }
    return BUTTON_NONE;
}
// --- button end ---

static void on_time_synced(struct timeval *tv)
{
    struct tm t;
    char text[32];
    localtime_r(&tv->tv_sec, &t);
    strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &t);
    ESP_LOGI(TAG, "Clock synced: %s", text);
    s_ntp_synced = true;
}

static void start_network(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.start = false;            // started once we have an IP address
    sntp.sync_cb = on_time_synced;
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));

    wifi_begin(s_nvs);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(nvs_open("reminder", NVS_READWRITE, &s_nvs));
    int64_t saved = 0;
    nvs_get_i64(s_nvs, "last_done", &saved);  // stays 0 on the first run
    s_last_done = (time_t)saved;
    saved = 0;
    nvs_get_i64(s_nvs, "prev_done", &saved);
    s_prev_done = (time_t)saved;

    setenv("TZ", TZ_INFO, 1);
    tzset();

    gpio_config_t led = {
        .pin_bit_mask = (1ULL << LED_PIN) | (1ULL << STATUS_LED_PIN),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&led));
    gpio_config_t button = {
        .pin_bit_mask = 1ULL << BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));

    start_network();

    bool press_pending = false;    // pressed before the clock was set
    int64_t pending_at = 0;
    bool let_go = false;           // held long enough to erase, waiting for the release

    while (true) {
        time_t now = time(NULL);

        button_event_t button = button_event(gpio_get_level(BUTTON_PIN), millis());
        if (button == BUTTON_SHORT) {
            if (clock_is_set(now)) {
                record_done(now);
            } else {
                press_pending = true;
                pending_at = millis();
            }
            acknowledge(ACK_DONE);
        } else if (button == BUTTON_LONG) {
            if (press_pending) {
                press_pending = false;
                ESP_LOGI(TAG, "Reset: cancelled the press waiting for the clock");
            } else {
                reset_done(now);
            }
            acknowledge(ACK_RESET);
        } else if (button == BUTTON_SETUP) {
            let_go = true;
            press_pending = false;
            erase_done();
            s_ntp_synced = false;       // wait for a fresh sync, like a new unit
            wifi_factory_reset();
        } else if (button == BUTTON_SETUP_RELEASED) {
            let_go = false;
        }

        wifi_poll();

        if (press_pending && clock_is_set(now)) {
            record_done(now - (time_t)((millis() - pending_at) / 1000));
            press_pending = false;
        }

        bool setting_up = !s_ntp_synced && (wifi_setup_is_open() || s_last_done == 0);
        if (let_go)          show_reminder_led(LED_LET_GO);
        else if (setting_up) show_reminder_led(LED_SETUP);
        else                 show_reminder_led(choose_mode(now));
        show_status_led();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
