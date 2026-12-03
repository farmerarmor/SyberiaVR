#pragma once
#include <cmath>

namespace nativeanimation {
inline bool OwnsCamera(bool scriptedRequested,bool mixerValid,float controllerWeight){
    return scriptedRequested||(mixerValid&&std::isfinite(controllerWeight)&&controllerWeight>.0001f);
}
}
