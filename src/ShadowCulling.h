#pragma once
namespace shadowcull {
bool Install(bool shareWorld);
bool Prepare(void* commonCamera,void* leftCamera,void* rightCamera,bool enabled,bool shareWorld);
void InvalidateWorldReuse();
void End();
}
