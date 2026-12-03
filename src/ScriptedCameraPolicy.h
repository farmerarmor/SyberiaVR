#pragma once

namespace scriptedcamera {
struct State {
    bool sitting{},actionPreventsMovement{},animationOwned{};
    bool ShouldYield() const {return sitting||actionPreventsMovement||animationOwned;}
};
inline bool ActionOwner(bool exists,bool camera){return exists&&!camera;}
}
