#include "ScriptedCameraPolicy.h"
#include "FirstPersonHandoff.h"
#include "NativeCameraReturnPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main(){
    using namespace scriptedcamera;
    using H=firstperson::CameraHandoff;using A=H::Action;
    assert(!ActionOwner(false,false));assert(!ActionOwner(false,true));
    assert(!ActionOwner(true,true));assert(ActionOwner(true,false));
    H handoff;handoff.Applied(A::Acquire,true);
    // Native selection changes and camera-owned blend locks keep the FP lease.
    State gameplay{false,ActionOwner(true,true)};assert(!gameplay.ShouldYield());
    assert(handoff.Plan(!gameplay.ShouldYield(),false)==A::None);
    // The chair claims movement before conversation starts. Yield at once.
    State entering{false,ActionOwner(true,false)};assert(entering.ShouldYield());
    assert(handoff.Plan(!entering.ShouldYield(),false)==A::Release);
    handoff.Applied(A::Release,true);
    // Sit flag may arrive separately, and clears before the exit animation ends.
    for(auto state:{State{true,true},State{true,false},State{false,true},State{false,false,true}}){
        assert(state.ShouldYield());assert(handoff.Plan(!state.ShouldYield(),false)==A::None);
        // A script-selected shot always takes priority over an empty-selector
        // recovery, including while first person is temporarily suspended.
        nativecamera::ReturnState native{true,true,false,true,true,true,true};
        assert(!native.NeedsReturn());
    }
    // Automatic resume preserves the user's enabled preference, after both end.
    State finished{false,false};assert(!finished.ShouldYield());
    assert(handoff.Plan(!finished.ShouldYield(),false)==A::Acquire);
    handoff.Applied(A::Acquire,true);assert(handoff.Engaged());
    assert(handoff.Plan(false,false)==A::Release); // F5-off stays off
    puts("Script entry before dialogue, seated/stand-up ownership, camera-blend exclusion and automatic resume passed.");
}
