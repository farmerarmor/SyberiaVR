#include "DesktopPacing.h"
#include <cassert>
#include <cstdio>
struct Backend {
    desktopclock::Limits limits{};bool readable{true},writable{true};unsigned reads{},vSyncWrites{},rateWrites{};
    bool Read(desktopclock::Limits& out){++reads;if(!readable)return false;out=limits;return true;}
    bool VSync(int value){++vSyncWrites;if(!writable)return false;limits.vSync=value;return true;}
    bool FrameRate(int value){++rateWrites;if(!writable)return false;limits.frameRate=value;return true;}
};
int main(){
    desktopclock::Guard guard;Backend backend;
    auto result=guard.Tick(0,false,backend);assert(!result.checked&&backend.reads==0);
    result=guard.Tick(1,true,backend);assert(result.checked&&result.read&&!result.failed&&backend.reads==1&&backend.vSyncWrites==0&&backend.rateWrites==0);
    backend.limits={2,60};
    for(unsigned now=2;now<251;++now)assert(!guard.Tick(now,true,backend).checked);
    result=guard.Tick(251,true,backend);assert(result.vSyncChanged&&result.rateChanged&&!result.failed&&backend.limits.vSync==0&&backend.limits.frameRate==-1);
    backend.limits={1,30};guard.Tick(252,false,backend);assert(backend.limits.vSync==1&&backend.limits.frameRate==30);
    result=guard.Tick(253,true,backend);assert(result.checked&&result.vSyncChanged&&result.rateChanged);
    auto writes=backend.vSyncWrites+backend.rateWrites;backend.readable=false;
    result=guard.Tick(503,true,backend);assert(result.failed&&!result.read&&backend.vSyncWrites+backend.rateWrites==writes);
    backend.readable=true;backend.writable=false;backend.limits={1,90};
    result=guard.Tick(753,true,backend);assert(result.failed&&!result.vSyncChanged&&!result.rateChanged&&backend.limits.frameRate==90);
    backend.writable=true;result=guard.Tick(1003,true,backend);assert(result.vSyncChanged&&result.rateChanged&&!result.failed);
    for(uint64_t now=1253;now<10000;now+=250){result=guard.Tick(now,true,backend);assert(result.checked&&!result.vSyncChanged&&!result.rateChanged);}
    puts("Reapplied desktop caps removed within 250 ms; inactive VR untouched; unchanged values avoid writes; unavailable and failed calls retry safely.");
}
