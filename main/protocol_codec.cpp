#include "protocol_codec.h"
#include "countdown_timer.h"
#include "segment_schedule.h"
#include <string>

#include <cmath>

#include <array>
#include <charconv>
#include <cstdio>

namespace factory_timer {
namespace {

constexpr std::string_view kVersion1 = "FCT1";
constexpr std::string_view kVersion2 = "FCT2";

template <std::size_t N>
bool SplitExact(std::string_view input, std::array<std::string_view, N>& fields) {
    std::size_t begin = 0;
    for (std::size_t i = 0; i < N; ++i) {
        const auto separator = input.find('|', begin);
        if (i + 1 == N) {
            if (separator != std::string_view::npos) return false;
            fields[i] = input.substr(begin);
            return true;
        }
        if (separator == std::string_view::npos) return false;
        fields[i] = input.substr(begin, separator - begin);
        begin = separator + 1;
    }
    return false;
}

template <typename T>
bool ParseDecimal(std::string_view value, T& output) {
    if (value.empty()) return false;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), output, 10);
    return result.ec == std::errc{} && result.ptr == value.data() + value.size();
}

bool ParseCommandId(std::string_view value, uint64_t& output) {
    if (value.size() != 16) return false;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), output, 16);
    return result.ec == std::errc{} && result.ptr == value.data() + value.size() && output != 0;
}

bool ValidDeviceId(std::string_view value) {
    if (value.empty() || value.size() > 16) return false;
    for (const char character : value) {
        if (!((character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') || character == '_' || character == '-')) {
            return false;
        }
    }
    return true;
}

bool ValidateEnvelope(std::string_view packet, ParseError& error) {
    error = ParseError::None;
    if (packet.empty()) {
        error = ParseError::Empty;
        return false;
    }
    if (packet.size() > kMaxPacketLength) {
        error = ParseError::TooLong;
        return false;
    }
    for (const unsigned char character : packet) {
        if (character < 0x20 || character > 0x7e) {
            error = ParseError::NonPrintable;
            return false;
        }
    }
    return true;
}

bool ParseCommandFields(std::string_view packet, CommandPacket& output, ParseError& error) {
    std::array<std::string_view, 6> fields{};
    if (!SplitExact(packet, fields)) {
        std::array<std::string_view, 13> segment{};
        std::array<std::string_view, 14> extended{};
        std::array<std::string_view, 15> starts{};
        std::array<std::string_view, 16> ends{};
        std::array<std::string_view, 18> warnings{};
        const bool has_warning = SplitExact(packet, warnings);
        const bool has_repeat_end = has_warning || SplitExact(packet, ends);
        if (has_warning) std::copy_n(warnings.begin(), ends.size(), ends.begin());
        const bool has_repeat_start = has_repeat_end || SplitExact(packet, starts);
        if (has_repeat_end) std::copy_n(ends.begin(), starts.size(), starts.begin());
        const bool has_logo = has_repeat_start || SplitExact(packet, extended);
        if (has_repeat_start) std::copy_n(starts.begin(), extended.size(), extended.begin());
        if (has_logo) std::copy_n(extended.begin(), segment.size(), segment.begin());
        if ((!has_logo && !SplitExact(packet, segment)) || segment[0] != kVersion2 ||
            segment[1] != "CMD" || segment[2] != "START_AT") {
            error = ParseError::FieldCount;
            return false;
        }
        // Reuse the legacy six-field validation without admitting extra fields.
        const std::string base = std::string(segment[0]) + "|" + std::string(segment[1]) + "|" +
            std::string(segment[2]) + "|" + std::string(segment[3]) + "|" +
            std::string(segment[4]) + "|" + std::string(segment[5]);
        CommandPacket parsed{};
        if (!ParseCommandFields(base, parsed, error)) return false;
        uint32_t warning_last_only{};
        if ((has_logo && (!ParseDecimal(extended[13], parsed.logo_seconds) || (parsed.logo_seconds != kRepetitionLogoSeconds && !(has_repeat_end && parsed.logo_seconds == 0)))) ||
            (has_repeat_start && (!ParseDecimal(starts[14], parsed.repeat_start_seconds) || parsed.repeat_start_seconds != kRepetitionLogoSeconds)) ||
            (has_repeat_end && (!ParseDecimal(ends[15], parsed.repeat_end_seconds) || (parsed.repeat_end_seconds != 0 && parsed.repeat_end_seconds != kRepetitionLogoSeconds))) ||
            (has_warning && (!ParseDecimal(warnings[16], parsed.warning_seconds) || !ValidWarningSeconds(parsed.warning_seconds) ||
                             !ParseDecimal(warnings[17], warning_last_only) || warning_last_only > 1)) ||
            !ParseCommandId(segment[6], parsed.plan_id) ||
            !ParseDecimal(segment[7], parsed.segment_index) ||
            !ParseDecimal(segment[8], parsed.repeat_count) ||
            !ParseDecimal(segment[9], parsed.first_repeat) ||
            !ParseDecimal(segment[10], parsed.total_repeats) ||
            !ParseCommandId(segment[11], parsed.expected_boot_id) ||
            !(segment[12] == "0000000000000000" || ParseCommandId(segment[12], parsed.expected_previous_command_id)) ||
            !ValidSegment(parsed.duration_seconds, parsed.repeat_count, parsed.first_repeat,
                          parsed.total_repeats, parsed.segment_index, parsed.logo_seconds, parsed.repeat_start_seconds, parsed.repeat_end_seconds)) {
            error = ParseError::Duration;
            return false;
        }
        parsed.warning_last_only = warning_last_only != 0;
        output = parsed;
        return true;
    }
    if (fields[0] != kVersion1 && fields[0] != kVersion2) {
        error = ParseError::Version;
        return false;
    }
    if (fields[1] != "CMD") {
        error = ParseError::PacketType;
        return false;
    }

    CommandPacket parsed{};
    if (fields[2] == "START" && fields[0] == kVersion1) {
        parsed.type = CommandType::Start;
    } else if (fields[2] == "START_AT" && fields[0] == kVersion2) {
        parsed.type = CommandType::StartAt;
    } else if (fields[2] == "RESET" && fields[0] == kVersion1) {
        parsed.type = CommandType::Reset;
    } else if (fields[2] == "STATUS_REQUEST" && fields[0] == kVersion1) {
        parsed.type = CommandType::StatusRequest;
    } else if (fields[2] == "BRIGHTNESS" && fields[0] == kVersion2) {
        parsed.type = CommandType::Brightness;
    } else {
        error = ParseError::CommandType;
        return false;
    }

    if (!ParseCommandId(fields[3], parsed.command_id)) {
        error = ParseError::CommandId;
        return false;
    }

    if (parsed.type == CommandType::Brightness) {
        uint32_t brightness = 0;
        uint32_t reserved = 0;
        if (!ParseDecimal(fields[4], brightness) || brightness > 100 ||
            !ParseDecimal(fields[5], reserved) || reserved != 0) {
            error = ParseError::Brightness;
            return false;
        }
        parsed.brightness_percent = static_cast<uint8_t>(brightness);
        output = parsed;
        return true;
    }

    if (!ParseDecimal(fields[4], parsed.duration_seconds) ||
        (parsed.type == CommandType::StatusRequest && parsed.duration_seconds != 0) ||
        (parsed.type != CommandType::StatusRequest &&
         (parsed.duration_seconds < kMinDurationSeconds || parsed.duration_seconds > kMaxDurationSeconds))) {
        error = ParseError::Duration;
        return false;
    }

    if (parsed.type == CommandType::StartAt) {
        if (!ParseDecimal(fields[5], parsed.start_at_master_us) || parsed.start_at_master_us <= 0) {
            error = ParseError::StartAt;
            return false;
        }
    } else {
        if (!ParseDecimal(fields[5], parsed.start_delay_ms)) {
            error = ParseError::StartDelay;
            return false;
        }
        if ((parsed.type == CommandType::Start &&
             (parsed.start_delay_ms < kMinStartDelayMs || parsed.start_delay_ms > kMaxStartDelayMs)) ||
            ((parsed.type == CommandType::Reset || parsed.type == CommandType::StatusRequest) &&
             parsed.start_delay_ms != 0)) {
            error = ParseError::StartDelay;
            return false;
        }
    }

    output = parsed;
    return true;
}

}  // namespace

bool ParseMasterPacket(std::string_view packet, MasterPacket& output, ParseError& error) {
    if (!ValidateEnvelope(packet, error)) return false;

    if (packet.rfind("FCT1|CMD|", 0) == 0 || packet.rfind("FCT2|CMD|", 0) == 0) {
        CommandPacket command{};
        if (!ParseCommandFields(packet, command, error)) return false;
        output = {};
        output.type = MasterPacketType::Command;
        output.command = command;
        return true;
    }

    if (packet.rfind("FCT2|SYNC|", 0) == 0) {
        // Backward-compatible forms:
        //   FCT2|SYNC|<id>|<t1>
        //   FCT2|SYNC|<id>|<t1>|<artificial_reply_delay_us>
        // BG-1 shadow telemetry form:
        //   FCT2|SYNC|<id>|<t1>|<artificial_reply_delay_us>|TEMP
        // The optional reply delay is used only by the controlled path-delay
        // experiment. TEMP is opt-in so normal production/control packets keep
        // their established byte-for-byte format and timing.
        std::string_view id_field;
        std::string_view t1_field;
        std::string_view delay_field;
        bool has_delay = false;
        bool request_die_temperature = false;

        std::array<std::string_view, 6> fields6{};
        if (SplitExact(packet, fields6)) {
            if (fields6[5] != "TEMP") {
                error = ParseError::FieldCount;
                return false;
            }
            id_field = fields6[2];
            t1_field = fields6[3];
            delay_field = fields6[4];
            has_delay = true;
            request_die_temperature = true;
        } else {
            std::array<std::string_view, 5> fields5{};
            if (SplitExact(packet, fields5)) {
                id_field = fields5[2];
                t1_field = fields5[3];
                delay_field = fields5[4];
                has_delay = true;
            } else {
                std::array<std::string_view, 4> fields4{};
                if (!SplitExact(packet, fields4)) {
                    error = ParseError::FieldCount;
                    return false;
                }
                id_field = fields4[2];
                t1_field = fields4[3];
            }
        }

        uint64_t sync_id = 0;
        int64_t t1 = 0;
        uint32_t artificial_reply_delay_us = 0;
        if (!ParseCommandId(id_field, sync_id)) {
            error = ParseError::SyncId;
            return false;
        }
        if (!ParseDecimal(t1_field, t1) || t1 < 0) {
            error = ParseError::Timestamp;
            return false;
        }
        if (has_delay &&
            (!ParseDecimal(delay_field, artificial_reply_delay_us) ||
             artificial_reply_delay_us > kMaxSyncArtificialReplyDelayUs)) {
            error = ParseError::Delay;
            return false;
        }
        output = {};
        output.type = MasterPacketType::SyncRequest;
        output.sync_request = SyncRequestPacket{
            sync_id, t1, artificial_reply_delay_us, request_die_temperature};
        return true;
    }

    if (packet.rfind("FCT2|SYNC_SET|", 0) == 0) {
        std::string_view id_field;
        std::string_view offset_field;
        std::string_view rtt_field;
        std::string_view epoch_field;
        bool has_epoch = false;

        std::array<std::string_view, 6> fields6{};
        if (SplitExact(packet, fields6)) {
            id_field = fields6[2];
            offset_field = fields6[3];
            rtt_field = fields6[4];
            epoch_field = fields6[5];
            has_epoch = true;
        } else {
            std::array<std::string_view, 5> fields5{};
            if (!SplitExact(packet, fields5)) {
                error = ParseError::FieldCount;
                return false;
            }
            id_field = fields5[2];
            offset_field = fields5[3];
            rtt_field = fields5[4];
        }

        uint64_t sync_id = 0;
        int64_t offset = 0;
        uint64_t rtt = 0;
        int64_t offset_epoch_local_us = 0;
        if (!ParseCommandId(id_field, sync_id)) {
            error = ParseError::SyncId;
            return false;
        }
        if (!ParseDecimal(offset_field, offset)) {
            error = ParseError::Offset;
            return false;
        }
        if (!ParseDecimal(rtt_field, rtt)) {
            error = ParseError::Rtt;
            return false;
        }
        if (has_epoch &&
            (!ParseDecimal(epoch_field, offset_epoch_local_us) || offset_epoch_local_us <= 0)) {
            error = ParseError::Timestamp;
            return false;
        }
        output = {};
        output.type = MasterPacketType::SyncSet;
        output.sync_set = SyncSetPacket{sync_id, offset, rtt, offset_epoch_local_us};
        return true;
    }

    error = packet.rfind("FCT2|", 0) == 0 || packet.rfind("FCT1|", 0) == 0
        ? ParseError::PacketType
        : ParseError::Version;
    return false;
}

bool ParseCommand(std::string_view packet, CommandPacket& output, ParseError& error) {
    if (!ValidateEnvelope(packet, error)) return false;
    return ParseCommandFields(packet, output, error);
}

const char* ParseErrorName(ParseError error) {
    switch (error) {
        case ParseError::None: return "none";
        case ParseError::Empty: return "empty packet";
        case ParseError::TooLong: return "packet too long";
        case ParseError::NonPrintable: return "non-printable input";
        case ParseError::FieldCount: return "wrong field count";
        case ParseError::Version: return "unsupported version";
        case ParseError::PacketType: return "unsupported packet type";
        case ParseError::CommandType: return "unsupported command type";
        case ParseError::CommandId: return "invalid command ID";
        case ParseError::Duration: return "invalid duration";
        case ParseError::StartDelay: return "invalid start delay";
        case ParseError::StartAt: return "invalid absolute start timestamp";
        case ParseError::SyncId: return "invalid sync ID";
        case ParseError::Timestamp: return "invalid timestamp";
        case ParseError::Offset: return "invalid clock offset";
        case ParseError::Rtt: return "invalid RTT";
        case ParseError::Delay: return "invalid artificial delay";
        case ParseError::Brightness: return "invalid brightness";
    }
    return "unknown";
}

const char* CommandTypeName(CommandType type) {
    switch (type) {
        case CommandType::Start: return "START";
        case CommandType::StartAt: return "START_AT";
        case CommandType::Reset: return "RESET";
        case CommandType::StatusRequest: return "STATUS_REQUEST";
        case CommandType::Brightness: return "BRIGHTNESS";
    }
    return "STATUS_REQUEST";
}

const char* TimerStateName(TimerState state) {
    switch (state) {
        case TimerState::Ready: return "READY";
        case TimerState::Armed: return "ARMED";
        case TimerState::Running: return "RUNNING";
        case TimerState::Finished: return "FINISHED";
    }
    return "READY";
}

int FormatAck(char* destination, std::size_t capacity, std::string_view device_id,
              const CommandPacket& command, AckResult result) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id)) return -1;
    const char* result_text = "ACCEPTED";
    switch (result) {
        case AckResult::Accepted: result_text = "ACCEPTED"; break;
        case AckResult::Duplicate: result_text = "DUPLICATE"; break;
        case AckResult::NotSynced: result_text = "NOT_SYNCED"; break;
        case AckResult::Late: result_text = "LATE"; break;
        case AckResult::Busy: result_text = "BUSY"; break;
        case AckResult::Invalid: result_text = "INVALID"; break;
    }
    return std::snprintf(destination, capacity, "FCT1|ACK|%.*s|%016llX|%s|%s",
                         static_cast<int>(device_id.size()), device_id.data(),
                         static_cast<unsigned long long>(command.command_id),
                         CommandTypeName(command.type), result_text);
}

int FormatStatus(char* destination, std::size_t capacity, std::string_view device_id,
                 uint64_t command_id, TimerState state, uint32_t remaining_seconds,
                 int rssi_dbm, uint8_t wifi_channel, std::string_view bssid,
                 std::string_view rtc_discipline_state, uint16_t rtc_fit_points,
                 double rtc_fit_rms_us, uint32_t rtc_queue_drops,
                 bool rtc_temperature_valid, double rtc_rate_ppm_vs_rtc,
                 uint64_t rtc_fit_outliers, double rtc_temperature_c,
                 int rtc_sqw_core, uint8_t health_flags,
                 int64_t sync_source_offset_us, int64_t sync_epoch_local_us,
                 int64_t sync_epoch_disciplined_us,
                 int64_t sync_master_minus_disciplined_us,
                 int64_t start_error_us, int64_t scheduler_lateness_us,
                 int64_t start_publish_lateness_us,
                 int64_t worst_publish_lateness_us,
                 uint32_t frame_not_ready_count, uint64_t rtc_accepted_edges,
                 uint64_t rtc_inferred_missing_edges, uint64_t rtc_holdover_entries,
                 bool cpu0_monitor_valid,
                 uint32_t cpu0_monitor_samples,
                 uint32_t cpu0_monitor_event_count,
                 uint32_t cpu0_monitor_worst_us,
                 std::string_view cpu0_monitor_worst_task,
                 uint32_t cpu0_commit_late_count,
                 uint32_t cpu0_commit_worst_us,
                 bool cpu0_commit_overlap,
                 uint32_t cpu0_wrong_core_callbacks,
                 uint32_t cpu0_monitor_overflow,
                 bool cpu0_interrupt_level_match,
                 uint32_t cpu0_monitor_missed_periods,
                 std::string_view firmware_elf_sha8, uint8_t diagnostic_flags,
                 bool wifi_telemetry_valid, uint32_t wifi_disconnect_count,
                 uint32_t wifi_reconnect_count, uint64_t wifi_last_reconnect_uptime_ms) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id) ||
        remaining_seconds > kMaxDurationSeconds || rssi_dbm < -127 || rssi_dbm > 0 ||
        rtc_sqw_core < -1 || rtc_sqw_core > 1 ||
        sync_epoch_local_us < 0 || sync_epoch_disciplined_us < 0 ||
        bssid.size() != 17 || rtc_discipline_state.empty() ||
        rtc_discipline_state.size() > 16 || !std::isfinite(rtc_fit_rms_us) ||
        rtc_fit_rms_us < 0.0 || rtc_fit_rms_us > 1000000.0 ||
        !std::isfinite(rtc_rate_ppm_vs_rtc) ||
        rtc_rate_ppm_vs_rtc < -1000000.0 || rtc_rate_ppm_vs_rtc > 1000000.0 ||
        !std::isfinite(rtc_temperature_c) ||
        rtc_temperature_c < -1000.0 || rtc_temperature_c > 1000.0 ||
        health_flags > 7u || cpu0_monitor_worst_task.empty() ||
        cpu0_monitor_worst_task.size() > 15 || firmware_elf_sha8.size() != 8) return -1;
    if (rtc_discipline_state != "DISABLED" && rtc_discipline_state != "UNINITIALIZED" &&
        rtc_discipline_state != "ACQUIRING" && rtc_discipline_state != "LOCKED" &&
        rtc_discipline_state != "HOLDOVER") return -1;
    for (char c : firmware_elf_sha8) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return -1;
    }
    const int base_length = std::snprintf(destination, capacity,
                         "FCT2|STATUS|%.*s|%016llX|%s|%u|%d|%u|%.*s|%.*s|%u|%.3f|%X|%u|%.6f|%llX|%.2f|%d|%u|%lld|%lld|%lld|%lld|%lld|%lld|%lld|%lld|%u|%llX|%llX|%llX|%u|%X|%X|%X|%.*s|%X|%X|%u|%X|%X|%u|%X|%.*s|%02X",
                         static_cast<int>(device_id.size()), device_id.data(),
                         static_cast<unsigned long long>(command_id), TimerStateName(state),
                         static_cast<unsigned>(remaining_seconds), rssi_dbm,
                         static_cast<unsigned>(wifi_channel),
                         static_cast<int>(bssid.size()), bssid.data(),
                         static_cast<int>(rtc_discipline_state.size()), rtc_discipline_state.data(),
                         static_cast<unsigned>(rtc_fit_points), rtc_fit_rms_us,
                         static_cast<unsigned>(rtc_queue_drops), rtc_temperature_valid ? 1u : 0u,
                         rtc_rate_ppm_vs_rtc,
                         static_cast<unsigned long long>(rtc_fit_outliers),
                         rtc_temperature_c, rtc_sqw_core, static_cast<unsigned>(health_flags),
                         static_cast<long long>(sync_source_offset_us),
                         static_cast<long long>(sync_epoch_local_us),
                         static_cast<long long>(sync_epoch_disciplined_us),
                         static_cast<long long>(sync_master_minus_disciplined_us),
                         static_cast<long long>(start_error_us),
                         static_cast<long long>(scheduler_lateness_us),
                         static_cast<long long>(start_publish_lateness_us),
                         static_cast<long long>(worst_publish_lateness_us),
                         static_cast<unsigned>(frame_not_ready_count),
                         static_cast<unsigned long long>(rtc_accepted_edges),
                         static_cast<unsigned long long>(rtc_inferred_missing_edges),
                         static_cast<unsigned long long>(rtc_holdover_entries),
                         cpu0_monitor_valid ? 1u : 0u,
                         static_cast<unsigned>(cpu0_monitor_samples),
                         static_cast<unsigned>(cpu0_monitor_event_count),
                         static_cast<unsigned>(cpu0_monitor_worst_us),
                         static_cast<int>(cpu0_monitor_worst_task.size()),
                         cpu0_monitor_worst_task.data(),
                         static_cast<unsigned>(cpu0_commit_late_count),
                         static_cast<unsigned>(cpu0_commit_worst_us),
                         cpu0_commit_overlap ? 1u : 0u,
                         static_cast<unsigned>(cpu0_wrong_core_callbacks),
                         static_cast<unsigned>(cpu0_monitor_overflow),
                         cpu0_interrupt_level_match ? 1u : 0u,
                         static_cast<unsigned>(cpu0_monitor_missed_periods),
                         static_cast<int>(firmware_elf_sha8.size()),
                         firmware_elf_sha8.data(), static_cast<unsigned>(diagnostic_flags));
    // Keep legacy 45-field STATUS valid at the worst-case 511-byte width.
    // The three optional fields are hex: disconnects, successful reconnects,
    // and local uptime (milliseconds) of the most recent successful reconnect.
    if (!wifi_telemetry_valid || base_length <= 0 ||
        static_cast<std::size_t>(base_length) > kMaxPacketLength ||
        static_cast<std::size_t>(base_length) >= capacity) return base_length;
    const std::size_t remain = capacity - static_cast<std::size_t>(base_length);
    const int appended = std::snprintf(destination + base_length, remain,
                                      "|%X|%X|%llX",
                                       static_cast<unsigned>(wifi_disconnect_count),
                                       static_cast<unsigned>(wifi_reconnect_count),
                                      static_cast<unsigned long long>(wifi_last_reconnect_uptime_ms));
    if (appended <= 0 || static_cast<std::size_t>(appended) >= remain ||
        static_cast<std::size_t>(base_length + appended) > kMaxPacketLength) {
        destination[base_length] = '\0'; // Return the interoperable 45-field form.
        return base_length;
    }
    return base_length + appended;
}

int FormatRunDiagnostic(char* destination, std::size_t capacity,
                        std::string_view device_id, uint64_t command_id,
                        const RunDiagnosticFields& f) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id)) return -1;
    return std::snprintf(destination, capacity,
        "FCT2|RUN_DIAG|%.*s|%016llX|%u|%u|%u|%lld|%lld|%lld|%u|%llX|%X|%X|%X|%X|%X|%X|%X|%X|%X",
        static_cast<int>(device_id.size()), device_id.data(),
        static_cast<unsigned long long>(command_id), f.valid ? 1U : 0U,
        static_cast<unsigned>(f.period_us), static_cast<unsigned>(f.threshold_us),
        static_cast<long long>(f.monitor_start_us), static_cast<long long>(f.tstar_local_us),
        static_cast<long long>(f.monitor_end_us), static_cast<unsigned>(f.first_alarm_offset_us),
        static_cast<unsigned long long>(f.expected_periods),
        static_cast<unsigned>(f.sample_callbacks), static_cast<unsigned>(f.missed_periods),
        static_cast<unsigned>(f.cpu0_events_ge_50us), static_cast<unsigned>(f.rtc_discipline_events_ge_50us),
        static_cast<unsigned>(f.wifi_events_ge_50us), static_cast<unsigned>(f.udp_events_ge_50us),
        static_cast<unsigned>(f.commit_late_events), static_cast<unsigned>(f.commit_ge_300us),
        static_cast<unsigned>(f.rearm_failures));
}

int FormatExecutionStatus(char* destination, std::size_t capacity,
                          std::string_view device_id, uint64_t response_id,
                          uint64_t boot_id, const TimerSnapshot& s,
                          int64_t tstar_local_us, uint16_t rtc_recovered_edges, int64_t phase_us) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id) || boot_id == 0) return -1;
    return std::snprintf(destination, capacity,
        "FCT2|EXEC_STATUS|%.*s|%016llX|%016llX|%016llX|%u|%016llX|%s|%u|%u|%u|%u|%u|%u|%lld|%lld|%u|%lld|%u|%u|%u",
        static_cast<int>(device_id.size()), device_id.data(),
        static_cast<unsigned long long>(response_id), static_cast<unsigned long long>(boot_id),
        static_cast<unsigned long long>(s.plan_id), static_cast<unsigned>(s.segment_index),
        static_cast<unsigned long long>(s.last_command_id), TimerStateName(s.state),
        static_cast<unsigned>(s.duration_seconds), static_cast<unsigned>(s.repeat_count),
        static_cast<unsigned>(s.first_repeat), static_cast<unsigned>(s.total_repeats),
        static_cast<unsigned>(s.current_repeat), static_cast<unsigned>(s.elapsed_segment_seconds),
        static_cast<long long>(s.target_master_us), static_cast<long long>(tstar_local_us),
        static_cast<unsigned>(rtc_recovered_edges), static_cast<long long>(phase_us), static_cast<unsigned>(s.logo_seconds),
        static_cast<unsigned>(s.repeat_start_seconds), static_cast<unsigned>(RepeatEndSeconds(s.logo_seconds, s.repeat_end_seconds)));
}

int FormatSyncReply(char* destination, std::size_t capacity, std::string_view device_id,
                    uint64_t sync_id, int64_t master_t1_us,
                    int64_t local_t2_us, int64_t local_t3_us,
                    int64_t ingress_local_us,
                    uint32_t actual_artificial_reply_delay_us,
                    bool has_die_temperature,
                    int32_t die_temperature_milli_c, std::string_view bssid) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id) ||
        sync_id == 0 || ingress_local_us < 0) return -1;

    if (!bssid.empty()) {
        if (bssid.size() != 17) return -1;
        return std::snprintf(destination, capacity,
            "FCT2|SYNC_REPLY|%.*s|%016llX|%lld|%lld|%lld|%u|%lld|%ld|%.*s",
            static_cast<int>(device_id.size()), device_id.data(),
            static_cast<unsigned long long>(sync_id), static_cast<long long>(master_t1_us),
            static_cast<long long>(local_t2_us), static_cast<long long>(local_t3_us),
            static_cast<unsigned>(actual_artificial_reply_delay_us), static_cast<long long>(ingress_local_us),
            static_cast<long>(has_die_temperature ? die_temperature_milli_c : 0),
            static_cast<int>(bssid.size()), bssid.data());
    }
    // v6.22 extends SYNC_REPLY with the earliest matched device ingress timestamp.
    // Classic ESP32 form: ...|T3|actual_reverse_hold_us|ingress_local_us
    // S3 diagnostic form appends die temperature after ingress.
    if (has_die_temperature) {
        return std::snprintf(destination, capacity,
                             "FCT2|SYNC_REPLY|%.*s|%016llX|%lld|%lld|%lld|%u|%lld|%ld",
                             static_cast<int>(device_id.size()), device_id.data(),
                             static_cast<unsigned long long>(sync_id),
                             static_cast<long long>(master_t1_us),
                             static_cast<long long>(local_t2_us),
                             static_cast<long long>(local_t3_us),
                             static_cast<unsigned>(actual_artificial_reply_delay_us),
                             static_cast<long long>(ingress_local_us),
                             static_cast<long>(die_temperature_milli_c));
    }

    return std::snprintf(destination, capacity,
                         "FCT2|SYNC_REPLY|%.*s|%016llX|%lld|%lld|%lld|%u|%lld",
                         static_cast<int>(device_id.size()), device_id.data(),
                         static_cast<unsigned long long>(sync_id),
                         static_cast<long long>(master_t1_us),
                         static_cast<long long>(local_t2_us),
                         static_cast<long long>(local_t3_us),
                         static_cast<unsigned>(actual_artificial_reply_delay_us),
                         static_cast<long long>(ingress_local_us));
}

int FormatSyncApplied(char* destination, std::size_t capacity, std::string_view device_id,
                      uint64_t sync_id, int64_t master_minus_local_offset_us,
                      uint64_t best_rtt_us, int64_t offset_epoch_local_us) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id) || sync_id == 0) return -1;
    if (offset_epoch_local_us > 0) {
        return std::snprintf(destination, capacity,
                             "FCT2|SYNC_APPLIED|%.*s|%016llX|%lld|%llu|%lld",
                             static_cast<int>(device_id.size()), device_id.data(),
                             static_cast<unsigned long long>(sync_id),
                             static_cast<long long>(master_minus_local_offset_us),
                             static_cast<unsigned long long>(best_rtt_us),
                             static_cast<long long>(offset_epoch_local_us));
    }
    return std::snprintf(destination, capacity,
                         "FCT2|SYNC_APPLIED|%.*s|%016llX|%lld|%llu",
                         static_cast<int>(device_id.size()), device_id.data(),
                         static_cast<unsigned long long>(sync_id),
                         static_cast<long long>(master_minus_local_offset_us),
                         static_cast<unsigned long long>(best_rtt_us));
}

int FormatStarted(char* destination, std::size_t capacity, std::string_view device_id,
                  uint64_t command_id, int64_t local_start_us,
                  int64_t estimated_master_start_us, int64_t target_master_start_us) {
    if (destination == nullptr || capacity == 0 || !ValidDeviceId(device_id) || command_id == 0) return -1;
    return std::snprintf(destination, capacity,
                         "FCT2|STARTED|%.*s|%016llX|%lld|%lld|%lld",
                         static_cast<int>(device_id.size()), device_id.data(),
                         static_cast<unsigned long long>(command_id),
                         static_cast<long long>(local_start_us),
                         static_cast<long long>(estimated_master_start_us),
                         static_cast<long long>(target_master_start_us));
}

}  // namespace factory_timer
