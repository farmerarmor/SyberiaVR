#include "StickClickEdges.h"
#include <cassert>
#include <cstdio>
int main(){
    gamepadkeys::StickClickEdges edges;auto e=edges.Update(true,true,true);assert(!e.recenter&&!e.toggleCamera);
    e=edges.Update(true,false,false);assert(!e.recenter&&!e.toggleCamera);
    e=edges.Update(true,true,false);assert(e.recenter&&!e.toggleCamera);
    for(int i=0;i<300;++i){e=edges.Update(true,true,false);assert(!e.recenter&&!e.toggleCamera);}
    edges.Update(true,false,false);e=edges.Update(true,false,true);assert(!e.recenter&&e.toggleCamera);
    for(int i=0;i<300;++i){e=edges.Update(true,false,true);assert(!e.recenter&&!e.toggleCamera);}
    edges.Update(false,false,true);e=edges.Update(true,false,true);assert(!e.toggleCamera);
    edges.Update(true,false,false);e=edges.Update(true,true,true);assert(e.recenter&&e.toggleCamera);
    edges.Update(false,false,false);edges.Update(true,false,false);e=edges.Update(true,false,true);assert(e.toggleCamera&&!e.recenter);
    puts("Stick-click press/hold/release, simultaneous clicks and focus/device rearm passed.");
}
