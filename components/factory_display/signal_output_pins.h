#pragma once

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"

namespace factory_signal_pins {
inline constexpr gpio_num_t kPrimary = static_cast<gpio_num_t>(33);
inline constexpr gpio_num_t kWarning = static_cast<gpio_num_t>(32);
inline portMUX_TYPE output_mux = portMUX_INITIALIZER_UNLOCKED;
inline bool primary_on{}, warning_on{};

// Serialize the two pin writes (only a few register operations). GPIO33
// keeps its existing deadlines and always wins if callbacks arrive out of
// order at a shared edge. No timer / RTC / semaphore calls under this lock.
inline void WritePrimary(bool on) {
    portENTER_CRITICAL(&output_mux);
    if (on && warning_on) {
        gpio_set_level(kWarning, 1);
        warning_on = false;
    }
    gpio_set_level(kPrimary, on ? 0 : 1);
    primary_on = on;
    portEXIT_CRITICAL(&output_mux);
}

inline bool WriteWarning(bool on) {
    portENTER_CRITICAL(&output_mux);
    bool allowed = !on || !primary_on;
    warning_on = on && allowed;
    gpio_set_level(kWarning, warning_on ? 0 : 1);
    portEXIT_CRITICAL(&output_mux);
    return allowed;
}
}
