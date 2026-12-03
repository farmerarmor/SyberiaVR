#include "VRMath.h"
#include "PairGate.h"
#include <cassert>
#include <cstdio>
bool Near(float a,float b){return std::abs(a-b)<.0001f;}
int main(){
    auto p=Projection(-.7f,.9f,.8f,-.6f,.03f,1000.f);
    auto ndcX=[&](float angle){float z=-2,x=std::tan(angle)*2;return (p.m[0]*x+p.m[8]*z)/(-z);};
    auto ndcY=[&](float angle){float z=-2,y=std::tan(angle)*2;return (p.m[5]*y+p.m[9]*z)/(-z);};
    assert(Near(ndcX(-.7f),-1)&&Near(ndcX(.9f),1));assert(Near(ndcY(-.6f),-1)&&Near(ndcY(.8f),1));
    auto zndc=[&](float z){return (p.m[10]*z+p.m[14])/(-z);};assert(Near(zndc(-.03f),-1)&&Near(zndc(-1000.f),1));
    Quat turn{0,std::sin(.5f),0,std::cos(.5f)};Vec3 left{-.032f,0,0},right{.032f,0,0};auto delta=Rotate(turn,right-left);assert(Near(std::sqrt(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z),.064f));auto undo=Rotate(Inv(turn),Rotate(turn,{1,2,3}));assert(Near(undo.x,1)&&Near(undo.y,2)&&Near(undo.z,3));
    assert(CompletePair({42,100,3},{42,100,3},42));
    assert(!CompletePair({42,100,3},{41,100,3},42));assert(!CompletePair({42,100,3},{42,99,3},42));assert(!CompletePair({42,100,3},{42,100,1},42));assert(!CompletePair({42,100,3},{42,100,3},41));assert(!CompletePair({0,100,3},{0,100,3},0));
    puts("Asymmetric projections, clip depth, tracking rotation/IPD and incomplete/stale pair rejection passed.");
}
