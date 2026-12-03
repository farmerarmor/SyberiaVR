#pragma once
#include "VRMath.h"
#include <algorithm>
namespace fpmotion {
inline float TurnAxis(float axis,float deadzone){
    if(!std::isfinite(axis)||!std::isfinite(deadzone))return 0;
    deadzone=std::clamp(deadzone,0.f,.95f);float magnitude=std::clamp(std::abs(axis),0.f,1.f);
    if(magnitude<=deadzone)return 0;return std::copysign((magnitude-deadzone)/(1-deadzone),axis);
}
inline float Turn(float yaw,float axis,float dt,float degreesPerSecond,float deadzone){
    if(!std::isfinite(yaw))yaw=0;
    if(!std::isfinite(dt)||!std::isfinite(degreesPerSecond)||dt<=0)return yaw;
    return std::remainder(yaw+TurnAxis(axis,deadzone)*std::clamp(dt,0.f,.05f)*std::clamp(degreesPerSecond,0.f,360.f)*.01745329252f,6.28318530718f);
}
inline Quat Heading(float radians){return {0,std::sin(radians*.5f),0,std::cos(radians*.5f)};}
inline float YawAngle(Quat rotation){auto direction=Rotate(rotation,{0,0,1});return std::atan2(direction.x,direction.z);}
inline Vec3 CameraPosition(Vec3 root,Vec3 offset,float yaw){return root+Rotate(Heading(yaw),offset);}
}
