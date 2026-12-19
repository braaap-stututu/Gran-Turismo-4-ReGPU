#include "native/mesh_window.h"
#include <cassert>

int main()
{
    native::MeshWindow ring(4 * 4096);
    uint64_t at;
    assert(!ring.Allocate(0, at) && !ring.Allocate(4097, at));
    assert(ring.Allocate(4080, at) && at == 0);
    assert(ring.Allocate(32, at) && at == 4080);
    auto first = ring.Pin(4080, 32);
    auto again = ring.Pin(4080, 32);
    assert(ring.Allocate(4096, at) && ring.Allocate(4096, at));
    assert(!ring.Live(0));
    const auto head = ring.Head();
    ring.Retire(first);
    assert(!ring.Allocate(4096, at) && ring.Head() == head);
    ring.Retire(again);
    assert(ring.Allocate(4096, at) && at == ring.Capacity());
    assert(!ring.Live(0) && ring.Live(at));
    // Collision with the second page of an allocation that straddles a boundary.
    native::MeshWindow second(4 * 4096);
    assert(second.Allocate(4096, at) && second.Allocate(4096, at));
    auto ticket = second.Pin(4096, 4096);
    assert(second.Allocate(4096, at) && second.Allocate(4096, at));
    assert(second.Allocate(4080, at));
    assert(!second.Allocate(32, at));
    second.Retire(ticket);
    assert(second.Allocate(32, at));
}
