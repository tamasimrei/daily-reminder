# Daily reminder

A small ESP32-C3 unit that turns an LED on every morning until you press a button to say you've done it. It gets the time over Wi-Fi.

Use it for anything you need to do daily, such as taking your meds, watering the plants or feeding the cat.

It only knows about button presses, not whether you really did it.

## What the LEDs mean

**Reminder LED** (the external one):

| LED | Meaning |
|---|---|
| Off | Done today, not time yet, or the clock isn't set |
| On | It's past the reminder time (7:00) and the button hasn't been pressed. After first start or a factory reset, it's on at any hour once the time is synced, until the first press |
| Flashing once a second | More than 26 hours since the last recorded press (not before the first press ever) |
| 4 flashes, 2 per second, then off | Button press registered |
| Fast flicker for 1 second | Button held for 8 seconds: today's press is reset |
| Rapid flashing until you let go | Button held for 30 seconds: everything is erased |
| Slow flashing, once every 2 seconds | New or erased: waiting for Wi-Fi setup, then for the time |

**Status LED** (the blue one on the board):

| LED | Meaning |
|---|---|
| Slow flashing | Powered on, not connected to Wi-Fi yet |
| On | Connected to Wi-Fi, waiting for the time |
| Off | Time synced over the internet since startup, all good |

## Parts

- ESP32-C3 Super Mini
- LED and a 330 Ω resistor (220 Ω to 1 kΩ is fine)
- Push button
- USB charger (it stays on Wi-Fi, so a battery would drain quickly)

## Wiring

Seen from the front: chip and buttons facing you, USB at the top.

```
                 ┌───[USB]───┐
  button ───── 5 │●         ●│ 5V
               6 │●         ●│ G ────── GND for LED and button
               7 │●         ●│ 3.3
               8 │●         ●│ 4 ────── 330 Ω ── LED long leg
               9 │●         ●│ 3
              10 │●         ●│ 2
              20 │●         ●│ 1
              21 │●         ●│ 0
                 └───────────┘
```

- **LED:** GPIO4 → resistor → long leg; short leg → GND
- **Button:** GPIO5 → button → GND. The internal pull-up is used, so no resistor. On a four-leg button, use two diagonally opposite legs.
- **Status LED:** the board's own blue LED on GPIO8. Nothing to wire.

Avoid GPIO2, 8 and 9 if you change pins: they affect how the C3 boots.

## Wi-Fi setup

The light has its own Wi-Fi network for setup, and a QR code to join it.

1. The first build makes `setup_wifi/label.svg`. Open it in a browser, print it at 100% (42 x 32 mm) and stick it on the bottom of the housing, between the feet.
2. A new light opens setup by itself. To set it up again, hold the button for 30 seconds (see [Factory reset](#factory-reset)). The LED flashes slowly during setup.
3. Scan the QR code with your phone's camera and join **Reminder-Setup**. The setup page should open by itself. If it doesn't, stay on that Wi-Fi and open `http://4.3.2.1`.
4. Pick your network, type its password and tap **Connect**. Once the light has the time, the LED stops flashing and stays on, as if you haven't done today's task yet. Press the button when you have.

Good to know:

- A network is saved only once the light has connected to it.
- The setup password is random and stays the same for later builds. It's in the git-ignored `setup_wifi` folder, so keep that folder: without it, the next build makes a new password and the printed label stops working.
- For another unit, run `python tools/setup_label.py --new setup_wifi`, then build, flash and print its own label.
- The Wi-Fi password is stored unencrypted in the light's flash memory.

### Factory reset

Hold the button for 30 seconds, until the LED flashes rapidly, then let go. This erases the Wi-Fi details and all press times, and opens setup. Once the time is synced again, the LED stays on until you press the button. There's no undo. The QR label stays valid.

If you've already done today's task, press the button once after setup so the light doesn't remind you again.

## Settings

Wi-Fi is set from a phone, see [Wi-Fi setup](#wi-fi-setup). Everything else is at the top of `main/main.c`:

| Setting | Default | Meaning |
|---|---|---|
| `TZ_INFO` | US Pacific | POSIX time zone string, including daylight saving |
| `REMIND_HOUR`, `REMIND_MINUTE` | 7:00 | When the LED turns on |
| `DAY_START_HOUR` | 3 | A press from this hour on counts for the new day |
| `OVERDUE_SECONDS` | 26 hours | When the LED starts flashing |
| `LONG_PRESS_MS` | 8000 | How long to hold the button to reset today's press |
| `SETUP_PRESS_MS` | 30000 | How long to hold the button for a factory reset |
| `LED_PIN`, `BUTTON_PIN` | GPIO4, GPIO5 | See Wiring |
| `STATUS_LED_PIN`, `STATUS_LED_ON_LEVEL` | GPIO8, 0 | Onboard LED and the level that lights it (0 = active-low) |

## Build and flash

Needs ESP-IDF v5.1 or newer. The build with Wi-Fi setup has been checked on v6.0.2. The project already targets the ESP32-C3, so `set-target` isn't needed.

```bash
. <your esp-idf folder>/export.sh      # once per terminal (see below for EIM installs)
ls /dev/cu.usb*                        # find the port (macOS)
idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

If ESP-IDF was installed with the ESP-IDF Installation Manager (EIM) or the VS Code extension, `export.sh` may fail with "Python virtual environment … not found". Use the activation script instead, for example `. ~/.espressif/tools/activate_idf_v6.0.2.sh`.

Press `Ctrl+]` to leave the monitor. After switching ESP-IDF versions, run `idf.py fullclean` first.

### VS Code IntelliSense

If VS Code shows "#include errors detected. Please update your includePath", point the C/C++ extension at the compile commands that the build writes. Create `.vscode/c_cpp_properties.json`:

```json
{
    "configurations": [
        {
            "name": "ESP-IDF",
            "compileCommands": "${workspaceFolder}/build/compile_commands.json",
            "cStandard": "gnu17"
        }
    ],
    "version": 4
}
```

Then run **Developer: Reload Window** from the Command Palette. If the errors remain, also run **C/C++: Reset IntelliSense Database**.

- `build/compile_commands.json` exists only after a build, so build once after a fresh clone or `idf.py fullclean`.
- You can also add `"compilerPath"` with the full path to `riscv32-esp-elf-gcc`. It's under `~/.espressif/tools/riscv32-esp-elf/`, and the version folder changes with each ESP-IDF release, so update it when you upgrade.
- `.vscode/` is git-ignored, so this file stays on your machine.

## How it behaves

- **Early press:** a press from 3:00 am on counts for that day, so the LED stays off at 7:00.
- **Late press:** a press before 3:00 am counts for the previous day.
- **Second press on the same day:** ignored; the first time is kept.
- **Missed day:** flashes until the button is pressed, including overnight.
- **First start or factory reset:** the LED flashes slowly until the time is synced, then stays on at any hour, as if the button hasn't been pressed yet today. It never shows the overdue flashing before the first press. A press during setup counts, so the LED then goes off after the sync.
- **Power cut:** the last press time is saved, but the clock needs Wi-Fi again after a restart. A software reset or a reflash keeps the clock running, so the reminder LED works right away. The status LED still waits for a fresh sync.
- **Press before the clock is set:** remembered, then recorded once the time is known.
- **Pressing the button:** a press counts when you let go of the button.
- **Accidental press:** hold the button for 8 seconds. The LED flickers and today's press is cleared, so the reminder comes back as if you hadn't pressed. The previous day's press time is restored, so overdue flashing still works. There's only one step of undo. A long press before the clock is set cancels the press waiting to be recorded.

## Troubleshooting

- **The setup page doesn't open:** check that the phone is still on **Reminder-Setup**, then open `http://4.3.2.1` in the browser. If the phone asks whether to stay on a network without internet, say yes.
- **The phone drops off the setup network while connecting:** this can happen, because the light moves to your network's channel. Watch the LED: when it stops flashing and stays on, it worked.
- **No port listed:** try another USB cable; many only carry power.
- **Can't connect to flash:** hold BOOT, tap RST, release BOOT, then flash again. Tap RST when it finishes.
- **LED never lights:** turn it around.
- **Status LED does the opposite of the table:** your board's LED is active-high. Set `STATUS_LED_ON_LEVEL` to 1.
- **Status LED stays on:** Wi-Fi is connected but the time server can't be reached. Check that the network allows NTP (UDP port 123).
- **"Wi-Fi disconnected, retrying" repeats:** check that the router is on and the network is 2.4 GHz. If its name or password changed, do a factory reset and set up the Wi-Fi again. Some Super Mini boards have trouble at full transmit power; if so, add this after both `esp_wifi_start()` calls in `main/wifi.c`:

  ```c
  ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(34));  // 8.5 dBm
  ```

- **"Detected size larger than the one in the image header" warning:** the project is set for 4 MB of flash, which is what Super Mini boards have. If your board has more, change the flash size in `idf.py menuconfig` → Serial flasher config, or in `sdkconfig.defaults`.

## Use at your own risk

This is a hobby project. It can fail without warning: the power goes out, Wi-Fi or the time server is unreachable, the clock is wrong, a part breaks, someone presses the button by accident, or the code has a bug.

Don't rely on it as your only reminder for anything where forgetting, being late or doing it twice could cause harm.

If you build, use, change or share this design or code, you do so entirely at your own risk. The author accepts no responsibility or liability of any kind for missed, late or wrong reminders, or for any harm, injury, loss or damage that results from using or relying on it.

## License

MIT, see [LICENSE](LICENSE). The software and the hardware design are provided "as is", without warranty of any kind.
