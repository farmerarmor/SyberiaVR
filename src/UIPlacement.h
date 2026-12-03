#pragma once
#include "VRMath.h"
#include "UISizing.h"
namespace uiplacement {
struct Placement {Vec3 position{};Quat orientation{};float width{},height{};bool valid{};};
// Map the captured desktop pixel rectangle to the native camera's rays.
// The native camera maps to the recenter origin/yaw in OpenXR space.
inline Placement Build(const Matrix& projection,uisizing::Rect viewport,uisizing::Size texture,Vec3 origin,Quat yaw,float distance=1.5f){
    Placement result;
    if(!uisizing::Valid(texture)||!std::isfinite(distance)||distance<=0||!std::isfinite(viewport.x)||!std::isfinite(viewport.y)||!std::isfinite(viewport.width)||!std::isfinite(viewport.height)||viewport.width<=0||viewport.height<=0)return result;
    float xx=projection.m[0],yy=projection.m[5],ox=projection.m[8],oy=projection.m[9];
    if(!std::isfinite(xx)||!std::isfinite(yy)||!std::isfinite(ox)||!std::isfinite(oy)||xx<=0||yy<=0||std::abs(projection.m[11]+1)>.001f||std::abs(projection.m[15])>.001f)return result;
    float centerX=distance*((texture.width-2*viewport.x)/viewport.width-1+ox)/xx;
    float centerY=distance*((texture.height-2*viewport.y)/viewport.height-1+oy)/yy;
    auto point=origin+Rotate(yaw,{centerX,centerY,distance});
    result.position={point.x,point.y,-point.z};result.orientation={-yaw.x,-yaw.y,yaw.z,yaw.w};
    result.width=2*distance*texture.width/(viewport.width*xx);result.height=2*distance*texture.height/(viewport.height*yy);
    result.valid=std::isfinite(result.width)&&std::isfinite(result.height)&&result.width>0&&result.height>0;return result;
}
}
