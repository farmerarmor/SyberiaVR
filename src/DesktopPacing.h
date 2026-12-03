#pragma once
#include <cstdint>
namespace desktopclock {
struct Limits {int vSync{},frameRate{-1};};
struct Result {bool checked{},read{},vSyncChanged{},rateChanged{},failed{};};
class Guard {
    bool active{};uint64_t nextCheck{};
public:
    template<class Backend> Result Tick(uint64_t now,bool enabled,Backend& backend){
        Result result{};
        if(!enabled){active=false;nextCheck=0;return result;}
        if(active&&now<nextCheck)return result;
        active=true;nextCheck=now+250;result.checked=true;
        Limits limits{};result.read=backend.Read(limits);
        if(!result.read){result.failed=true;return result;}
        if(limits.vSync!=0){result.vSyncChanged=backend.VSync(0);result.failed|=!result.vSyncChanged;}
        if(limits.frameRate!=-1){result.rateChanged=backend.FrameRate(-1);result.failed|=!result.rateChanged;}
        return result;
    }
};
}
