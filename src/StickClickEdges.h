#pragma once
namespace gamepadkeys {
struct Clicks {bool recenter{},toggleCamera{};};
class StickClickEdges {
public:
    Clicks Update(bool eligible,bool left,bool right){
        if(!eligible){armed=false;leftHeld=left;rightHeld=right;return {};}
        if(!armed){armed=!left&&!right;leftHeld=left;rightHeld=right;return {};}
        Clicks result{left&&!leftHeld,right&&!rightHeld};leftHeld=left;rightHeld=right;return result;
    }
private:
    bool armed{},leftHeld{},rightHeld{};
};
}
