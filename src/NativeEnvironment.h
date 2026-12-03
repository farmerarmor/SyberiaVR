#pragma once
#include <cstdint>
namespace environment {
struct Key {
    uintptr_t camera{};
    uint64_t levelGeneration{}, cameraGeneration{};
    bool operator==(const Key&) const = default;
};

inline Key KeyForFrame(uintptr_t camera, uint64_t levelGeneration, uint64_t cameraGeneration,
                       bool byLevel) {
    // A saved authored camera selection is for the handoff back to original
    // view. The tracked gameplay cameras can keep their current environment.
    if (byLevel && levelGeneration)
        return {camera, levelGeneration, 0};
    return {camera, 0, cameraGeneration};
}

// Prime the source camera on environment changes before omitting its world
// render. Count completed stereo/native/UI frames.
class Warmup {
    Key key{};bool initialized{};unsigned requested=3,remaining{};uint64_t completedFrame=UINT64_MAX;
public:
    explicit Warmup(unsigned frames=3):requested(frames){}
    bool Observe(Key next){if(!next.camera)return false;if(initialized&&key==next)return false;key=next;initialized=true;remaining=requested;completedFrame=UINT64_MAX;return true;}
    bool NeedsNative()const{return initialized&&remaining>0;}
    unsigned Remaining()const{return remaining;}
    bool Complete(Key current,uint64_t frame,bool nativeRendered,bool pairComplete,bool uiReady){
        if(!initialized||key!=current||!remaining||completedFrame==frame||!nativeRendered||!pairComplete||!uiReady)return false;
        completedFrame=frame;return --remaining==0;
    }
};
}
