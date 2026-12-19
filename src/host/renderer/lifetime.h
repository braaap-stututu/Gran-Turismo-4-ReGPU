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

namespace renderer
{
// Only same-format, whole 2D copies are used by the target cache.
template<class Desc> constexpr bool MatchingSurfaces(const Desc& a, const Desc& b)
{
    return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format &&
        a.Dimension == b.Dimension && a.DepthOrArraySize == b.DepthOrArraySize &&
        a.MipLevels == b.MipLevels && a.SampleDesc.Count == b.SampleDesc.Count &&
        a.SampleDesc.Quality == b.SampleDesc.Quality;
}

// The GS address space wraps every 4 MiB. Include the low pages when
// estimating coverage of a surface that straddles the end of local memory.
struct PageHistory
{
    static constexpr unsigned Count = 512;
    uint64_t stamp[Count]{};
    void Write(unsigned start, unsigned pages, uint64_t picture)
    {
        for (unsigned i = 0; i < pages && i < Count; ++i)
            stamp[(start + i) % Count] = picture;
    }
    bool MostlyReplaced(unsigned start, unsigned pages, uint64_t lastUse) const
    {
        if (pages > Count)
            pages = Count;
        unsigned newer = 0;
        for (unsigned i = 0; i < pages; ++i)
            newer += stamp[(start + i) % Count] > lastUse;
        return pages && newer * 2 >= pages;
    }
};
}
