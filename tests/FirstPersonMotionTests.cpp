#include "FirstPersonMotion.h"
#include <cassert>
#include <limits>
#include <cstdio>
bool Near(float a,float b){return std::abs(a-b)<.0001f;}
int main(){
    // Neutral/noisy right stick cannot rotate the view while the left stick walks.
    float yaw=.7f;for(int i=0;i<900;++i)yaw=fpmotion::Turn(yaw,.1f,1.f/90,90,.2f);assert(Near(yaw,.7f));
    yaw=0;for(int i=0;i<90;++i)yaw=fpmotion::Turn(yaw,1,1.f/90,90,.2f);assert(Near(yaw,1.57079633f));
    auto forward=Rotate(fpmotion::Heading(yaw),{0,0,1}),strafe=Rotate(fpmotion::Heading(yaw),{1,0,0});assert(Near(forward.x,1)&&Near(forward.z,0));assert(Near(strafe.x,0)&&Near(strafe.z,-1));
    // Stable root offset is independent of walking animations and body-facing yaw.
    Vec3 offset{0,1.598f,.2f};auto a=fpmotion::CameraPosition({3,5,7},offset,yaw),b=fpmotion::CameraPosition({4,5,7},offset,yaw);assert(Near(b.x-a.x,1)&&Near(b.y-a.y,0)&&Near(b.z-a.z,0));assert(Near(a.y,6.598f));
    assert(Near(fpmotion::Turn(.5f,1,0,90,.2f),.5f));assert(Near(fpmotion::Turn(.5f,std::numeric_limits<float>::quiet_NaN(),.01f,90,.2f),.5f));
    assert(Near(fpmotion::Turn(0,1,20,90,.2f),.078539816f));
    puts("Smooth-turn rate/deadzone, neutral heading, stable root anchor and once-only movement basis passed.");
}
