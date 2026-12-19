#include "host/renderer/lifetime.h"
using renderer::CanRetire;
static_assert(!CanRetire(0, 1, 100, 5));
static_assert(!CanRetire(3, 0, 100, 5));
static_assert(!CanRetire(3, 95, 100, 5));
static_assert(!CanRetire(3, 101, 100, 5));
static_assert(CanRetire(3, 94, 100, 5));
#include <cassert>
struct Surface
{
    int Width, Height, Format, Dimension, DepthOrArraySize, MipLevels;
    struct { int Count, Quality; } SampleDesc;
};
int main()
{
    renderer::PageHistory history;
    history.Write(511, 1, 3);
    assert(!history.MostlyReplaced(511, 5, 2));
    history.Write(511, 3, 4);
    assert(history.MostlyReplaced(511, 5, 3));
    assert(history.MostlyReplaced(0, 2, 3));
    assert(!history.MostlyReplaced(0, 2, 4));
    assert(!history.MostlyReplaced(0, 0, 0));
    history.Write(510, 1, 5);
    history.Write(2, 1, 5);
    assert(!history.MostlyReplaced(510, 5, 4));
    history.Write(510, 5, 5);
    history.Write(510, 2, 5);
    assert(history.MostlyReplaced(511, 3, 4));
    history.Write(510, 1, 6);
    assert(!history.MostlyReplaced(510, 5, 5));
    history.Write(510, 512, 6);
    assert(history.MostlyReplaced(0, 512, 5));
    Surface a{640, 448, 1, 2, 1, 1, {1, 0}}, b = a;
    assert(renderer::MatchingSurfaces(a, b));
    b.Format++;
    assert(!renderer::MatchingSurfaces(a, b));
    b = a;
    b.SampleDesc.Count = 4;
    assert(!renderer::MatchingSurfaces(a, b));
    b = a;
    b.Height = 224;
    assert(!renderer::MatchingSurfaces(a, b));
}
