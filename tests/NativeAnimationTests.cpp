#include "NativeAnimationPolicy.h"
#include "FirstPersonHandoff.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <initializer_list>

int main(){
    using namespace nativeanimation;using H=firstperson::CameraHandoff;using A=H::Action;
    H camera;camera.Applied(A::Acquire,true);
    assert(!OwnsCamera(false,true,0));assert(!OwnsCamera(false,false,1));
    // Native script begins before its first visible blend sample.
    assert(OwnsCamera(true,true,0));assert(OwnsCamera(true,false,0));
    assert(camera.Plan(!OwnsCamera(true,true,0),false)==A::Release);
    camera.Applied(A::Release,true);
    // Hold through a looping action and the complete blend back to locomotion.
    assert(OwnsCamera(true,true,1));
    for(float weight:{1.f,.5f,.01f}){assert(OwnsCamera(false,true,weight));assert(camera.Plan(!OwnsCamera(false,true,weight),false)==A::None);}
    // A new action during blend-out keeps ownership; cancellation/forced return
    // clears native preference and zeroes weight without a timeout or clip list.
    assert(OwnsCamera(true,true,.1f));assert(!OwnsCamera(false,true,0));
    assert(camera.Plan(!OwnsCamera(false,true,0),false)==A::Acquire);
    assert(!OwnsCamera(false,true,std::numeric_limits<float>::quiet_NaN()));
    assert(!OwnsCamera(false,true,std::numeric_limits<float>::infinity()));
    assert(!OwnsCamera(false,true,-1));
    puts("Shared animation entry, looping actions, real blend-out, reentry, cancellation and native locomotion resume passed.");
}
