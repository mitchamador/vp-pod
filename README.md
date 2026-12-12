# esPod

An ESP32-based Bluetooth adapter that emulates an Apple iPod for Audi MMI 3G systems.

Unlike a generic A2DP receiver, this project is focused on seamless integration with the original Audi MMI 3G user interface. The goal is to make Bluetooth audio behave as closely as possible to a real iPod connected through the AMI interface.

## Features

* Bluetooth A2DP audio streaming through a native ESP-IDF/Bluedroid backend, built against a patched ESP-IDF 6.1.0 that adds AAC/aptX codec support
* AVRCP playback control, with automatic reconnection to the last known device
* Track, artist, album and playback status synchronization
* iPod Accessory Protocol (iAP) emulation
* Optimized for Audi MMI 3G
* Playlist navigation with **Previous / Current / Next** track support
* Improved metadata synchronization for reliable track change notifications
* Audio output automatically reconfigures to the negotiated sample rate/bit depth/channel count, rather than assuming fixed CD-quality SBC
* Persistent, runtime-configurable settings (seek-as-volume, peer-name usage, track-position and zero-volume workarounds, suspend timeout, ...) stored in NVS — no longer build-time-only `#define`s
* Built-in web UI (WiFi access point mode) for changing settings, forgetting paired Bluetooth devices and updating the firmware over the air - see [Web UI](#web-ui)
* `Disabled` / `Suspended` / `Enabled` connection state machine: a brief Bluetooth dropout no longer causes the MMI to switch away from the active source — DCD stays asserted and UART keeps responding until a configurable grace period elapses
* Platform abstraction layer, which made the migration from Arduino to native ESP-IDF possible

## Project goals

The primary objective of this project is not simply Bluetooth audio playback.

The focus is to provide an experience that is as close as possible to using a genuine iPod with Audi MMI 3G.

In particular, the project aims to:

* display complete metadata in the MMI interface;
* provide smooth playback control from the vehicle;
* maintain proper synchronization between Bluetooth playback and iAP state;
* support the Audi MMI 3G playlist model consisting of:

  * Previous track
  * Current track
  * Next track
* keep the implementation independent of a specific Bluetooth stack whenever possible.

## Architecture

The project is being gradually refactored into independent modules, each exposed to the iAP core through a small interface rather than a concrete implementation:

* **UART interface** (`IUart`) — `ArduinoUart` / `EspIdfUart`
* **Platform abstraction** (`platform::` namespace) — time (`time_now_ms`/`delay_ms`) and GPIO (`gpio_configure`/`gpio_write`/`gpio_read`), each independently switchable between the Arduino and ESP-IDF implementation
* **Bluetooth backend** (`IBluetoothPlaybackSource` / `IBluetoothSourceEvents`) — outgoing playback commands and incoming connection/metadata/position events, decoupled from any specific Bluetooth stack:
  * `Esp32A2dpBluetoothSource`, backed by the [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) library (Arduino; not built any more, see the note below)
  * `NativeA2dpBluetoothSource`, backed by a native ESP-IDF/Bluedroid wrapper (`NativeA2dpBluetoothSink`)
* **Audio output** (`IAudioOutput`) — where decoded PCM actually goes, reconfigurable on the fly as the negotiated codec format changes:
  * `Esp32I2sAudioOutput` (AudioTools `I2SStream`)
  * `NativeI2sAudioOutput` (ESP-IDF `i2s_std` driver)
* **Persistent settings** (`storage::` namespace) — get/set bool/int/string values backed by NVS on both Arduino (`ArduinoNvs`) and native (`nvs_*` APIs); each component (`esPod`, Bluetooth backend, audio output) loads its own settings via an explicit `loadSettingsFromStorage()` rather than reading storage from a constructor, since globals are constructed before NVS is ready

The iAP core (`esPod` and the `L0x0x` command handlers) talks only to these interfaces and has no knowledge of Arduino, a specific Bluetooth library, or a specific I2S driver.

Note: the `pioarduino` (Arduino framework) build profile has been removed, so the Arduino-based implementations above (`ArduinoUart`, `Esp32A2dpBluetoothSource`, `Esp32I2sAudioOutput`, the `ArduinoNvs` storage) are not built by any profile at the moment. Only the native ESP-IDF implementations are built and tested.

## Project status

The project is under active development. The native ESP-IDF backend is functional, including automatic reconnection, and is the only one built now: the `pioarduino` (Arduino framework) profile has been removed, and the project builds against a patched ESP-IDF 6.1.0 with AAC/aptX codec support.

Current work is mainly focused on:

* validating the native ESP-IDF backend on real hardware (reconnect behavior, metadata reliability, audio output across different codecs);
* removing remaining Arduino framework dependencies from the iAP core and shared utility code;
* migrating off deprecated ESP-IDF APIs (legacy I2S driver already replaced with `i2s_std`);
* unifying code style across the codebase;
* improving AVRCP metadata handling.

## Hardware

The reference build is a generic **ESP32 NodeMCU** dev board plus a **UDA1334A** I2S DAC breakout, wired directly into an Audi MMI 3G's AMI connectors (12-pin "C" connector and 4-pin USB connector) - no level shifter is needed, since the MMI's iPod/AMI lines are already 3.3V logic.

The pins below match the defaults in `main.cpp` for this build (the non-AUDIOKIT / "Sandwich Carrier Board" path); an alternate AudioKit-board build path also currently exists in the code but isn't the focus going forward.

### ESP32 ↔ Audi MMI 3G

| ESP32 | MMI connector, pin | Signal | Notes |
|---|---|---|---|
| GPIO16 (UART RX) | 12-pin "C", pin 12 | iPod data TX (MMI → ESP32) | |
| GPIO17 (UART TX) | 12-pin "C", pin 11 | iPod data RX (ESP32 → MMI) | |
| GPIO5 | 4-pin USB, pin 2 | iPod detected (DCD) | only wired/driven when built with `ENABLE_ACTIVE_DCD`; reflects esPod's `Disabled`/`Suspended`/`Enabled` state |
| 5V | 12-pin "C", pin 3 | USB +5V | powers the ESP32 |
| GND | 12-pin "C", pin 4 | USB ground | |
| — | 12-pin "C", pin 6 | Detect, 1kΩ to ground | passive strap, **not** wired to the ESP32 - just tells the MMI an AMI accessory is present, independent of the GPIO5 DCD line above |
| — | 12-pin "C", pin 8 | Audio shield | tie to chassis/ground if desired; not required |
| — | 4-pin USB, pins 1/3/4 (D+/D−/Earth) | — | not used by esPod - only relevant if you also pass a USB flash drive through to the MMI, unrelated to this project |

### ESP32 ↔ UDA1334A (I2S audio out)

The UDA1334A's analog output feeds the MMI's own audio-in pins on the same 12-pin connector, the same way a real iPod would.

| ESP32 | UDA1334A | Notes |
|---|---|---|
| GPIO27 | BCLK | |
| GPIO25 | WSEL (LRCLK) | |
| GPIO26 | DIN | |
| 5V | VIN | |
| GND | GND | UDA1334A generates its own system clock - no MCLK pin to wire |

| UDA1334A | MMI connector, pin | Signal |
|---|---|---|
| LOUT | 12-pin "C", pin 7 | Audio left |
| ROUT | 12-pin "C", pin 2 | Audio right |
| AGND | 12-pin "C", pin 1 | Audio ground |

Onboard LED (`LED_BUILTIN`, GPIO2) needs no external wiring.

## Build

The project is built with PlatformIO as a native ESP-IDF project (`framework = espidf`, environment `bt-codecs`) against a patched ESP-IDF 6.1.0 that adds AAC/aptX codec support (see [the patched ESP-IDF releases](https://github.com/mitchamador/ESP32-A2DP-SINK-WITH-CODECS-UPDATED/releases)). The `pioarduino` (Arduino framework) profile has been removed.

```bash
pio run -e bt-codecs
```

The first build downloads the pioarduino platform package (currently `61.04.00-RC1`), the patched ESP-IDF and the managed `espressif/cjson` component (declared in `src/idf_component.yml`; cJSON is no longer part of the ESP-IDF core), so it needs internet access. The build output (`firmware.bin`, `bootloader.bin`, `partitions.bin`, `ota_data_initial.bin`) ends up in `.pio/build/bt-codecs/`. See `platformio.ini` and `sdkconfig.defaults` for the build configuration; the GitHub Actions workflow builds the same environment.

## ESP32 Flashing Instructions

You can always download the compiled `.zip` archives for your environment from the [Latest Releases](https://github.com/mitchamador/vp-pod/releases/latest) page. 

Extract the downloaded ZIP archive and use one of the tools below to flash your device.

⚠️ **Required Memory Offsets:**

| File | Partition Offset |
| :--- | :--- |
| `bootloader.bin` | **`0x1000`** |
| `partitions.bin` | **`0x8000`** |
| `ota_data_initial.bin` | **`0xe000`** |
| `firmware.bin` | **`0x10000`** |

The flash has two application (OTA) slots. `firmware.bin` goes to the first one (`0x10000`), the second slot (`0x200000`) is filled by over-the-air updates, and `ota_data_initial.bin` initializes the OTA data partition, so the first slot is the active one. Flashing over USB is needed for the first installation and when the bootloader or the partition table changes; later firmware updates can be done from the [Web UI](#firmware-update-ota) without a cable.

#### Method 1: Via Web Browser (Recommended)
1. Open [ESP Tool](https://espressif.github.io/esptool-js/) in Google Chrome or Microsoft Edge.
2. Connect your ESP32 to the PC via USB and click **Connect** (select your COM port).
3. Add all four files (`bootloader.bin`, `partitions.bin`, `ota_data_initial.bin`, `firmware.bin`) using the **Add File** button.
4. Enter their respective offsets shown in the table above.
5. Click **Erase Flash** to clear flash when flashing first time, then click **Program** and wait for the process to complete.

#### Method 2: Command Line (Linux, macOS, Windows)
If you have Python installed, you can use the official CLI tool:
1. Open your terminal inside the extracted folder.
2. Install `esptool` (if not installed yet):
   ```bash
   pip install esptool
   ```
3. Run the following command to erase the flash (if needed) and upload new firmware (replace `/dev/ttyUSB0` with your actual serial port):
   ```bash
   esptool.py --chip esp32 --port /dev/ttyUSB0 --baud 921600 erase_flash
   esptool.py --chip esp32 --port /dev/ttyUSB0 --baud 921600 write_flash -z 0x1000 bootloader.bin 0x8000 partitions.bin 0xe000 ota_data_initial.bin 0x10000 firmware.bin
   ```

#### Method 3: Via Flash Download Tool (Windows)
1. Download and run [Espressif Flash Download Tool](https://docs.espressif.com/projects/esp-test-tools/en/latest/esp32/production_stage/tools/flash_download_tool.html).
2. Select Chip Type: **ESP32** (WorkMode: *Developer*).
3. In the top rows, select the paths to the four files and enter their offsets.
4. Check the **checkboxes** next to all four files.
5. Select your **COM port** and set the speed (BaudRate) to `115200` or `921600`.
6. Click **ERASE** to clear flash when flashing first time, then click **START** to flash the device.

## Web UI

Settings, the list of paired Bluetooth devices and firmware updates are available through a built-in web page. It runs in a separate **AP mode**: the device starts a WiFi access point and does *not* start the Bluetooth player. WiFi and A2DP cannot run together (audio and metadata get lost, connections fail), so the two modes are mutually exclusive.

### Entering AP mode

Either of these reboots the device into AP mode:

* hold `SWITCH_MODE_KEY` for longer than `MODE_SWITCH_HOLD_MS` (5 s by default);
* toggle Shuffle on the head unit 4 times in a row (no more than `MODE_SWITCH_GESTURE_WINDOW_MS`, 3 s, between toggles) - for boards without a button.

Then connect to the `vp-pod-XXXXXX` network (the suffix is the last bytes of the MAC address), default password `PASSW0RD`, and open `http://192.168.4.1`.

To leave AP mode, press **Restart to normal mode** on the page. If nobody uses the page for `AP_IDLE_TIMEOUT_S` seconds (600 by default), the device restarts into normal mode by itself. While the page is open and visible in the browser it pings the device every 30 s, so the timeout does not fire under someone who is still using it; a phone that left the network or locked its screen stops pinging. Set it to 0 to disable the timeout.

### What the page offers

* **Paired devices** - the list of Bluetooth bonds (MAC address and, if it was received on connect, the name) with a **Forget** button. This is a real unpair: the bond is removed from the Bluetooth stack and the device stops being the auto-reconnect target.
* **Settings** - seek mode, track position and zero-volume workarounds, use of the peer name, iPod name, suspend timeout, track title transliteration, Bluetooth name, AP SSID and password. Changes are saved to NVS and applied after the restart into normal mode; the AP SSID and password apply the next time AP mode is entered.
* **Firmware update** - upload of a firmware `.bin`, see below.

### Firmware update (OTA)

Upload is available only if the AP password **the access point was started with** is not empty, is at least 8 characters long and is not the default (`AP_PASSWORD_DEFAULT`). Changing the password on the page is not enough: the new password takes effect the next time AP mode is entered, and only then does upload become available.

* Upload the `firmware.bin` of the new release (or your own build). The project name inside the image is checked, so an image of some other project is rejected.
* Only the application is updated over the air: the bootloader, the partition table and the OTA data are not. If a release changes them, flash the full set over USB (see above).
* The image is written to the inactive slot, the running firmware is not touched. On any error (dropped connection, broken file, flash write error) the device keeps running the old firmware.
* Rollback: a freshly flashed image confirms itself after `APP_VALIDATE_AFTER_MS` (10 s) of uptime. If the device resets earlier (crash on startup, power removed), the bootloader returns to the previous firmware.
* Rollback is enabled in `sdkconfig.defaults` (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`), which is part of the bootloader, so flash `bootloader.bin` from the same release.

### Build options (`esPod_conf.h`)

| Macro | Default | Purpose |
|---|---|---|
| `MODE_SWITCH_HOLD_MS` | 5000 | `SWITCH_MODE_KEY` hold time to enter AP mode |
| `MODE_SWITCH_GESTURE_TOGGLE_COUNT` | 4 | Shuffle toggles needed to enter AP mode |
| `MODE_SWITCH_GESTURE_WINDOW_MS` | 3000 | maximum pause between Shuffle toggles |
| `AP_SSID_PREFIX` | `vp-pod` | access point name prefix |
| `AP_PASSWORD_DEFAULT` | `PASSW0RD` | default AP password (firmware upload is disabled while it is in use) |
| `AP_IDLE_TIMEOUT_S` | 600 | automatic exit from AP mode without activity, 0 disables |
| `APP_VALIDATE_AFTER_MS` | 10000 | uptime after which a new image confirms itself |

### Internals

* `network` brings up the access point; `webui` is the HTTP server and API (`/api/settings`, `/api/devices`, `/api/forget`, `/api/info`, `/api/ota`, `/api/restart`); the page itself is in `webui_page.h`.
* `btbonds` is a minimal idle Bluetooth stack (controller and Bluedroid only, no A2DP, neither discoverable nor connectable) that exists solely to read and clear the bond table in AP mode.
* `PeerNameCache.h` is the cache of paired device names (`pn_*` keys in the `a2dp` NVS namespace); it is written by the Bluetooth backends on connect and read and cleared by `btbonds`. The bond table of the stack is the source of truth, the cache only adds names.
* The last connection (the auto-reconnect target) is stored in NVS (`last_bda` key in the `a2dp` namespace); `btbonds::forget()` clears it together with the bond.

## Origin

This project originated as a fork of **martinroger/ipodesp32**.

The original source tree was cleaned up and the project has since evolved independently with a focus on Audi MMI 3G compatibility, modular architecture, and platform abstraction.

The project is fully open-source and officially licensed under the permissive **MIT License**. You are free to use, modify, and redistribute this firmware for any purpose, including commercial projects, as long as the original copyright notice is included.
