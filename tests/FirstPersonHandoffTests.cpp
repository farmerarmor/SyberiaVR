#include "FirstPersonHandoff.h"
#include <cassert>
#include <cstdio>

int main(){
    using H=firstperson::CameraHandoff;using A=H::Action;H handoff;
    // Loading while an object is already open must preserve its native camera.
    assert(handoff.Plan(true,true)==A::None);
    assert(handoff.Plan(true,false)==A::Acquire);
    handoff.Applied(A::Acquire,true);assert(handoff.Engaged());
    // Native activation captures its return camera before the next render.
    assert(handoff.BeforeInspection(true,false)==A::None);
    assert(handoff.BeforeInspection(false,true)==A::None);
    assert(handoff.BeforeInspection(false,false)==A::Release);
    handoff.Applied(A::Release,true);
    assert(handoff.BeforeInspection(false,false)==A::None);
    assert(handoff.Plan(true,true)==A::None);
    handoff.Applied(A::Acquire,true);
    // Ordinary native selection changes leave the gameplay lease in place.
    for(int i=0;i<100;++i)assert(handoff.Plan(true,false)==A::None);
    // Every inspection releases native activation once, then reacquires on exit.
    for(int i=0;i<12;++i){
        assert(handoff.Plan(true,true)==A::Release);
        handoff.Applied(A::Release,true);assert(!handoff.Engaged());
        for(int j=0;j<100;++j)assert(handoff.Plan(true,true)==A::None);
        assert(handoff.Plan(true,false)==A::Acquire);
        handoff.Applied(A::Acquire,true);
    }
    // F5-off releases ownership even if the game has selected a different camera.
    assert(handoff.Plan(false,false)==A::Release);
    handoff.Applied(A::Release,false);assert(handoff.Engaged());
    assert(handoff.Plan(false,false)==A::Release);
    handoff.Applied(A::Release,true);assert(handoff.Plan(false,false)==A::None);
    assert(handoff.Plan(false,true)==A::None);
    // An unsuccessful native acquisition must remain eligible for retry.
    handoff.Applied(A::Acquire,false);assert(!handoff.Engaged());
    assert(handoff.Plan(true,false)==A::Acquire);
    puts("Camera ownership release, repeated inspections, inspection startup and failure retry passed.");
}
