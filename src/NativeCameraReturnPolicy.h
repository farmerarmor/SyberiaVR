#pragma once
#include <cstdint>
#include <limits>

namespace nativecamera {
inline bool CanRemember(bool alive,bool first,bool lookup,bool activeHierarchy){
    return alive&&!first&&!lookup&&activeHierarchy;
}
// Called synchronously after relinquishing the mod's first-person lease, just
// before a native interaction snapshots its return camera.
inline bool CanRestoreBeforeInspection(bool hasNativeSelection,bool firstReleased,bool savedCameraValid){
    return !hasNativeSelection&&firstReleased&&savedCameraValid;
}

inline bool OwnsInspectionCamera(const void* current,const void* used,const void* lastUsed){
    return current&&current==(used?used:lastUsed);
}

struct CompletedInspectionState {
    bool zoneInactive{},conditionFailed{},interactionOwnsZone{},closeAllowed{};
    bool zoneTransitionPending{},brainBlending{};
    double nativeCloseDelay{};

    bool NeedsExit(bool observedInteraction) const {
        return closeAllowed&&zoneInactive&&!interactionOwnsZone&&
            (conditionFailed||observedInteraction)&&!zoneTransitionPending&&!brainBlending;
    }
};

class CompletedInspectionGate {
public:
    bool Observe(uint64_t frame,double time,uintptr_t zone,uintptr_t camera,
                 const CompletedInspectionState& state){
        if(zone!=lastZone||camera!=lastCamera||frame<lastFrame){
            Reset();
            lastZone=zone;
            lastCamera=camera;
        }
        if(state.interactionOwnsZone){
            observedInteraction=true;
            attempted=false;
        }
        if(!state.NeedsExit(observedInteraction)){
            frames=0;
            return false;
        }
        if(attempted)return false;
        if(!frames){
            lastFrame=frame;
            since=time;
            frames=1;
            return false;
        }
        if(frame==lastFrame)return false;
        lastFrame=frame;
        if(frames<3)++frames;
        if(frames<3||time-since<state.nativeCloseDelay+0.25)return false;
        attempted=true;
        return true;
    }

    void Reset(){*this={};}

private:
    uintptr_t lastZone{},lastCamera{};
    uint64_t lastFrame{};
    double since{};
    unsigned frames{};
    bool observedInteraction{},attempted{};
};

struct ReturnState {
    bool originalRequested{},gameplay{},inspection{},nativeCameraSelected{};
    bool brainUsesFirst{},firstReleased{},savedCameraValid{};
    bool NeedsReturn() const {
        return originalRequested&&gameplay&&!inspection&&!nativeCameraSelected&&
            brainUsesFirst&&firstReleased&&savedCameraValid;
    }
};
class ReturnGate {
public:
    void Reset(){lastFrame=lastAttempt=Unknown;stableFrames=0;}
    bool Observe(uint64_t frame,const ReturnState& state){
        if(!state.NeedsReturn()){Reset();lastFrame=frame;return false;}
        if(frame==lastFrame)return false;
        stableFrames=lastFrame!=Unknown&&frame>lastFrame&&frame-lastFrame==1?stableFrames+1:1;
        lastFrame=frame;if(stableFrames<3)return false;
        if(lastAttempt!=Unknown&&frame>=lastAttempt&&frame-lastAttempt<30)return false;
        lastAttempt=frame;return true;
    }
private:
    static constexpr uint64_t Unknown=std::numeric_limits<uint64_t>::max();
    uint64_t lastFrame{Unknown},lastAttempt{Unknown};unsigned stableFrames{};
};
}
