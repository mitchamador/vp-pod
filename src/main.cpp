#include "esPod.h"
#include "esp_mac.h"
#include "network.h"
#ifndef ARDUINO
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "webui.h"
#include "btbonds.h"
#endif
#include <string>
#ifdef ARDUINO
#include "AudioTools.h"
#include "BluetoothA2DPSink.h"
#include "Esp32A2dpBluetoothSource.h"
#include "Esp32I2sAudioOutput.h"
#else
#include "nvs_flash.h"
#include "NativeA2dpBluetoothSink.h"
#include "NativeA2dpBluetoothSource.h"
#include "NativeI2sAudioOutput.h"
#endif

#ifdef USE_SD
#include "sdLogUpdate.h"
bool sdLoggerEnabled = false;
#endif

#pragma region Board IO Macros
// LED Logic inversion
#ifndef INVERT_LED_LOGIC
#define INVERT_LED_LOGIC(stateBoolean) stateBoolean
#else
#undef INVERT_LED_LOGIC
#define INVERT_LED_LOGIC(stateBoolean) !stateBoolean
#endif

// DCD Logic inversion
#ifndef INVERT_DCD_LOGIC
#define INVERT_DCD_LOGIC(stateBoolean) stateBoolean
#else
#undef INVERT_DCD_LOGIC
#define INVERT_DCD_LOGIC(stateBoolean) !stateBoolean
#endif

// DCD control pin to pretend there is a physical disconnect
#if defined(ENABLE_ACTIVE_DCD) && !defined(DCD_CTRL_PIN)
#define DCD_CTRL_PIN 5
#endif
#pragma endregion

#pragma region Audio output + Bluetooth backend wiring
// Audio output routing (I2S/codec) is board-specific and stays here, same
// as before - only the A2DP/AVRCP protocol handling moved into
// Esp32A2dpBluetoothSource.

#ifdef AUDIOKIT

#include "AudioBoard.h"
#include "AudioTools/AudioLibs/I2SCodecStream.h"
AudioInfo info(44100, 2, 16);
DriverPins minimalPins;
AudioBoard minimalAudioKit(AudioDriverES8388, minimalPins);
I2SCodecStream i2s(minimalAudioKit);
BluetoothA2DPSink a2dp_sink(i2s);

#ifdef USE_ALT_SERIAL
#define USE_SERIAL_1

#ifndef UART1_RX
#define UART1_RX 19
#endif

#ifndef UART1_TX
#define UART1_TX 22
#endif

#else // Use main Serial
#define USE_SERIAL_0
#endif

#else // Case not using the audiokit, like Sandwich Carrier Board
#define USE_SERIAL_1

#ifndef UART1_RX
#define UART1_RX 16
#endif

#ifndef UART1_TX
#define UART1_TX 17
#endif

#ifndef UART1_RST
#define UART1_RST 13
#endif

#ifdef ARDUINO
I2SStream i2s;
Esp32I2sAudioOutput audioOutput(i2s, 27, 25, 26); // bck, ws, data - see old initializeAudioOutput() pin values
#else
NativeI2sAudioOutput audioOutput(I2S_NUM_0, 27, 25, 26);
#endif

#endif

#ifdef ARDUINO
BluetoothA2DPSink a2dp_sink;
#else
NativeA2DPSink a2dp_sink;
#endif


// On AUDIOKIT boards a2dp_sink already writes into i2s directly, so the
// backend doesn't need a separate IAudioOutput (nullptr). On other boards
// the backend writes into it manually from its raw stream-reader callback.
#ifdef AUDIOKIT
Esp32A2dpBluetoothSource btSource(a2dp_sink);
#else
#ifdef ARDUINO
Esp32A2dpBluetoothSource btSource(a2dp_sink, &audioOutput);
#else
NativeA2dpBluetoothSource btSource(a2dp_sink, &audioOutput);
#endif
#endif

#pragma endregion

#pragma region Serial Initialization

#if defined(ARDUINO) && !defined(USE_ESP_IDF_SERIAL)

#include "ArduinoUart.h"
#ifdef USE_SERIAL_0
HardwareSerial ipodSerial(0);
#elifdef USE_SERIAL_1
HardwareSerial ipodSerial(1);
#else
#error "Unknown serial"
#endif

ArduinoUart uart(ipodSerial);

#else

#include "EspIdfUart.h"
// Pins/baud rate are configured right here, synchronously, in the
// constructor - not deferred to initializeSerial() later in setup(). esPod
// (declared right below) spawns an RX task from its own constructor, and
// that task starts calling uart.available() immediately; deferring the
// actual uart_driver_install() to later in setup() raced against it and
// produced a stream of "uart driver error" log spam until setup() caught up.
#ifdef USE_SERIAL_0
EspIdfUart uart(UART_NUM_0, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, IPOD_SERIAL_BAUDRATE);
#elifdef USE_SERIAL_1
EspIdfUart uart(UART_NUM_1, UART1_RX, UART1_TX, IPOD_SERIAL_BAUDRATE);
#else
#error "Unknown serial"
#endif

#endif

esPod espod(uart);

#pragma endregion

#pragma region Helper Functions declaration
void initializeSDCard();
void initializeSerial();
void initializeAudioOutput();
void initializeStorage();
std::string resolveBtSinkName();
#ifndef ARDUINO
std::string resolveApSsid();
std::string resolveApPassword();
#endif
#pragma endregion

#ifndef ARDUINO
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void setup();
void loop();

void arduinoTask(void *pvParameters) {
	setup();
	while (1) {
		loop();
		vTaskDelay(pdMS_TO_TICKS(1)); 
	}
}

extern "C" void app_main() {
    xTaskCreatePinnedToCore(
        arduinoTask,
        "ArduinoTask",
        8192,
        NULL,
        5,
        NULL,
        1
    );
}
#endif

void setup()
{
// If available, reset the UART1 transceiver
#ifdef UART1_RST
	platform::gpio_configure(UART1_RST, platform::PinMode::Output);
	platform::gpio_write(UART1_RST, platform::PinLevel::Low);
#endif

#ifdef LED_BUILTIN
	platform::gpio_configure(LED_BUILTIN, platform::PinMode::Output);
	platform::gpio_write(LED_BUILTIN, INVERT_LED_LOGIC(platform::PinLevel::Low));
#endif

#ifdef SWITCH_MODE_KEY
	platform::gpio_configure(SWITCH_MODE_KEY, platform::PinMode::Input);
#endif

#ifdef ENABLE_ACTIVE_DCD
	platform::gpio_configure(DCD_CTRL_PIN, platform::PinMode::Output);
	platform::gpio_write(DCD_CTRL_PIN, INVERT_DCD_LOGIC(platform::PinLevel::High)); // Logic is inverted
#endif

#ifdef ARDUINO
	esp_log_level_set("*", ESP_LOG_NONE);
#endif

	initializeSDCard();

	// Inform of possible errors that led to a reset
	ESP_LOGI("RESET", "Reset reason: %d", esp_reset_reason());
	platform::delay_ms(5);

	// Publish build information
	ESP_LOGI("BUILD_INFO", "env:%s\t date: %s\t time: %s", PIOENV, __DATE__, __TIME__);
	platform::delay_ms(5);
	ESP_LOGI("VERSION", "%s", VERSION_STRING);
	platform::delay_ms(5);
	ESP_LOGI("BRANCH", "%s", VERSION_BRANCH);
	platform::delay_ms(5);

	initializeAudioOutput();

	initializeStorage();

#ifndef ARDUINO
	// SWITCH_MODE_KEY (5s hold) or the Shuffle gesture (see L0x04.cpp) can
	// set this the *previous* boot and force a restart - reset immediately
	// so a crash or a plain power cycle while in AP mode self-heals back to
	// normal BT mode next boot, rather than getting stuck.
	bool bootIntoAp = storage::getBool(SettingsKeys::BootAp, false);
	if (bootIntoAp) storage::setBool(SettingsKeys::BootAp, false);

	// Running WiFi/the web UI alongside Bluetooth doesn't work on this
	// board - not just the earlier boot-time coexistence crash on
	// pioarduino, but confirmed on bt-codecs too: with both up at once,
	// audio silently doesn't play and metadata silently isn't received,
	// no errors logged anywhere. So the two are now mutually exclusive at
	// the boot level instead of both starting every time (BootAp above).
	if (bootIntoAp)
	{
		ESP_LOGI("SETUP", "BootAp set - starting AP/web-UI mode, Bluetooth stays off this boot");

		ESP_LOGI("HEAP", "free internal before WiFi AP: %u bytes (largest block %u)",
			(unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
			(unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

		std::string apSsid = resolveApSsid();
		std::string apPassword = resolveApPassword();
		network::startAccessPoint(apSsid.c_str(), apPassword.c_str());

		// Minimal idle BT stack (controller + Bluedroid only - no A2DP, not
		// connectable/discoverable) so the web UI can read/clear the bond
		// table. Brought up after the AP, same order that's confirmed to boot
		// cleanly on bt-codecs. Failure is non-fatal: /api/devices just
		// reports "unavailable" and everything else keeps working.
		if (!btbonds::init())
			ESP_LOGW("SETUP", "minimal BT stack failed - device list unavailable this boot");

		ESP_LOGI("HEAP", "free internal after minimal BT: %u bytes (largest block %u)",
			(unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
			(unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

		webui::start(apPassword.c_str());
	}
	else
#endif
	{
		espod.attachPlaybackSource(btSource);

		std::string btSinkName = resolveBtSinkName();
		btSource.begin(btSinkName.c_str());
	}

#ifdef UART1_RST // Re-enable the UART1 transceiver if available
	platform::gpio_write(UART1_RST, platform::PinLevel::High);
#endif
	initializeSerial();

	ESP_LOGI("SETUP", "setup() finished");
}

void loop()
{

#ifdef SWITCH_MODE_KEY
	
	// bt-codecs: holding SWITCH_MODE_KEY for MODE_SWITCH_HOLD_MS boots into
	// AP/web-UI mode next reboot. pioarduino: same key, unchanged old
	// behavior (forget the last BT connection after 10s) - it has no web UI
	// to move "forget connection" into, so this stays here for that target.
	static uint32_t start_key_pressed = 0;
	static bool key_action_done;
	
	if (platform::gpio_read(SWITCH_MODE_KEY) == platform::PinLevel::Low)
	{
		if (start_key_pressed != 0) {
#ifndef ARDUINO
			if (!key_action_done && platform::time_now_ms() - start_key_pressed > MODE_SWITCH_HOLD_MS)
			{
				ESP_LOGI("MAIN", "SWITCH_MODE_KEY held - rebooting into AP/web-UI mode");
				key_action_done = true;
				storage::setBool(SettingsKeys::BootAp, true);
				platform::system_restart();
			}
#else
			if (!key_action_done && platform::time_now_ms() - start_key_pressed > 10000)
			{
				ESP_LOGI("MAIN", "Clean last connection");
				espod.forgetBtConnection();
				key_action_done = true;
			}
#endif
		}
		else
		{
			start_key_pressed = platform::time_now_ms();
		}
	}
	else
	{
		start_key_pressed = 0;
		key_action_done = false;
	}
#endif

#ifndef ARDUINO
	// An image that was just flashed over OTA boots as "pending verify" (app
	// rollback is enabled) and the bootloader reverts it on the next reset
	// unless we confirm it here. Doing it after APP_VALIDATE_AFTER_MS of
	// uptime rather than at the top of setup() means an image that crashes
	// during init or shortly after never confirms itself and gets rolled
	// back. A no-op (error, ignored) for a serial-flashed image, which has
	// no pending state.
	static bool appValidated = false;
	if (!appValidated && platform::time_now_ms() > APP_VALIDATE_AFTER_MS)
	{
		appValidated = true;
		esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
		ESP_LOGI("MAIN", "app marked valid: %s", esp_err_to_name(err));
	}
#endif

#ifdef LED_BUILTIN
  	platform::gpio_write(LED_BUILTIN, INVERT_LED_LOGIC(espod.isDisabled() ? platform::PinLevel::Low : platform::PinLevel::High));
#endif
#ifdef ENABLE_ACTIVE_DCD
	platform::gpio_write(DCD_CTRL_PIN, INVERT_DCD_LOGIC(espod.isDisabled() ? platform::PinLevel::High : platform::PinLevel::Low));
#endif

	platform::delay_ms(10);
}

#pragma region Helper Function Definitions
/// @brief Attempts to initialize the SD card if present and enabled
void initializeSDCard()
{
#ifdef USE_SD
	if (platform::gpio_read(SD_DETECT) == platform::PinLevel::Low)
	{
		if (initSD())
		{
#ifdef LOG_TO_SD
			sdLoggerEnabled = initSDLogger();
			if (sdLoggerEnabled)
				esp_log_level_set("*", ESP_LOG_INFO);
#endif
			updateFromFS(SD_MMC);
		}
	}
#endif
}

/// @brief Sets up and starts the appropriate Serial interface. Only needed
/// for the Arduino/HardwareSerial path - the ESP-IDF UART path is fully set
/// up already, synchronously, in the EspIdfUart constructor (see the "Serial
/// Initialization" region above and its comment for why).
void initializeSerial()
{
#if defined(ARDUINO) && !defined(USE_ESP_IDF_SERIAL)
#if defined(USE_SERIAL_1) || defined(USE_ALT_SERIAL) // If Alt Serial or Serial 1 is used
	ipodSerial.setPins(UART1_RX, UART1_TX);
#endif
	ipodSerial.setRxBufferSize(1024);
	ipodSerial.setTxBufferSize(1024);
	ipodSerial.begin(IPOD_SERIAL_BAUDRATE);
#endif
}

/// @brief Configures the CODEC or DAC audio output. Purely board/audio-path
/// wiring - nothing Bluetooth-protocol-specific lives here anymore.
void initializeAudioOutput()
{
#ifdef AUDIOKIT
	minimalPins.addI2C(PinFunction::CODEC, 32, 33);
	minimalPins.addI2S(PinFunction::CODEC, 0, 27, 25, 26, 35);
	auto cfg = i2s.defaultConfig();
	cfg.copyFrom(info);
	i2s.begin(cfg);
#endif
	// Non-AUDIOKIT boards: nothing to do here anymore - audioOutput.begin()
	// is called from the Bluetooth backend itself (once at startup for
	// Esp32A2dpBluetoothSource, or dynamically per codec-config-change for
	// NativeA2dpBluetoothSource), not eagerly here.
}

/// @brief Initialises non volatile storage namespace and load settings
void initializeStorage()
{
	storage::init();
	espod.loadSettingsFromStorage();
	btSource.loadSettingsFromStorage();
	audioOutput.loadSettingsFromStorage();
}

/// @brief Resolves the Bluetooth-advertised device name: whatever's been
/// persisted, or - on first boot, before anything's been persisted - the
/// A2DP_SINK_NAME default with a MAC-derived suffix appended, so two units
/// flashed from the same build show up as distinct Bluetooth devices
/// without editing a #define per board. The chosen default is persisted
/// immediately so it stays stable across reboots (and is what a future web
/// UI would show/let you override), rather than being recomputed from
/// scratch - harmlessly identically - every boot.
std::string resolveBtSinkName()
{
	std::string stored = storage::getString(SettingsKeys::BtSinkName, "");
	if (!stored.empty()) return stored;

	std::string name = std::string(A2DP_SINK_NAME) + "-" + network::macSuffix();
	storage::setString(SettingsKeys::BtSinkName, name);
	return name;
}

/// @brief Resolves the web UI's AP SSID the same way: persisted value if
/// present, else AP_SSID_PREFIX + the same MAC suffix used for the
/// Bluetooth sink name (not required to match it - both are recomputed
/// independently from the same deterministic MAC), persisted on first use.
#ifndef ARDUINO
std::string resolveApSsid()
{
	std::string stored = storage::getString(SettingsKeys::ApSsid, "");
	if (!stored.empty()) return stored;

	std::string name = std::string(AP_SSID_PREFIX) + "-" + network::macSuffix();
	storage::setString(SettingsKeys::ApSsid, name);
	return name;
}

/// @brief Resolves the web UI's AP password: persisted value if present
/// (including an explicitly-set empty string for an open network), else
/// AP_PASSWORD_DEFAULT, persisted on first use so it stays stable and is
/// what the web UI itself would show/let you change afterwards.
std::string resolveApPassword()
{
	// A sentinel (not "") as the "not found" default, so a *stored*
	// empty string (the user deliberately switching to an open network
	// via the web UI) is distinguishable from "nothing persisted yet".
	const char *NOT_SET = "\x01";
	std::string stored = storage::getString(SettingsKeys::ApPassword, NOT_SET);
	if (stored != NOT_SET) return stored;

	storage::setString(SettingsKeys::ApPassword, AP_PASSWORD_DEFAULT);
	return AP_PASSWORD_DEFAULT;
}
#endif

#pragma endregion