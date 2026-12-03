#pragma once
#include <cstdint>
namespace nativecamera {
void Initialize();
void Remember(void* view,void* level,void* first,bool gameplay,bool inspection);
void RestoreBeforeInspection(void* view,void* level,void* first);
void FinishInspection(void* view,void* level,bool lookup,void* activeInteraction,bool canClose);
void Restore(void* view,void* level,void* first,bool originalRequested,bool gameplay,bool inspection);
uint64_t Generation();
uint64_t LevelGeneration();
}
