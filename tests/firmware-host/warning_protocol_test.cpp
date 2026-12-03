#include "command_processor.h"
#include "protocol_codec.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <string>

using namespace factory_timer;

int main(int argc, char** argv) {
    const std::string legacy = "FCT2|CMD|START_AT|000000000000000B|40|9000000|0000000000000123|1|3|1|3|0000000000000456|0000000000000000";
    const auto complete = legacy + "|4|4|0";
    CommandPacket packet{};
    ParseError error{};
    for (const auto& wire : {legacy, legacy + "|4", legacy + "|4|4", complete}) {
        assert(ParseCommand(wire, packet, error));
        assert(packet.warning_seconds == 0 && !packet.warning_last_only);
        assert(WarningOutputAdmission(packet, false) == AckResult::Accepted);
    }
    for (unsigned seconds : {4u, 30u, 5989u}) {
        for (bool last : {false, true}) {
            assert(ParseCommand(complete + "|" + std::to_string(seconds) + (last ? "|1" : "|0"), packet, error));
            assert(packet.warning_seconds == seconds && packet.warning_last_only == last);
            assert(WarningOutputAdmission(packet, false) == AckResult::Invalid);
            assert(WarningOutputAdmission(packet, true) == AckResult::Accepted);
        }
    }
    for (auto suffix : {"|30", "|0|0", "|3|0", "|5990|1", "|30|2", "|30|", "|abc|0", "|30|false", "|-4|0", "|30|1|0"})
        assert(!ParseCommand(complete + suffix, packet, error));
    assert(!ParseCommand(complete + "|30", packet, error) && error == ParseError::FieldCount);

    if (argc == 2) {
        std::ifstream fixture(argv[1]);
        std::string wire;
        assert(std::getline(fixture, wire));
        if (!wire.empty() && wire.back() == '\r') wire.pop_back();
        assert(ParseCommand(wire, packet, error));
        assert(packet.command_id == 11 && packet.plan_id == 0x123 && packet.segment_index == 1);
        assert(packet.duration_seconds == 40 && packet.repeat_count == 3 && packet.total_repeats == 3 && packet.expected_boot_id == 0x456);
        assert(packet.repeat_end_seconds == 0 && packet.warning_seconds == 30 && packet.warning_last_only);
        std::cout << "SHARED_WARNING_FIXTURE=PASS\n";
    }
    const std::string partial = "FCT2|CMD|START_AT|000000000000000B|28|9000000|0000000000000123|1|1|1|1|0000000000000456|0000000000000000|4|4|0|30|0";
    assert(ParseCommand(partial, packet, error));
    CountdownTimer timer;
    assert(timer.Apply(packet, 1000000, 6000000) == AckResult::Accepted);
    assert(timer.Apply(packet, 1010000, 6000000) == AckResult::Duplicate);
    auto altered = packet;
    altered.warning_seconds = 31;
    assert(timer.Apply(altered, 1020000, 6000000) == AckResult::Invalid);
    altered = packet;
    altered.warning_last_only = true;
    assert(timer.Apply(altered, 1030000, 6000000) == AckResult::Invalid);

    const std::string widest = "FCT2|CMD|START_AT|FFFFFFFFFFFFFFFF|5999|9223372036854775807|FFFFFFFFFFFFFFFF|4294967295|1|4294967295|4294967295|FFFFFFFFFFFFFFFF|FFFFFFFFFFFFFFFF|4|4|0|5989|1";
    assert(widest.size() <= kMaxPacketLength && ParseCommand(widest, packet, error));
    std::cout << "WARNING_PROTOCOL=PASS max_width_bytes=" << widest.size() << '\n';
}
