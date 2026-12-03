#include "warning_output.h"
#include "signal_output_pins.h"
#include "../../main/segment_schedule.h"
#include "sdkconfig.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "rtc_discipline.h"
#include <algorithm>
#include <limits>

#if (defined(CONFIG_FACTORY_START_EDGE_DIAGNOSTICS) && CONFIG_FACTORY_START_EDGE_DIAGNOSTICS && CONFIG_FACTORY_START_EDGE_GPIO == 32) || \
    (defined(CONFIG_FACTORY_TIMING_PROBE_OUTPUT) && CONFIG_FACTORY_TIMING_PROBE_OUTPUT && CONFIG_FACTORY_TIMING_PROBE_GPIO == 32) || \
    (defined(CONFIG_FACTORY_DISPLAY_EDGE_DIAGNOSTICS) && CONFIG_FACTORY_DISPLAY_EDGE_DIAGNOSTICS && CONFIG_FACTORY_DISPLAY_EDGE_GPIO == 32) || \
    (defined(CONFIG_FACTORY_DISPLAY_REFRESH_EDGE_DIAGNOSTICS) && CONFIG_FACTORY_DISPLAY_REFRESH_EDGE_DIAGNOSTICS && CONFIG_FACTORY_DISPLAY_REFRESH_EDGE_GPIO == 32)
#error "GPIO32 is the warning output; move the enabled diagnostic marker"
#endif
#if (defined(CONFIG_RTC_CLK_SRC_EXT_CRYS) && CONFIG_RTC_CLK_SRC_EXT_CRYS) || \
    (defined(CONFIG_RTC_CLK_SRC_EXT_OSC) && CONFIG_RTC_CLK_SRC_EXT_OSC)
#error "GPIO32 is the warning output; an external 32 kHz RTC clock conflicts with it"
#endif

namespace warning_output {
namespace {
// GPIO32 belongs to the sounder only on the installed classic ESP32 target.
#if defined(CONFIG_IDF_TARGET_ESP32) && CONFIG_IDF_TARGET_ESP32
constexpr bool kSupportedTarget = true;
#else
constexpr bool kSupportedTarget = false;
#endif
constexpr int64_t kUsPerSecond = 1000000;
constexpr int64_t kPulseUs = factory_timer::kWarningPulseSeconds * kUsPerSecond;
constexpr int64_t kRetryUs = 500;
SemaphoreHandle_t mutex{};
esp_timer_handle_t timer{};
bool ready{}, active{};
int64_t first_pulse_us{}, cycle_us{};
uint32_t pulse_count{};

bool DisableLocked() {
    (void)esp_timer_stop(timer);
    active = false;
    factory_signal_pins::WriteWarning(false);
    return false;
}

bool ArmLocalDeadline(int64_t deadline) {
    const auto now = esp_timer_get_time();
    const auto delay = deadline > now ? deadline - now : 1;
    return esp_timer_start_once(timer, static_cast<uint64_t>(delay)) == ESP_OK;
}

bool UpdateLocked() {
    (void)esp_timer_stop(timer);
    if (!active) {
        factory_signal_pins::WriteWarning(false);
        return true;
    }
    const int64_t now = rtc_discipline_local_to_disciplined_us(esp_timer_get_time());
    // Derive the current window directly, including when one or more expired
    // before this callback could run. Never move any off edge with lateness.
    int64_t index = now < first_pulse_us ? 0 : (now - first_pulse_us) / cycle_us;
    if (index >= pulse_count) {
        DisableLocked();
        return true;
    }
    int64_t begin = first_pulse_us + index * cycle_us;
    if (now >= begin + kPulseUs) {
        ++index;
        if (index >= pulse_count) {
            DisableLocked();
            return true;
        }
        begin += cycle_us;
    }
    const bool inside = now >= begin;
    const int64_t next_local = rtc_discipline_disciplined_to_local_us(inside ? begin + kPulseUs : begin);
    if (!inside) factory_signal_pins::WriteWarning(false);
    // Do not energize the pin unless the absolute off deadline is armed.
    if (!ArmLocalDeadline(next_local)) return DisableLocked();
    if (inside) {
        const auto local_now = esp_timer_get_time();
        if (local_now >= next_local) {
            factory_signal_pins::WriteWarning(false);
        } else if (!factory_signal_pins::WriteWarning(true) && local_now + kRetryUs < next_local) {
            // At a resume exactly at N, GPIO33 may still be switching off
            // at T*. Try once per short interval within the same window.
            (void)esp_timer_stop(timer);
            if (!ArmLocalDeadline(local_now + kRetryUs)) return DisableLocked();
        }
    }
    return true;
}

void OnTimer(void*) {
    // Schedule/Cancel may be in progress on the other core. Never wait in
    // the ESP Timer task; retry only if it doesn't already have a deadline.
    if (xSemaphoreTake(mutex, 0) != pdTRUE) {
        (void)esp_timer_start_once(timer, kRetryUs);
        return;
    }
    UpdateLocked();
    xSemaphoreGive(mutex);
}
}

bool Init() {
    if (!kSupportedTarget) return false;
    if (ready) return true;
    gpio_config_t pin{};
    pin.pin_bit_mask = 1ULL << factory_signal_pins::kWarning;
    pin.mode = GPIO_MODE_OUTPUT;
    pin.pull_up_en = GPIO_PULLUP_DISABLE;
    pin.pull_down_en = GPIO_PULLDOWN_DISABLE;
    pin.intr_type = GPIO_INTR_DISABLE;
    // With the board pull-up this keeps relay 2 off before and during config.
    if (gpio_set_level(factory_signal_pins::kWarning, 1) != ESP_OK || gpio_config(&pin) != ESP_OK) return false;
    factory_signal_pins::WriteWarning(false);
    mutex = xSemaphoreCreateMutex();
    if (!mutex) return false;
    esp_timer_create_args_t args{};
    args.callback = OnTimer;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "warning_output";
    if (esp_timer_create(&args, &timer) != ESP_OK) {
        vSemaphoreDelete(mutex);
        mutex = nullptr;
        return false;
    }
    ready = true;
    return true;
}

bool Ready() { return ready; }

ScheduleResult Schedule(int64_t epoch, uint32_t duration, uint32_t repeats,
    uint32_t first, uint32_t total, uint32_t logo, uint32_t repeat_start,
    uint32_t repeat_end, uint32_t warning, bool last_only) {
    if (warning == 0) {
        Cancel();
        return {true, 0, 0};
    }
    if (!ready || !factory_timer::ValidWarningSeconds(warning) ||
        !factory_timer::ValidSegment(duration, repeats, first, total, 1, logo, repeat_start, repeat_end)) return {};
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (active) DisableLocked();
    ScheduleResult result{true, 0, 0};

    const auto last_repeat = static_cast<uint64_t>(first) + repeats - 1;
    // A resumed repetition shorter than N already passed the warning. Do
    // not create a partial window, even if it would otherwise end after T*.
    if (duration >= warning && (!last_only || last_repeat == total)) {
        const auto span = factory_timer::SegmentSeconds(duration, repeats, logo, repeat_start, repeat_end);
        if (epoch >= 0 && epoch <= std::numeric_limits<int64_t>::max() - static_cast<int64_t>(span) * kUsPerSecond) {
            cycle_us = (static_cast<int64_t>(duration) + factory_timer::RepeatEndSeconds(logo, repeat_end) + repeat_start) * kUsPerSecond;
            const int64_t first_begin = epoch + static_cast<int64_t>(duration - warning) * kUsPerSecond;
            const int64_t now = rtc_discipline_local_to_disciplined_us(esp_timer_get_time());
            const int64_t advance = now > first_begin ? now - first_begin : 0;
            const int64_t first_index = std::max<int64_t>(last_only ? repeats - 1 : 0,
                advance / cycle_us + (advance % cycle_us != 0));
            if (first_index < repeats) {
                first_pulse_us = first_begin + first_index * cycle_us;
                pulse_count = repeats - static_cast<uint32_t>(first_index);
                active = true;
                result.ok = UpdateLocked();
                if (result.ok) {
                    result.pulse_count = pulse_count;
                    result.first_elapsed_seconds = static_cast<uint32_t>((first_pulse_us - epoch) / kUsPerSecond);
                }
            }
        } else result.ok = false;
    }
    xSemaphoreGive(mutex);
    return result;
}

void Cancel() {
    if (!ready) return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (active) DisableLocked();
    xSemaphoreGive(mutex);
}
}
