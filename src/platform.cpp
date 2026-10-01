#include "platform.h"
#include "esPod_conf.h"

#if defined(ARDUINO) && !defined(USE_ESP_IDF_TIME)
#include "Arduino.h"
#endif
#if defined(ARDUINO) && !defined(USE_ESP_IDF_GPIO)
#include "Arduino.h" // no-op if already included above, header has its own guard
#endif

#if !(defined(ARDUINO) && !defined(USE_ESP_IDF_TIME))
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#endif
#if !(defined(ARDUINO) && !defined(USE_ESP_IDF_GPIO))
#include "driver/gpio.h"
#endif
#include "rtc_wdt.h"

namespace platform
{
#if defined(ARDUINO) && !defined(USE_ESP_IDF_TIME)

    uint32_t time_now_ms()
    {
        return ::millis();
    }

    void delay_ms(uint32_t ms)
    {
        ::delay(ms);
    }

#else

    uint32_t time_now_ms()
    {
        return (uint32_t)(esp_timer_get_time() / 1000ULL);
    }

    void delay_ms(uint32_t ms)
    {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }

#endif

#if defined(ARDUINO) && !defined(USE_ESP_IDF_GPIO)

    void gpio_configure(uint8_t pin, PinMode mode)
    {
        ::pinMode(pin, mode == PinMode::Output ? OUTPUT : INPUT);
    }

    void gpio_write(uint8_t pin, PinLevel level)
    {
        ::digitalWrite(pin, level == PinLevel::High ? HIGH : LOW);
    }

    PinLevel gpio_read(uint8_t pin)
    {
        return ::digitalRead(pin) == LOW ? PinLevel::Low : PinLevel::High;
    }

#else

    void gpio_configure(uint8_t pin, PinMode mode)
    {
        gpio_num_t gpio = static_cast<gpio_num_t>(pin);
        gpio_reset_pin(gpio);
        gpio_set_direction(gpio, mode == PinMode::Output ? GPIO_MODE_OUTPUT : GPIO_MODE_INPUT);
    }

    void gpio_write(uint8_t pin, PinLevel level)
    {
        gpio_set_level(static_cast<gpio_num_t>(pin), level == PinLevel::High ? 1 : 0);
    }

    PinLevel gpio_read(uint8_t pin)
    {
        return gpio_get_level(static_cast<gpio_num_t>(pin)) == 0 ? PinLevel::Low : PinLevel::High;
    }

#endif

    // Same implementation for both frameworks - this is a hardware/RTC
    // register fix (see platform.h), not a framework difference, so
    // there's no ARDUINO branch here.
    void system_restart()
    {
        rtc_wdt_protect_off();
        rtc_wdt_disable();
        rtc_wdt_set_stage(RTC_WDT_STAGE0, RTC_WDT_STAGE_ACTION_RESET_SYSTEM);
        rtc_wdt_set_time(RTC_WDT_STAGE0, 100);
        rtc_wdt_enable();
        rtc_wdt_protect_on();

        while (true) delay_ms(10); // wait for the watchdog to fire
    }
}