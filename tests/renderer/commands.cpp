#include "hal/gs.h"
#include <cassert>
#include <type_traits>
using hal::GsPrim;
using Op = GsPrim::Op;
static_assert(std::is_trivially_copyable_v<GsPrim> && sizeof(GsPrim) % 8 == 0);

int main()
{
    GsPrim p{};
    p.type = GsPrim::kLocalCopy;
    p.Remap(5, 20);
    assert(p.Operation() == Op::Copy && p.shapeIndex == 0 && p.memIdx == -1);
    p.type = native::kPrimShape;
    p.tex = 0;
    p.memPal = 1;
    p.shapeIndex = 3;
    p.Remap(2, 4);
    assert(p.Operation() == Op::Shape && p.shapeIndex == 7 && p.tex == 2 && p.memPal == 3);
    p.type = 6;
    assert(p.Operation() == Op::Draw);
    p.darken = true;
    p.composite = { 0, 127, 128, 0xFFFFFF };
    p.Remap(1, 1);
    assert(p.Operation() == Op::Composite && p.composite.fix == 127 && p.memIdx == -1);
    p.type = GsPrim::kDeadPrim;
    assert(p.Operation() == Op::Discard);
}
