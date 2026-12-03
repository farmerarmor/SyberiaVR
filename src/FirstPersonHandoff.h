#pragma once

namespace firstperson {
// Tracks the camera activation owned by the mod, independently of the game's
// Current camera pointer. Selection changes do not lower a virtual camera's
// priority; only the native release operation actually relinquishes it.
class CameraHandoff {
public:
    enum class Action {None,Acquire,Release};
    Action Plan(bool session,bool inspection) const {
        bool required=session&&!inspection;
        return required==engaged?Action::None:required?Action::Acquire:Action::Release;
    }
    Action BeforeInspection(bool nativeRequested,bool cameraChangeInProgress) const {
        return engaged&&!nativeRequested&&!cameraChangeInProgress?Action::Release:Action::None;
    }
    void Applied(Action action,bool success){
        if(success&&action!=Action::None)engaged=action==Action::Acquire;
    }
    bool Engaged() const{return engaged;}
private:
    bool engaged{};
};
}
