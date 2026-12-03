#include "UISizing.h"
#include "UIPlacement.h"
#include <cassert>
#include <cstdio>
#include <limits>
int main(){
    using namespace uisizing;
    auto startup=Resolve({1280,720},{0,0,1280,720});auto gameplay=Resolve({1920,1080},{0,0,1920,1080});assert((startup==Size{1280,720}));assert((gameplay==Size{1920,1080}));assert(startup!=gameplay);
    float cursorX=960,cursorY=540;assert(cursorX/startup.width==.75f&&1-cursorY/startup.height==.25f);assert(cursorX/gameplay.width==.5f&&1-cursorY/gameplay.height==.5f);
    assert((Resolve({1920,1080},{160,90,1600,900})==Size{1920,1080}));assert((Resolve({0,0},{0,0,1920,1080})==Size{1920,1080}));assert((Resolve({1280,720},{0,0,1920,1080})==Size{1920,1080}));assert((Resolve({1280,720},{0,0,1280,720})==startup));
    assert(!Valid(Resolve({0,0},{0,0,0,0})));assert(!Valid(Resolve({0,0},{0,0,std::numeric_limits<float>::infinity(),1080})));assert(!Valid(Resolve({16000,9000},{0,0,16000,9000})));
    for(bool asymmetric:{false,true})for(bool partial:{false,true}){
        Matrix projection=asymmetric?Projection(-.7f,.85f,.75f,-.65f,.03f,2600.f):Projection(-.7984257f,.7984257f,.5235988f,-.5235988f,.03f,2600.f);
        Rect viewport=partial?Rect{160,90,1600,900}:Rect{0,0,1920,1080};Vec3 origin{-.35f,1.6f,.22f};Quat yaw{0,std::sin(.4f),0,std::cos(.4f)};auto placed=uiplacement::Build(projection,viewport,gameplay,origin,yaw);assert(placed.valid);
        for(float u:{0.f,.2f,.5f,1.f})for(float v:{0.f,.3f,.5f,1.f}){
            Vec3 offset{(u-.5f)*placed.width,(v-.5f)*placed.height,0};auto xrPoint=placed.position+Rotate(placed.orientation,offset);Vec3 unityPoint{xrPoint.x,xrPoint.y,-xrPoint.z};auto local=Rotate(Inv(yaw),unityPoint-origin);
            float projectedX=(projection.m[0]*local.x/local.z-projection.m[8]+1)*.5f*viewport.width+viewport.x;float projectedY=(projection.m[5]*local.y/local.z-projection.m[9]+1)*.5f*viewport.height+viewport.y;
            assert(std::abs(projectedX-u*gameplay.width)<.005f&&std::abs(projectedY-v*gameplay.height)<.005f);
        }
    }
    puts("UI follows startup/gameplay/resized viewport dimensions; the observed native cursor center maps to capture center; invalid sizes rejected.");
}
