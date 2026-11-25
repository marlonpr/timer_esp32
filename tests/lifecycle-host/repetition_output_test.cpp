#include <cassert>
#include <iostream>
#include <vector>
#define FACTORY_OUTPUT_HOST_HOOKS 1
#include "../../components/factory_display/repetition_output.cpp"

int64_t host_now_us=1000000;
uint64_t host_gptimer_count=0,host_next_alarm=0;
char host_output[2000000];size_t host_output_used=0;
TaskHandle_t host_current_task=nullptr;
bool high=false,armed=false,fail_arm=false,configured=false;
int64_t deadline=0;
int64_t clock_factor=1;
std::vector<std::pair<int64_t,bool>> edges;
extern "C" int64_t rtc_discipline_local_to_disciplined_us(int64_t local){return local*clock_factor+8000000;}
extern "C" int64_t rtc_discipline_disciplined_to_local_us(int64_t disciplined){return (disciplined-8000000)/clock_factor;}
int host_output_start_timer(uint64_t delay){if(fail_arm)return ESP_FAIL;deadline=host_now_us+delay;armed=true;return ESP_OK;}
int host_output_stop_timer(){armed=false;return ESP_OK;}
void host_output_gpio_write(int pin,uint32_t level){assert(pin==33);if(high!=(level!=0)){high=level!=0;edges.push_back({host_now_us,high});}}
void host_output_gpio_configure(uint64_t mask){assert(mask==(1ULL<<33) && high);configured=true;}
void Fire(int64_t now){host_now_us=now;factory_output::OnTimer(nullptr);}

int main(){
    assert(factory_output::Init() && factory_output::Ready() && configured && high);
    factory_output::Cancel();assert(high && !armed);
    factory_output::Schedule(14000000,20,3,0);assert(high && !armed);

    // Simulate boards accepting the same T* at different times, including the
    // minimum 4.001s lead. They share the exact same first ON/OFF deadlines.
    for (int64_t acceptance : {1000000LL, 1032000LL, 1250000LL, 3499000LL}) {
        host_now_us=acceptance; edges.clear();
        factory_output::Schedule(15500000,5,1,4,4,0); // local T*=7.5s
        assert(high && armed && deadline==3500000);
        Fire(3499999);assert(high && deadline==3500000);
        Fire(3500000);assert(!high && deadline==7500000);
        Fire(7499999);assert(!high && deadline==7500000);
        Fire(7500000);assert(high && deadline==12500000);
        assert(edges.size()==2 && edges[0].first==3500000 && edges[1].first==7500000);
        factory_output::Cancel();
    }
    // A late callback catches up to the current absolute phase; never grants
    // four new seconds, including one that runs after the countdown started.
    host_now_us=1000000;factory_output::Schedule(15500000,5,1,4,4,0);
    Fire(3750000);assert(!high && deadline==7500000);
    Fire(7500100);assert(high && deadline==12500000);
    factory_output::Cancel();
    host_now_us=1000000;factory_output::Schedule(15500000,5,1,4,4,0);
    Fire(8000000);assert(high && deadline==12500000);
    factory_output::Cancel();

    // RESET/STOP while waiting, while steady, or with a callback queued keeps
    // active-LOW GPIO33 inactive HIGH. A replacement uses its own absolute T*.
    for (int64_t cancellation : {2000000LL, 4500000LL}) {
        host_now_us=1000000;factory_output::Schedule(15500000,5,1,4,4,0);
        if(cancellation>3500000)Fire(3500000);
        host_now_us=cancellation;factory_output::Cancel();assert(high && !armed);
        Fire(7500000);assert(high && !armed);
    }
    host_now_us=1000000;factory_output::Schedule(15500000,5,1,4,4,0);
    host_now_us=2000000;factory_output::Schedule(18500000,5,1,4,4,0);
    assert(high && deadline==6500000);
    Fire(3500000);assert(high && deadline==6500000); // old callback cannot start old signal
    Fire(6500000);assert(!high && deadline==10500000);
    factory_output::Cancel();

    // Deliberately non-unit local/RTC clock ratio: four seconds are measured
    // in the disciplined domain, not esp_timer time or acceptance-relative time.
    clock_factor=2;host_now_us=1000000;
    factory_output::Schedule(24000000,5,1,4,4,0); // local T*=8s, RTC intro at local 6s
    assert(high && deadline==6000000);
    Fire(6000000);assert(!high && deadline==8000000);
    Fire(8000000);assert(high && deadline==10500000);
    factory_output::Cancel();clock_factor=1;

    // Legacy completion signals and later start signals keep their old phases.
    host_now_us=1000000;edges.clear();
    factory_output::Schedule(14000000,20,3,4); // local T*=6s
    assert(high && deadline==2000000);
    Fire(2000000);assert(!high && deadline==6000000);
    Fire(6000000);assert(high && deadline==26000000);
    for(int repetition=0;repetition<3;repetition++){
        const int64_t begin=26000000+int64_t(repetition)*24000000;
        for(int half=0;half<8;half++){
            Fire(begin+int64_t(half)*500000);
            assert(high==(half%2!=0));
            assert(deadline==begin+int64_t(half+1)*500000);
        }
        Fire(begin+4000000);assert(high);
    }
    assert(!armed && edges.size()==26);
    host_now_us=110000000;factory_output::Schedule(123000000,20,3,4);
    Fire(111000000);assert(!high && deadline==115000000);
    Fire(115000000);assert(high && deadline==135000000);
    Fire(135750000);assert(high && deadline==136000000);
    Fire(136000000);assert(!high && deadline==136500000);
    factory_output::Cancel();fail_arm=true;
    host_now_us=136200000;factory_output::Schedule(149200000,5,1,4);
    assert(high && !armed);
    fail_arm=false;factory_output::Schedule(149200000,5,1,4);
    Fire(137200000);assert(!high && deadline==141200000);
    fail_arm=true;Fire(141200000);assert(high && !armed);
    fail_arm=false;host_now_us=200000000;edges.clear();
    factory_output::Schedule(213000000,20,3,4,4);
    assert(high && deadline==201000000);
    Fire(201000000);assert(!high && deadline==205000000);
    Fire(205000000);assert(high && deadline==225000000);
    for(int repetition=0;repetition<3;repetition++){
        const int64_t begin=225000000+int64_t(repetition)*28000000;
        for(int half=0;half<8;half++){
            Fire(begin+int64_t(half)*500000);
            assert(high==(half%2!=0));
            assert(deadline==begin+int64_t(half+1)*500000);
        }
        Fire(begin+4000000);
        if(repetition<2){
            assert(!high && deadline==begin+8000000);
            Fire(begin+5750000);assert(!high && deadline==begin+8000000);
            Fire(begin+7999999);assert(!high && deadline==begin+8000000);
            Fire(begin+8000000);assert(high && deadline==begin+28000000);
        }else assert(high && !armed);
    }
    assert(edges.size()==30);
    // New default: only the program tail blinks; nonfinal segment tails do not.
    for(uint32_t tail : {0u,4u}){
        host_now_us=400000000;factory_output::Schedule(413000000,20,3,tail,4,0);
        assert(high && deadline==401000000);
        Fire(401000000);assert(!high && deadline==405000000);
        Fire(405000000);assert(high && deadline==425000000);
        Fire(425000000);assert(!high && deadline==429000000);
        Fire(425500000);assert(!high && deadline==429000000);
        Fire(429000000);assert(high && deadline==449000000);
        Fire(449000000);assert(!high && deadline==453000000);
        Fire(453000000);assert(high && deadline==473000000);
        if(tail){
            for(int half=0;half<8;++half){
                Fire(473000000+half*500000LL);
                assert(high==(half%2!=0));
                assert(deadline==473000000+(half+1)*500000LL);
            }
            Fire(477000000);
        }else Fire(473000000);
        assert(high && !armed);
    }
    std::cout<<"SYNCHRONIZED_START_OUTPUT=PASS acceptance_independent=1 minimum_lead=4001000us RTC_window=4000000us late_callback_no_extension=1 reset_before_and_during=1 replacement_epoch=1\n";
    std::cout<<"COMPLETION_POLICY_OUTPUT=PASS intro_and_repeat_start_steady=1 internal_blink_suppressed=1 final_four_blinks=1 nonfinal_segment_no_blink=1 cancel_high=1\n";
    std::cout<<"REPETITION_START_OUTPUT=PASS steady=4000000us blink_then_steady=1 countdown_off=1 final_has_no_extra_start=1 cancel_high=1\n";
    std::cout<<"GPIO33_OUTPUT=PASS active_low=1 boot_high=1 intro=4000000us blink=500000us four_cycles_each repetition_gap=4s cancel_high=1 legacy_high=1 absolute_phase=1 fail_high=1\n";
}
