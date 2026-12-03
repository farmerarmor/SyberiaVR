#include "DesktopRenderPolicy.h"
#include "NativeEnvironment.h"
#include <cassert>
#include <cstdio>
int main(){
    using desktoprender::State;
    State ready{true,true,true,true,true,true,true,false};assert(ready.CanOmitWorld());
    assert(desktoprender::KeepAfterRender(true,3));
    for(unsigned eyes=0;eyes<3;++eyes){assert(!desktoprender::KeepAfterRender(true,eyes));assert(desktoprender::KeepAfterRender(false,eyes));}
    for(int reason=0;reason<8;++reason){auto state=ready;switch(reason){
        case 0:state.requested=false;break;case 1:state.freshHeadsetFrame=false;break;case 2:state.originalSource=false;break;
        case 3:state.onscreen=false;break;case 4:state.uiReady=false;break;case 5:state.markersInEyes=false;break;case 6:state.mirrorReady=false;break;case 7:state.warmingUp=true;break;
    }assert(!state.CanOmitWorld());}
    environment::Warmup warmup;environment::Key scene{123,0,9};assert(warmup.Observe(scene)&&warmup.NeedsNative());
    assert(!warmup.Complete(scene,10,true,false,true));assert(!warmup.Complete(scene,10,false,true,true));assert(!warmup.Complete(scene,10,true,true,false));
    assert(!warmup.Complete(scene,10,true,true,true));assert(warmup.Remaining()==2);
    assert(!warmup.Complete(scene,10,true,true,true)&&warmup.Remaining()==2);
    assert(!warmup.Complete(scene,11,true,true,true));assert(warmup.Complete(scene,12,true,true,true)&&!warmup.NeedsNative());
    scene.cameraGeneration++;assert(warmup.Observe(scene)&&warmup.NeedsNative());

    environment::Warmup firstPerson;
    const auto firstShot = environment::KeyForFrame(123, 7, 10, true);
    assert(firstPerson.Observe(firstShot));
    assert(!firstPerson.Complete(firstShot, 40, true, true, true));
    assert(!firstPerson.Complete(firstShot, 41, true, true, true));
    assert(firstPerson.Complete(firstShot, 42, true, true, true));
    for (uint64_t selection = 11; selection <= 24; ++selection) {
        const auto selected = environment::KeyForFrame(123, 7, selection, true);
        assert(!firstPerson.Observe(selected));
        assert(!firstPerson.NeedsNative());
    }
    auto originalView = ready;
    originalView.markersInEyes = false;
    originalView.warmingUp = firstPerson.NeedsNative();
    assert(!originalView.CanOmitWorld());
    const auto sameLevelAfterHandoff = environment::KeyForFrame(123, 7, 25, true);
    assert(!firstPerson.Observe(sameLevelAfterHandoff));
    assert(!firstPerson.NeedsNative());

    const auto changedLevel = environment::KeyForFrame(123, 8, 25, true);
    assert(firstPerson.Observe(changedLevel) && firstPerson.Remaining() == 3);
    const auto changedSource = environment::KeyForFrame(124, 8, 25, true);
    assert(firstPerson.Observe(changedSource) && firstPerson.Remaining() == 3);
    const auto selectionBased = environment::KeyForFrame(124, 8, 25, false);
    assert(firstPerson.Observe(selectionBased) && firstPerson.Remaining() == 3);
    const auto unknownLevel = environment::KeyForFrame(124, 0, 26, true);
    assert(unknownLevel == environment::KeyForFrame(124, 0, 26, false));
    assert(firstPerson.Observe(unknownLevel) && firstPerson.Remaining() == 3);
    puts("Desktop fallback for scripted/lookup UI, native-source validation, failed mirror and completed-frame environment warmup passed.");
}
