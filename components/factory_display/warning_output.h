#pragma once
#include <cstdint>

namespace warning_output {
struct ScheduleResult {
    bool ok{};
    uint32_t pulse_count{};
    uint32_t first_elapsed_seconds{}; // Relative to the segment's disciplined T*.
};

bool Init();
bool Ready();
ScheduleResult Schedule(int64_t start_disciplined_us, uint32_t duration_seconds, uint32_t repeat_count,
    uint32_t first_repeat, uint32_t total_repeats, uint32_t logo_seconds, uint32_t repeat_start_seconds,
    uint32_t repeat_end_seconds, uint32_t warning_seconds, bool last_only);
void Cancel();
}
