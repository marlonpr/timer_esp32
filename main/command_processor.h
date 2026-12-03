#pragma once

#include "countdown_timer.h"

#include <cstdint>

namespace factory_timer {

struct CommandProcessingResult {
    bool send_ack;
    AckResult ack_result;
    TimerSnapshot snapshot;
};

// Test the output before applying the command. A warning-off packet must
// still work if GPIO32 initialization failed.
constexpr AckResult WarningOutputAdmission(const CommandPacket& command, bool output_ready) {
    return command.warning_seconds == 0 || output_ready ? AckResult::Accepted : AckResult::Invalid;
}

CommandProcessingResult ProcessCommand(CountdownTimer& timer, const CommandPacket& command,
                                       int64_t now_microseconds,
                                       int64_t absolute_local_start_microseconds = 0,
                                       int64_t now_running_microseconds = -1);

}  // namespace factory_timer
