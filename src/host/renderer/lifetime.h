#pragma once
#include <cstdint>

namespace renderer
{
// Only entries with a published view are candidates. Frame slots are waited on
// before picture advances. A zero view is reserved for the white texture.
constexpr bool CanRetire(uint32_t view, uint64_t lastUse, uint64_t picture, unsigned slots)
{
    return view && lastUse && picture > lastUse && picture - lastUse > slots;
}
}
