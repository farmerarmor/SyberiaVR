#include "NativeCameraReturnPolicy.h"
#include <cassert>
#include <cstdio>

int main(){
    using namespace nativecamera;
    assert(CanRemember(true,false,false,true));
    assert(!CanRemember(false,false,false,true));assert(!CanRemember(true,true,false,true));
    assert(!CanRemember(true,false,true,true));assert(!CanRemember(true,false,false,false));
    assert(CanRestoreBeforeInspection(false,true,true));
    assert(!CanRestoreBeforeInspection(true,true,true));
    assert(!CanRestoreBeforeInspection(false,false,true));
    assert(!CanRestoreBeforeInspection(false,true,false));

    int lookupCamera{},otherCamera{};
    assert(OwnsInspectionCamera(&lookupCamera,&lookupCamera,&lookupCamera));
    assert(OwnsInspectionCamera(&lookupCamera,nullptr,&lookupCamera));
    assert(!OwnsInspectionCamera(&lookupCamera,&otherCamera,&lookupCamera));
    assert(!OwnsInspectionCamera(&lookupCamera,nullptr,&otherCamera));
    assert(!OwnsInspectionCamera(nullptr,nullptr,nullptr));

    CompletedInspectionState completed{true,true,false,true,false,false,0};
    assert(completed.NeedsExit(false));
    for(int condition=0;condition<6;++condition){
        auto state=completed;
        switch(condition){
            case 0: state.zoneInactive=false; break;
            case 1: state.conditionFailed=false; break;
            case 2: state.interactionOwnsZone=true; break;
            case 3: state.closeAllowed=false; break;
            case 4: state.zoneTransitionPending=true; break;
            case 5: state.brainBlending=true; break;
        }
        assert(!state.NeedsExit(false));
    }
    CompletedInspectionGate closed;
    assert(!closed.Observe(100,1.0,1,2,completed));
    assert(!closed.Observe(100,1.3,1,2,completed)); // another pass on frame 100
    assert(!closed.Observe(101,1.3,1,2,completed));
    assert(closed.Observe(102,1.4,1,2,completed));
    assert(!closed.Observe(103,2.0,1,2,completed)); // one recovery per interaction
    auto blending=completed;
    blending.brainBlending=true;
    assert(!closed.Observe(104,2.1,1,2,blending));
    assert(!closed.Observe(105,2.5,1,2,completed)); // a temporary block does not retry
    assert(!closed.Observe(106,2.6,1,3,completed)); // a new inspection must settle
    assert(!closed.Observe(107,2.8,1,3,blending));
    assert(!closed.Observe(108,3.0,1,3,completed));
    assert(!closed.Observe(109,3.1,1,3,completed));
    assert(!closed.Observe(110,3.24,1,3,completed));
    assert(closed.Observe(111,3.25,1,3,completed));

    // A manually closed zone can keep its authored condition true.
    auto manual=completed;
    manual.conditionFailed=false;
    manual.nativeCloseDelay=1.0;
    assert(!closed.Observe(200,5.0,4,5,manual));
    auto open=manual;
    open.zoneInactive=false;
    open.interactionOwnsZone=true;
    assert(!closed.Observe(201,6.0,4,5,open));
    assert(!closed.Observe(202,7.0,4,5,manual));
    assert(!closed.Observe(203,7.25,4,5,manual));
    assert(!closed.Observe(204,8.0,4,5,manual));
    assert(closed.Observe(205,8.25,4,5,manual));
    ReturnState stuck{true,true,false,false,true,true,true};assert(stuck.NeedsReturn());
    // A live native selection, an inspection, a missing/destroyed saved shot, or
    // still-owned first-person camera must never trigger a replacement.
    for(int blocked=0;blocked<7;++blocked){auto state=stuck;switch(blocked){case 0:state.originalRequested=false;break;case 1:state.gameplay=false;break;case 2:state.inspection=true;break;case 3:state.nativeCameraSelected=true;break;case 4:state.brainUsesFirst=false;break;case 5:state.firstReleased=false;break;case 6:state.savedCameraValid=false;break;}assert(!state.NeedsReturn());}
    ReturnGate gate;assert(!gate.Observe(20,stuck));
    for(int eye=0;eye<20;++eye)assert(!gate.Observe(20,stuck));
    assert(!gate.Observe(21,stuck));assert(gate.Observe(22,stuck));
    for(uint64_t frame=23;frame<52;++frame)assert(!gate.Observe(frame,stuck));assert(gate.Observe(52,stuck));
    auto inspection=stuck;inspection.inspection=true;assert(!gate.Observe(53,inspection));
    assert(!gate.Observe(54,stuck));assert(!gate.Observe(55,stuck));assert(gate.Observe(56,stuck));
    gate.Reset();assert(!gate.Observe(500,stuck));assert(!gate.Observe(501,stuck));assert(gate.Observe(502,stuck));
    assert(!gate.Observe(600,stuck));assert(!gate.Observe(601,stuck));assert(gate.Observe(602,stuck));
    puts("Native-camera candidate exclusion, authored-shot return guards, inspection priority, scene reset and distinct-frame settling passed.");
}
