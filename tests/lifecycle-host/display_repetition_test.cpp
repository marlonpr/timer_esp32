#include <cassert>
#include <iostream>
#include <array>
#include <vector>
#include <algorithm>
#include <tuple>
#define FACTORY_INVENTORY_HOST_SPY 1
#define FACTORY_DISPLAY_HOST_HOOKS 1
#ifndef FACTORY_DISPLAY_SOURCE_PATH
#define FACTORY_DISPLAY_SOURCE_PATH "../../../components/factory_display/factory_display.cpp"
#endif
#include FACTORY_DISPLAY_SOURCE_PATH
#include "countdown_timer.h"
#include "start_task_test_delay.h"

int64_t host_now_us=1000000;
uint64_t host_gptimer_count=0,host_next_alarm=0;
char host_output[2000000];
size_t host_output_used=0;
TaskHandle_t host_current_task=nullptr;
unsigned host_inventory_calls=0;
bool host_monitoring=false;

const uint32_t kIdleLogoBitmap[kIdleLogoWidth*kIdleLogoHeight]={};
extern "C" bool factory_display_backend_init(uint8_t){return true;}
extern "C" void factory_display_backend_set_brightness_percent(uint8_t){}
using Frame=std::array<uint32_t,64*32>;
Frame back{};
std::vector<Frame> frames;
std::vector<int64_t> targets;
std::vector<int64_t> intro_targets, intro_deadlines;
unsigned commit_target_calls{}, commit_calls{};
unsigned output_cancels{};
int64_t cancel_at{}, intro_callback_delay{};
Frame armed_preview{};
extern "C" void factory_display_backend_clear(){back.fill(0);}
extern "C" void factory_display_backend_set_pixel(int x,int y,uint8_t r,uint8_t g,uint8_t b){
    if(x>=0&&x<64&&y>=0&&y<32)back[y*64+x]=(uint32_t(r)<<16)|(uint32_t(g)<<8)|b;
}
extern "C" void factory_display_backend_fill_rect(int x,int y,int w,int h,uint8_t r,uint8_t g,uint8_t b){
    for(int row=y;row<y+h;++row)for(int col=x;col<x+w;++col)factory_display_backend_set_pixel(col,row,r,g,b);
}
extern "C" void factory_display_backend_flip(){armed_preview=back;}
extern "C" void factory_display_backend_publish_prepared_from_isr(){
    if (!s_scheduled_countdown_boundary.load()) {
        intro_targets.push_back(host_now_us);
        assert(back==Frame{} && s_presentation_diagnostic_level.load()==0);
        assert(commit_target_calls==0 && commit_calls==0 && s_isr_publish_trace_total==0);
    } else { frames.push_back(back);targets.push_back(host_now_us); }
}
// Clock domains are deliberately different: an accidental local/discipline
// substitution must also fail the exact armed-epoch checks.
constexpr int64_t kClockOffset=8000000;
extern "C" int64_t rtc_discipline_local_to_disciplined_us(int64_t local){return local+kClockOffset;}
extern "C" int64_t rtc_discipline_disciplined_to_local_us(int64_t disciplined){return disciplined-kClockOffset;}
bool cpu0_latency_monitor_init(){return true;}
void cpu0_latency_monitor_cache_task_inventory(){}
void cpu0_latency_monitor_prepare_run(uint64_t){}
void cpu0_latency_monitor_begin_run(uint64_t,int64_t){}
void cpu0_latency_monitor_end_run(uint64_t){}
void cpu0_latency_monitor_dump_run(){}
void cpu0_latency_monitor_set_commit_target(uint32_t,int64_t){++commit_target_calls;}
void cpu0_latency_monitor_note_commit(uint32_t,int64_t,int64_t,int64_t,int64_t){++commit_calls;}
void cpu0_latency_monitor_get_summary(cpu0_latency_monitor_summary_t* out){*out={};}

struct RunComplete {};
DisplayCommand pending{};
bool queued=false,publication_active=false,started=false;
int64_t publication_target=0,actual_start=0;
factory_timer::CountdownTimer countdown(30);

int host_queue_receive(void* out,uint32_t timeout) {
    if(queued){*static_cast<DisplayCommand*>(out)=pending;queued=false;return pdTRUE;}
    if(timeout==portMAX_DELAY)throw RunComplete{};
    return pdFALSE;
}
int host_queue_overwrite(const void* value){pending=*static_cast<const DisplayCommand*>(value);queued=true;return pdTRUE;}
int host_start_publication(uint64_t delay){
    publication_target=host_now_us+static_cast<int64_t>(delay);publication_active=true;
    if(!s_scheduled_countdown_boundary.load())intro_deadlines.push_back(publication_target);
    return ESP_OK;
}
int host_stop_publication(){publication_active=false;return ESP_OK;}
bool host_publication_active(){return publication_active;}
unsigned host_wait_for_publication() {
    assert(publication_active && publication_target>=host_now_us);
    if(cancel_at>host_now_us && cancel_at<publication_target){
        host_now_us=cancel_at;cancel_at=0;factory_display_reset();return 1;
    }
    host_now_us=publication_target;
    if(!s_scheduled_countdown_boundary.load())host_now_us+=intro_callback_delay;
    publication_active=false;
    // The independent COMMIT ISR runs while the high-priority START task is
    // intentionally delayed. Then let the actual display task continue late.
    BoundaryPublishTimerCallback(nullptr);
    if(!started && s_scheduled_countdown_boundary.load()){
#if defined(CONFIG_FACTORY_START_TASK_TEST_DELAY_US) && CONFIG_FACTORY_START_TASK_TEST_DELAY_US > 0
        host_now_us=factory_timer::InjectStartTaskTestDelay();
#endif
        const auto result=countdown.Update(host_now_us,rtc_discipline_local_to_disciplined_us(host_now_us));
        assert(result.state==factory_timer::TimerState::Running);
        actual_start=host_now_us;
        started=true;
    }
    return 1;
}

int main() {
    s_ready.store(true);s_command_queue=(void*)1;s_display_task=(void*)1;s_boundary_publish_timer=(void*)1;
    factory_display_cache_runtime_inventory();host_monitoring=true;
    const std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,uint32_t> cases[]={{20,1,0,0,UINT32_MAX},{20,3,0,0,UINT32_MAX},{5,30,0,0,UINT32_MAX},{3000,2,0,0,UINT32_MAX},{5999,1,0,0,UINT32_MAX},{180,3,0,0,UINT32_MAX},{1,100,0,0,UINT32_MAX},{20,3,4,0,UINT32_MAX},{5,30,4,0,UINT32_MAX},{1,3,4,0,UINT32_MAX},{5999,1,4,0,UINT32_MAX},{180,3,4,0,UINT32_MAX},{20,3,4,4,UINT32_MAX},{5,30,4,4,UINT32_MAX},{1,3,4,4,UINT32_MAX},{5999,1,4,4,UINT32_MAX},{180,3,4,4,UINT32_MAX},{20,1,4,4,UINT32_MAX},{20,3,4,4,0},{20,3,0,4,0},{5,30,4,4,0},{20,3,4,4,4}};
    uint64_t command=0;
    for(auto [duration,repeats,logo,start,end]:cases){
        ++command;
        frames.clear();targets.clear();intro_targets.clear();intro_deadlines.clear();commit_target_calls=commit_calls=0;
        std::vector<Frame> expected;
        const uint32_t internal=end==UINT32_MAX?logo:end;
        const uint32_t seconds=duration*repeats+(internal+start)*(repeats-1)+logo;
        for(uint32_t repetition=0;repetition<repeats;++repetition){
            for(uint32_t remaining=duration;remaining>0;--remaining){
                RenderRunningToBackBuffer(remaining);expected.push_back(back);
            }
            const uint32_t gap=repetition+1==repeats?logo:internal+start;
            for(uint32_t second=0;second<gap;++second){
                if(second==0)RenderFinishedToBackBuffer();else RenderIdleToBackBuffer();
                expected.push_back(back);
            }
        }
        if(end==UINT32_MAX && logo)RenderIdleToBackBuffer();else RenderFinishedToBackBuffer();
        expected.push_back(back);
        const int64_t acceptance=host_now_us;
        const int64_t leads[]={6500000,6468000,6250000,4001000};
        const int64_t local_tstar=acceptance+leads[command%4];
        const int64_t disciplined_tstar=rtc_discipline_local_to_disciplined_us(local_tstar);
        factory_timer::CommandPacket arm{};
        arm.type=factory_timer::CommandType::StartAt;arm.command_id=command;arm.duration_seconds=duration;
        arm.repeat_count=repeats;arm.total_repeats=repeats+(end==0 && logo==0 ? 1u:0u);arm.logo_seconds=logo;arm.repeat_start_seconds=start;arm.repeat_end_seconds=end;
        assert(countdown.Apply(arm,host_now_us,local_tstar)==factory_timer::AckResult::Accepted);
        countdown.SetScheduledRunningMicroseconds(disciplined_tstar);
        started=false;
        factory_display_begin_run_monitor(command,local_tstar);
        factory_display_arm_signals(local_tstar,disciplined_tstar,duration,repeats,logo,start,end,command,1,repeats,0,false);
        try{DisplayTask(nullptr);}catch(const RunComplete&){}
        assert(started && frames.size()==seconds+1 && frames==expected);
        const bool intro=logo==4 || start==4;
        assert(intro_targets.size()==(intro?1u:0u));
        if(intro)assert(intro_targets[0]==local_tstar-4000000);
        assert(intro_deadlines==intro_targets);
        if(intro){RenderRunningToBackBuffer(duration);assert(armed_preview==back);}
        assert(commit_calls==seconds+1 && commit_target_calls==seconds+1);
        assert(actual_start-local_tstar==CONFIG_FACTORY_START_TASK_TEST_DELAY_US);
        assert(countdown.StartRunningMicroseconds()==disciplined_tstar);
        for(size_t n=0;n<targets.size();++n)assert(targets[n]==local_tstar+int64_t(n)*1000000);
        auto final=countdown.Update(host_now_us,rtc_discipline_local_to_disciplined_us(host_now_us));
        assert(final.state==factory_timer::TimerState::Finished && final.remaining_seconds==0);
        assert(s_frame_not_ready_count.load()==0 && host_inventory_calls==1);
        std::cout<<"PASS: actual display "<<duration<<" s x "<<repeats<<" logo="<<logo<<" start="<<start<<" frames="<<frames.size()
                 <<" START task delay="<<actual_start-local_tstar<<" us; completion_zero=1s gap_time_unchanged=1 intro_at_tstar_minus_4s="<<intro<<" no extra COMMIT\n";
    }
    // STOP/RESET during either part of the pre-start interval cancels the
    // pending publication. No phantom analyzer START or monitor COMMIT follows.
    for(int64_t offset : {1000000LL,3000000LL}){
        const int64_t accepted=host_now_us, local_tstar=accepted+6500000;
        frames.clear();targets.clear();intro_targets.clear();intro_deadlines.clear();
        commit_target_calls=commit_calls=output_cancels=0;started=false;
        cancel_at=accepted+offset;
        factory_display_arm_signals(local_tstar,rtc_discipline_local_to_disciplined_us(local_tstar),20,3,4,4,0,++command,1,3,0,false);
        try{DisplayTask(nullptr);}catch(const RunComplete&){}
        assert(output_cancels==1 && !publication_active && !started && frames.empty());
        assert(commit_calls==0 && commit_target_calls==(offset>2500000?1u:0u));
        assert(intro_targets.size()==(offset>2500000?1u:0u));
        assert(s_isr_publish_trace_total==0 && s_frame_not_ready_count.load()==0);
    }
    // An intro callback entering late still keeps boundary 0 at the original
    // T*, rather than creating a fresh four-second wait after the logo.
    host_now_us+=10000000;
    const int64_t local_tstar=host_now_us+6500000;
    frames.clear();targets.clear();intro_targets.clear();intro_deadlines.clear();
    commit_target_calls=commit_calls=0;started=false;intro_callback_delay=500;
    factory_timer::CommandPacket reset{};reset.type=factory_timer::CommandType::Reset;reset.command_id=++command;
    countdown.Apply(reset,host_now_us);
    factory_timer::CommandPacket arm{};arm.type=factory_timer::CommandType::StartAt;arm.command_id=++command;
    arm.duration_seconds=5;arm.logo_seconds=4;arm.repeat_start_seconds=4;arm.repeat_end_seconds=0;
    assert(countdown.Apply(arm,host_now_us,local_tstar)==factory_timer::AckResult::Accepted);
    countdown.SetScheduledRunningMicroseconds(rtc_discipline_local_to_disciplined_us(local_tstar));
    factory_display_arm_signals(local_tstar,rtc_discipline_local_to_disciplined_us(local_tstar),5,1,4,4,0,command,1,1,0,false);
    try{DisplayTask(nullptr);}catch(const RunComplete&){}
    assert(intro_deadlines[0]==local_tstar-4000000 && intro_targets[0]==local_tstar-3999500);
    assert(targets.front()==local_tstar && s_isr_publish_trace[0].boundary==0);
    assert(commit_calls==10 && commit_target_calls==10 && s_frame_not_ready_count.load()==0);
    std::cout<<"COMPLETION_ZERO_DISPLAY=PASS zero=1000000us then_logo=3000000us four_second_window_unchanged=1 both_completion_modes=1 legacy=1\n";
    std::cout<<"SYNCHRONIZED_START_LOGO=PASS RTC_window=4000000us varied_acceptance=1 no_extra_COMMIT=1 cancel_before_and_during=1 late_callback_keeps_Tstar=1\n";
}

namespace factory_output {
bool Init(){return true;} bool Ready(){return true;}
void Schedule(int64_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t){} void Cancel(){++output_cancels;}
}

namespace warning_output {
bool Init(){return true;} bool Ready(){return true;}
ScheduleResult Schedule(int64_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t warning,bool) {
    assert(warning == 0);
    return {true,0,0};
}
void Cancel(){}
}
