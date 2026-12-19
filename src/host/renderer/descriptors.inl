// Included inside the renderer after Renderer has been defined.
// Mark an entry before any allocation can trigger eviction, including upgrades
// of an existing texture. All cache insertion goes through this function.
Texture& ReserveTexture(uint64_t key)
{
    Texture& t = g_r.textures[key];
    t.lastUse = g_r.number;
    return t;
}

// Retired textures' resources are released on a thread of their own: thousands of them at once
// took the renderer ~450 ms, which held the game past its VBLANKs.
void ReleaseLater(std::vector<ComPtr<ID3D12Resource>>&& dead)
{
    static std::mutex m;
    static std::condition_variable cv;
    static std::vector<ComPtr<ID3D12Resource>> pile;
    static const bool started = [] {
        std::thread([] {
            for (;;)
            {
                std::vector<ComPtr<ID3D12Resource>> mine;
                {
                    std::unique_lock lock(m);
                    cv.wait(lock, [] { return !pile.empty(); });
                    mine.swap(pile);
                }
                mine.clear();
            }
        }).detach();
        return true;
    }();
    (void)started;
    {
        std::lock_guard lock(m);
        for (auto& r : dead)
            pile.push_back(std::move(r));
    }
    cv.notify_one();
}

// A descriptor slot. When the heap is full, textures no frame in flight can still read are
// retired (their slots were handed out again by a plain wrap before, which overwrote live
// textures' and targets' views: a long-cached CLUT then read some other texture).
UINT AllocSrv()
{
    // Keep a reserve in the same shader-visible heap. Rebinding a replacement heap
    // mid-list would invalidate previously recorded descriptor tables.
    static const UINT limit = getenv("GT4_SRV_LIMIT") ? std::clamp(atoi(getenv("GT4_SRV_LIMIT")), 256, int(kSrvCapacity)) : kSrvCapacity;
    static const UINT budget = std::min(limit, getenv("GT4_SRV_TRIM") ? UINT(std::max(256, atoi(getenv("GT4_SRV_TRIM")))) : kSrvs);
    static uint64_t swept = ~0ull;
    if (g_r.freeSrv.empty() && g_r.nextSrv >= budget && swept != g_r.number)
    {
        swept = g_r.number;
        std::vector<ComPtr<ID3D12Resource>> dead;
        for (auto it = g_r.textures.begin(); it != g_r.textures.end();)
            if (renderer::CanRetire(it->second.srv, it->second.lastUse, g_r.number, kFrames))
            {
                g_r.freeSrv.push_back(it->second.srv);
                dead.push_back(std::move(it->second.tex));
                g_texBytes -= it->second.bytes;
                it = g_r.textures.erase(it);
            }
            else
                ++it;
        ReleaseLater(std::move(dead));
        static unsigned told = 0;
        if (told++ < 20)
            Log("gs renderer: descriptor pressure at %u/%u, %zu textures retired, %zu kept", g_r.nextSrv, limit, g_r.freeSrv.size(), g_r.textures.size());
    }
    if (g_r.freeSrv.empty())
    {
        if (g_r.nextSrv >= limit)
            Fatal("gs renderer: all %u descriptors busy (%zu textures). Reduce texture packs or UI upscale.", limit, g_r.textures.size());
        return g_r.nextSrv++;
    }
    const UINT srv = g_r.freeSrv.back();
    g_r.freeSrv.pop_back();
    return srv;
}

// RTV and DSV slots: those of targets and Z buffers TrimTargets let go are used again (a view
// is read when OMSetRenderTargets is recorded, so a slot is free at once). The heaps used to be
// filled once over: at a high render scale with no trimming, a long session would run off the end.
UINT AllocRtv()
{
    if (!g_r.freeRtv.empty())
    {
        const UINT i = g_r.freeRtv.back();
        g_r.freeRtv.pop_back();
        return i;
    }
    if (g_r.nextRtv >= kRtvs)
        Fatal("gs renderer: out of render target views (%zu targets)", g_r.targets.size());
    return g_r.nextRtv++;
}
UINT AllocDsv()
{
    if (!g_r.freeDsv.empty())
    {
        const UINT i = g_r.freeDsv.back();
        g_r.freeDsv.pop_back();
        return i;
    }
    if (g_r.nextDsv >= kDsvs)
        Fatal("gs renderer: out of depth stencil views (%zu Z buffers)", g_r.depths.size());
    return g_r.nextDsv++;
}
