#include <cassert>
#include <iostream>
#include <vector>

#define FACTORY_OUTPUT_HOST_HOOKS 1
#define FACTORY_WARNING_OUTPUT_HOST_HOOKS 1
#include "../../components/factory_display/warning_output.cpp"

int64_t host_now_us = 1000000;
uint64_t host_gptimer_count = 0, host_next_alarm = 0;
char host_output[2000000]; size_t host_output_used = 0;
TaskHandle_t host_current_task = nullptr;
bool configured = false, high = false, primary_high = true, armed = false, fail_arm = false;
bool try_mutex_busy = false;
int64_t deadline = 0, clock_factor = 1;
constexpr int64_t S = 1000000;
std::vector<std::pair<int64_t,bool>> edges;

extern "C" int64_t rtc_discipline_local_to_disciplined_us(int64_t local) { return local*clock_factor + 8*S; }
extern "C" int64_t rtc_discipline_disciplined_to_local_us(int64_t disciplined) { return (disciplined - 8*S)/clock_factor; }
BaseType_t host_warning_take_mutex(TickType_t timeout) {
    return try_mutex_busy && timeout == 0 ? pdFALSE : pdTRUE;
}
int host_output_start_timer(uint64_t delay) {
    if (fail_arm) return ESP_FAIL;
    if (armed) return ESP_ERR_INVALID_STATE;
    deadline = host_now_us + delay;
    armed = true;
    return ESP_OK;
}
int host_output_stop_timer() { armed = false; return ESP_OK; }
void host_output_gpio_write(int pin, uint32_t level) {
    assert(pin == 32 || pin == 33);
    if (pin == 33) primary_high = level != 0;
    else if (high != (level != 0)) {
        high = level != 0;
        edges.emplace_back(host_now_us, high);
    }
    assert(high || primary_high);
}
void host_output_gpio_configure(uint64_t mask) {
    assert(mask == (1ULL << 32) && high);
    configured = true;
}
void Fire(int64_t now, bool expired = true) {
    host_now_us = now;
    if (expired) armed = false;
    warning_output::OnTimer(nullptr);
}

warning_output::ScheduleResult Schedule(int64_t tstar, uint32_t duration, uint32_t count, uint32_t warning,
    uint32_t repeat_end = 4, uint32_t first = 1, uint32_t total = 0, bool last_only = false) {
    total = total == 0 ? count : total;
    uint32_t logo = repeat_end == 0 && first + count - 1 < total ? 0 : 4;
    return warning_output::Schedule(rtc_discipline_local_to_disciplined_us(tstar), duration, count, first, total,
        logo, 4, repeat_end, warning, last_only);
}

int main() {
    assert(!warning_output::Ready());
    if (!CONFIG_IDF_TARGET_ESP32) {
        assert(!warning_output::Init() && !configured && !armed && edges.empty());
        std::cout << "WARNING_NON_TARGET=PASS GPIO32 untouched\n";
        return 0;
    }
    assert(warning_output::Init() && warning_output::Ready() && configured && high && !armed);
    edges.clear();
    assert(Schedule(10*S, 40, 3, 0).ok && !armed && edges.empty());
    for (const int64_t accept : {S, S+45000, 5*S}) {
        host_now_us = accept;
        assert(Schedule(10*S, 40, 1, 30).first_elapsed_seconds == 10 && deadline == 20*S);
        Fire(20*S-1); assert(high && deadline == 20*S);
        Fire(20*S); assert(!high && deadline == 24*S);
        Fire(24*S); assert(high && !armed);
    }
    for (uint32_t completion : {0u,4u}) {
        host_now_us = S;
        edges.clear();
        const auto result = Schedule(10*S, 40, 3, 30, completion);
        assert(result.ok && result.pulse_count == 3 && result.first_elapsed_seconds == 10);
        for (int n = 0; n < 3; ++n) {
            const auto begin = 20*S + n*(44+completion)*S;
            assert(deadline == begin);
            Fire(begin); assert(!high && deadline == begin+4*S);
            Fire(begin+4*S); assert(high);
        }
        assert(edges.size() == 6 && !armed);
    }
    host_now_us = S;
    assert(Schedule(10*S, 40, 2, 30, 0, 1, 3, true).pulse_count == 0 && !armed);
    const auto final = Schedule(10*S, 40, 2, 30, 0, 2, 3, true);
    assert(final.ok && final.pulse_count == 1 && final.first_elapsed_seconds == 54 && deadline == 64*S);
    Fire(deadline); assert(!high && deadline == 68*S);
    Fire(deadline); assert(high && !armed);

    clock_factor = 2;
    host_now_us = S;
    assert(Schedule(10*S, 40, 1, 30).ok && deadline == 15*S);
    Fire(deadline); assert(!high && deadline == 17*S);
    Fire(deadline); assert(high && !armed);
    clock_factor = 1;

    // Resumes at 20 and 28 seconds must never make a late/partial pulse.
    host_now_us = S;
    for (uint32_t remaining : {20u, 28u, 29u}) {
        assert(Schedule(10*S, remaining, 1, 30).pulse_count == 0 && !armed && high);
    }
    assert(Schedule(10*S, 45, 1, 30).pulse_count == 1 && deadline == 25*S);
    warning_output::Cancel();
    auto at_threshold = Schedule(10*S, 30, 1, 30);
    assert(at_threshold.ok && at_threshold.pulse_count == 1 && deadline == 10*S);
    factory_signal_pins::WritePrimary(true); // Intro is still on if GPIO33's callback is late.
    Fire(10*S);
    assert(high && armed && deadline == 10*S+500);
    factory_signal_pins::WritePrimary(false);
    Fire(deadline);
    assert(!high && deadline == 14*S);
    Fire(deadline); assert(high && !armed);

    // A shared N=4 boundary: GPIO33 may be dispatched before GPIO32's off edge.
    host_now_us = S;
    assert(Schedule(10*S, 14, 1, 4).ok && deadline == 20*S);
    Fire(deadline); assert(!high && deadline == 24*S);
    host_now_us = 24*S;
    factory_signal_pins::WritePrimary(true);
    assert(high && !primary_high);
    Fire(24*S+80);
    factory_signal_pins::WritePrimary(false);
    assert(high && !armed);

    // Late callbacks follow the scheduled phase, but a window already passed
    // on packet acceptance is skipped, even when still inside that window.
    host_now_us = S;
    assert(Schedule(10*S, 40, 1, 30).ok);
    Fire(20*S+2000); assert(!high && deadline == 24*S);
    Fire(deadline); assert(high && !armed);
    host_now_us = S;
    assert(Schedule(10*S, 40, 1, 30).ok);
    Fire(25*S); assert(high && !armed);
    host_now_us = 20*S+1;
    auto after_warning = Schedule(10*S, 40, 3, 30, 0);
    assert(after_warning.ok && after_warning.pulse_count == 2 && deadline == 64*S);
    warning_output::Cancel();

    host_now_us = S;
    assert(Schedule(10*S, 40, 2, 30).ok);
    try_mutex_busy = true;
    Fire(20*S); assert(high && deadline == 20*S+500);
    try_mutex_busy = false;
    Fire(deadline); assert(!high && deadline == 24*S);
    warning_output::Cancel();
    assert(high && !armed);
    Fire(24*S); assert(high && !armed);
    host_now_us = S;
    assert(Schedule(10*S, 40, 2, 30).ok);
    host_now_us = 2*S;
    assert(Schedule(13*S, 40, 2, 30).ok && deadline == 23*S);
    Fire(20*S, false); assert(high && deadline == 23*S);
    Fire(23*S); assert(!high && deadline == 27*S);
    warning_output::Cancel();
    host_now_us = S;
    fail_arm = true;
    assert(!Schedule(10*S, 40, 1, 30).ok && high && !armed);
    fail_arm = false;
    assert(Schedule(10*S, 40, 1, 30).ok);
    fail_arm = true; edges.clear();
    Fire(20*S); assert(high && !armed && edges.empty());
    fail_arm = false;

    host_now_us = S;
    assert(Schedule(10*S, 5999, 1, 5989).ok && deadline == 20*S);
    Fire(deadline); assert(!high && deadline == 24*S);
    Fire(deadline); assert(high && !armed);
    assert(Schedule(100*S, 5999, 1, 4).ok && deadline == 6095*S); // >2^32 us.
    Fire(deadline); assert(!high && deadline == 6099*S);
    Fire(deadline); assert(high && !armed);
    std::cout << "WARNING_OUTPUT=PASS boot_high phase last_only resume cancel nonoverlap late fail_high max_duration\n";
}
