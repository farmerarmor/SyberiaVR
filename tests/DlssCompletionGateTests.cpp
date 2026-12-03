#include "DlssCompletionGate.h"
#include <cassert>

int main() {
    DlssCompletionGate<4> gate;
    assert(gate.Consume(100));

    assert(gate.Arm(1));
    assert(gate.Complete(1, 0, true));
    assert(!gate.Consume(1));
    assert(!gate.Complete(1, 1, true));

    assert(gate.Arm(2));
    assert(gate.Complete(2, 1, true));
    assert(gate.Complete(2, 0, true));
    assert(gate.Consume(2));
    assert(!gate.Consume(2));

    assert(gate.Arm(3));
    assert(gate.Complete(3, 0, true));
    assert(gate.Complete(3, 1, false));
    assert(!gate.Consume(3));
    assert(gate.Consume(4));

    assert(gate.Arm(5));
    assert(!gate.Arm(9));
    assert(!gate.Complete(9, 1, true));
    assert(gate.Complete(5, 0, true));
    assert(gate.Complete(5, 0, true));
    assert(gate.Complete(5, 1, true));
    assert(!gate.Consume(5));

    assert(gate.Arm(9));
    assert(!gate.Complete(5, 1, true));
    assert(!gate.Complete(9, -1, true));
    assert(!gate.Complete(9, 2, true));
    assert(gate.Complete(9, 0, true));
    assert(gate.Complete(9, 1, true));
    assert(gate.Consume(9));
}
