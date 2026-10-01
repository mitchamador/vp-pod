#pragma once

#include <stdint.h>

namespace platform
{
   uint32_t time_now_ms();
   void delay_ms(uint32_t ms);

   enum class PinMode
   {
      Input,
      Output
   };

   enum class PinLevel
   {
      Low,
      High
   };

   inline PinLevel operator!(PinLevel level)
   {
      return level == PinLevel::High ? PinLevel::Low : PinLevel::High;
   }

   void gpio_configure(uint8_t pin, PinMode mode);
   void gpio_write(uint8_t pin, PinLevel level);
   PinLevel gpio_read(uint8_t pin);

   /// @brief Reboots via the RTC watchdog rather than esp_restart(): on
   /// ESP32-classic, calling esp_restart() while the Bluetooth controller
   /// is active leaves its interrupt state corrupted, and the *next* boot
   /// crashes in r_intc_init() (Guru Meditation IllegalInstruction) before
   /// falling through to a second, clean boot - a visible double-reboot.
   /// Forcing a real hardware reset through the watchdog instead avoids
   /// this. Never returns.
   [[noreturn]] void system_restart();
}