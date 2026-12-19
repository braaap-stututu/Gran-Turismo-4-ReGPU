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
    // (GT4_SRV_LIMIT=n, tests: a heap of n slots, so that it fills, and textures are retired, within a few minutes)
    static const UINT limit = getenv("GT4_SRV_LIMIT") ? std::clamp(UINT(atoi(getenv("GT4_SRV_LIMIT"))), 256u, kSrvs) : kSrvs;
    if (g_r.freeSrv.empty() && g_r.nextSrv < limit)
        return g_r.nextSrv++;
    if (g_r.freeSrv.empty())
    {
        std::vector<ComPtr<ID3D12Resource>> dead;
        for (auto it = g_r.textures.begin(); it != g_r.textures.end();)
            if (it->second.lastUse + kFrames < g_r.number)
            {
                if (!it->second.lastUse) // (never drawn with: one just being made, whoever made it still holding it)
                {
                    static int told = 0;
                    if (told < 20)
                        told++, Log("gs renderer: a texture retired before its first use (%llX): a bug", (unsigned long long)it->first);
                }
                g_r.freeSrv.push_back(it->second.srv);
                dead.push_back(std::move(it->second.tex));
                g_texBytes -= it->second.bytes;
                it = g_r.textures.erase(it);
            }
            else
                ++it;
        ReleaseLater(std::move(dead));
        Log("gs renderer: descriptor heap full, %zu textures retired, %zu kept", g_r.freeSrv.size(), g_r.textures.size());
        if (g_r.freeSrv.empty())
            Fatal("gs renderer: out of texture descriptors (%zu textures in use)", g_r.textures.size());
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
