#include "countdown_timer.h"
#include "protocol_codec.h"
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

using namespace factory_timer;
int main() {
    ParseError error{};CommandPacket c{};
    const std::string base="FCT2|CMD|START_AT|000000000000000B|20|9000000|0000000000000123|1|3|1|3|0000000000000456|0000000000000000";
    assert(ParseCommand(base+"|4|4|0",c,error));
    assert(c.repeat_end_seconds==0 && SegmentSeconds(20,3,4,4,0)==72);
    CountdownTimer timer;
    assert(timer.Apply(c,1000000,6000000)==AckResult::Accepted);
    timer.SetScheduledRunningMicroseconds(14000000);
    assert(timer.Update(6000500,14000500).state==TimerState::Running);
    assert(timer.StartRunningMicroseconds()==14000000);
    auto at=[&](int64_t seconds){return timer.Update(6000000+seconds*1000000,14000000+seconds*1000000);};
    assert(at(20).remaining_seconds==0 && at(20).current_repeat==2);
    assert(at(24).remaining_seconds==20 && at(24).current_repeat==2);
    assert(at(44).remaining_seconds==0 && at(44).current_repeat==3);
    assert(at(48).remaining_seconds==20 && at(48).current_repeat==3);
    auto tail=at(68);assert(tail.state==TimerState::Running && tail.current_repeat==3 && tail.remaining_seconds==0);
    assert(!IsRepeatStart(20,3,68,4,4,0));
    assert(at(72).state==TimerState::Finished);
    auto changed=c;changed.repeat_end_seconds=4;
    assert(timer.Apply(changed,100000000,105000000)==AckResult::Invalid);
    assert(!ParseCommand(base+"|0|4|0",c,error)); // Required final signal cannot be omitted.
    auto nonfinal=base;nonfinal.replace(nonfinal.find("|1|3|1|3|"),9,"|1|3|1|9|");
    assert(ParseCommand(nonfinal+"|0|4|0",c,error));
    assert(SegmentSeconds(c.duration_seconds,c.repeat_count,c.logo_seconds,c.repeat_start_seconds,c.repeat_end_seconds)==68);
    assert(!ParseCommand(nonfinal+"|4|4|0",c,error)); // No segment-end pulse in final-only mode.
    assert(ParseCommand(base+"|4|4|4",c,error));
    assert(SegmentSeconds(20,3,4,4,4)==80);
    char packet[512]{};
    const int bytes=FormatExecutionStatus(packet,sizeof(packet),"ESP01",0x789,0x456,tail,6000000,129,68000000);
    assert(bytes>0 && bytes<=511 && std::strlen(packet)==static_cast<size_t>(bytes));
    assert(std::string(packet).substr(bytes-6)=="|4|4|0");
    const std::string widest="FCT2|CMD|START_AT|FFFFFFFFFFFFFFFF|1|9223372036854775807|FFFFFFFFFFFFFFFF|4294967295|1200|4294966096|4294967295|FFFFFFFFFFFFFFFF|FFFFFFFFFFFFFFFF|4|4|0";
    assert(ParseCommand(widest,c,error) && widest.size()<=kMaxPacketLength);
    std::cout<<"COMPLETION_COMMAND_MAX_WIDTH_BYTES="<<widest.size()<<'\n';
    std::cout<<"COMPLETION_POLICY_CORE=PASS final_only=72 nonfinal=68 every_repeat=80 start_epoch_frozen=1 stale_policy_rejected=1\n";
}
