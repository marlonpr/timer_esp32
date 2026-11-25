#pragma once
#include <cstdint>

namespace factory_output {
// GPIO33 is active-LOW: LOW while signaling, HIGH while inactive/cancelled.
// First steady signal: [start_disciplined_us - 4s, start_disciplined_us).
// Packet acceptance and callback lateness never move either endpoint.
bool Init();
bool Ready();
void Schedule(int64_t start_disciplined_us, uint32_t duration_seconds,
              uint32_t repeats, uint32_t logo_seconds, uint32_t repeat_start_seconds = 0,
              uint32_t repeat_end_seconds = UINT32_MAX);
void Cancel();
}
