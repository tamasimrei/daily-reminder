# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

An ESP-IDF firmware for an ESP32-C3 that reminds you to do something every day: an external reminder LED (GPIO4), the board's onboard status LED (GPIO8, active-low; shows Wi-Fi/NTP state), and one button (GPIO5, internal pull-up). The behavior table and wiring are in the header comment of `main/main.c`, and again in `README.md` ("What the LEDs mean", "How it behaves", and a Settings table that repeats the `#define` defaults). When behavior or defaults change, update both.

It's MIT licensed (`LICENSE`), with a "use at your own risk" disclaimer in the README and the `main.c` header. Keep both if those files are restructured.

## Build / flash

The toolchain is ESP-IDF v6.0.2 (installed at `~/.espressif/v6.0.2/esp-idf`, per `.vscode/settings.json`). Activate the environment first with `. ~/.espressif/tools/activate_idf_v6.0.2.sh` (the install is EIM-managed; `esp-idf/export.sh` fails looking for a missing python_env), then:

```sh
idf.py build
idf.py -p <PORT> flash monitor   # Ctrl+] exits the monitor
```

`set-target` isn't needed: `sdkconfig.defaults` pins the target (esp32c3) and 4 MB flash, and raises the web server's header limit for the setup page. `sdkconfig` and `build/` are generated. Defaults only seed a new `sdkconfig`, so changing them means editing the existing `sdkconfig` too. VS Code IntelliSense reads `build/compile_commands.json` via the local, git-ignored `.vscode/c_cpp_properties.json`. The build writes `build/daily-reminder.bin` (and `.elf`). There is no test suite and no linter configured.

The code is meant to build on ESP-IDF v5.1 or newer, not just v6.0.2 (the version with Wi-Fi setup has only been built on v6.0.2), so avoid APIs that exist only in v6.

The top-level `CMakeLists.txt` sets `KCONFIG_REPORT_VERBOSITY=quiet` (unless already set) to hide ESP-IDF's own Kconfig NOTEs. Build steps outside the CMake process get it through `RULE_LAUNCH_CUSTOM`: `ldgen`, which rereads `build/config.env`, and the bootloader subproject. Run with `KCONFIG_REPORT_VERBOSITY=default` to see the notes again.

## Architecture

`main/main.c` has the reminder, LEDs and button. `main/wifi.c` joins the saved network and runs the setup network. `main/setup.html` is the setup page, embedded in the firmware, so it can't load anything from the internet. `main/portal_util.c` is plain C (form, JSON and DNS parsing) that compiles on a computer.

Everything runs in a polling loop in `app_main` (10 ms tick), except the web server and DNS tasks while setup is open. Never block in the loop; LED patterns are derived from `millis()` (e.g. the "done" flashes key off `s_ack_started`). Opening and closing setup are the exceptions, and can hold it up for a moment. Other tasks only set flags: `s_ntp_synced` in `main.c`, and the `volatile` variables in `wifi.c`, which `wifi_poll()` acts on.

- **State**: `time_t s_last_done` and `s_prev_done` (the press before it), persisted in NVS (namespace `reminder`, keys `last_done`/`prev_done`) and reloaded at boot. `prev_done` exists so a reset can restore the earlier press and keep overdue detection working.
- **Button**: `button_event()` returns `BUTTON_SHORT` on release before `LONG_PRESS_MS` ("done"), `BUTTON_LONG` once on reaching it while still held (`reset_done`: one step of undo), `BUTTON_SETUP` once on reaching `SETUP_PRESS_MS` in the same hold (factory reset: presses and Wi-Fi), and `BUTTON_SETUP_RELEASED` when it's then let go. Between the last two, the LED flashes rapidly (`LED_LET_GO`). It takes the pin level and time as arguments, so it can be tested on a computer. LED feedback is an `ack_pattern_t` played by `show_reminder_led`.
- **Wi-Fi setup**: open exactly when no network is saved, so on a new unit or after a factory reset. The page's network is tried first and saved only if it gets an IP address. Setup closes 15 s after success.
- **New or erased**: `s_last_done == 0`. The LED flashes slowly (`LED_SETUP`) until the first NTP sync, then `choose_mode` keeps it on at any hour until the first press. A factory reset clears `s_ntp_synced` too, because the clock keeps running through it.
- **Setup address**: 4.3.2.1 on purpose. Some Android phones don't open the page on a private address, and some routers use 192.168.4.1. It's in `main/wifi.c` three times (`SETUP_IP`, `SETUP_URL`, `wifi_begin`), and also in `tools/setup_label.py` and the README.
- **Pure decision logic** sits between the `// --- logic begin ---` and `// --- logic end ---` markers: `reminder_day_time`, `done_today`, `choose_mode`. It depends only on `s_last_done`, `now`, and the libc `TZ`, with no ESP-IDF calls. Keep it that way so it stays separable from the hardware code.
- **"Reminder day"**: a day runs from `DAY_START_HOUR` (03:00) to 03:00 the next day, not midnight to midnight. `done_today` compares against the start of the current reminder day. `mktime` with `tm_isdst = -1` handles DST and day underflow.
- **Clock handling**: the time comes only from SNTP over Wi-Fi (`esp_netif_sntp`, started on `IP_EVENT_STA_GOT_IP`). `clock_is_set()` treats any epoch before 1700000000 as unset (LED_NO_CLOCK mode). The RTC keeps the time across software, USB and flashing resets (not power-on or the RST button), so the clock can already be set at boot, before Wi-Fi connects. That's why the status LED uses `s_ntp_synced`, set by the SNTP `sync_cb`, and not `clock_is_set()`. A button press before the clock is set is buffered (`press_pending`) and recorded later, backdated using `esp_timer`'s monotonic millis. The `ACK_DONE` feedback plays right away, even while the press is pending, and a long press while one is pending cancels it instead of calling `reset_done`.
- `record_done` ignores repeat presses within the same reminder day, so the first press's time is the one kept.

## Configuration

Most settings are `#define`s in the `Settings` block at the top of `main/main.c` (POSIX `TZ_INFO` string, reminder time, overdue threshold, pins).

The Wi-Fi network is stored in NVS (namespace `reminder`, keys `wifi_ssid`/`wifi_pass`) and set from the setup page. The driver's own storage is off (`WIFI_STORAGE_RAM`); `load_network()` moves over the copy left there by firmware that had the network built in.

The setup network's name and password come from `setup_wifi/setup_wifi.h`, made on the first build by `tools/setup_label.py` together with the QR label. That folder is git-ignored. Never commit it, and don't delete it: the printed label would stop matching. `tools/qrcodegen.py` is Project Nayuki's MIT-licensed library, unmodified.
