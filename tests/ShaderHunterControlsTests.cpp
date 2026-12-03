#include "ShaderHunterControls.h"
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace syberia::hunter;
static void Check(bool value, const char* label) { if (!value) { fprintf(stderr, "FAIL %s\n", label); exit(1); } }
int main() {
    KeyRepeat repeat;
    repeat.Begin(106, 1000);
    Check(repeat.Poll(1499, true) == 0, "no early repeat");
    Check(repeat.Poll(1500, true) == 106, "first step at half a second");
    Check(repeat.Poll(1999, true) == 0 && repeat.Poll(2000, true) == 106, "subsequent half-second step");
    Check(repeat.Poll(2100, false) == 0 && repeat.Poll(4000, true) == 0, "release stops repeats");
    repeat.Begin(107, 4000);
    Check(repeat.Poll(4500, true) == 107, "opposite direction starts a fresh delay");
    Check(repeat.Poll(9000, true) == 107 && repeat.Poll(9001, true) == 0, "busy UI cannot burst through shaders");
    repeat.Stop(); Check(repeat.Poll(10000, true) == 0, "explicit stop");

    auto data = std::make_unique<Shared>(); data->magic = Magic; data->capacity = Capacity; data->count = 2;
    for (uint32_t version : {1u, Version}) {
        data->version = version;
        auto entries = ShaderEntries(data.get());
        Check(entries == reinterpret_cast<Entry*>(reinterpret_cast<unsigned char*>(data.get()) + (version == 1 ? 80 : 96)), "versioned IPC entry offset");
        entries[0].id = 24; entries[0].stage = PS; entries[0].hash = 123; entries[0].disabled = 1; entries[0].saved = 1;
        entries[0].uses = 1000000; entries[0].binds = 2000000; entries[0].skipped = 30;
        entries[1].id = 135; entries[1].stage = CS; entries[1].uses = 50000;
        data->flagsSaved = 3; data->flagRequest = 135;
        Check(ResetUses(data.get()) == 2 && entries[0].uses == 0 && entries[1].uses == 0, "reset graphics and compute use counts");
        Check(entries[0].id == 24 && entries[0].hash == 123 && entries[0].disabled == 1 && entries[0].saved == 1 &&
            entries[0].binds == 2000000 && entries[0].skipped == 30 && data->flagsSaved == 3 && data->flagRequest == 135,
            "reset preserves shader identities, disabled states, flags and other diagnostics");
    }
    data->version = 999; Check(ResetUses(data.get()) == 0, "reject unknown IPC layout");
    puts("PASS 500 ms hold repeat, release and direction changes, no catch-up bursts, v1/v2 IPC reset preserves selections and flags");
}
