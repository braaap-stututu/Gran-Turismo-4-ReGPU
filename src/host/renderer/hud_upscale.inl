// The older upscaler: gt4.ini ui_upscale, or GT4_UI_UPSCALE (off, 1080p, 1440p, 2-4) over it
UINT UiUpscale()
{
    static const UINT s = [] {
        uint32_t v = GetSettings().uiUpscale;
        if (const char* e = getenv("GT4_UI_UPSCALE"))
            v = ParseUiUpscale(e);
        v = std::clamp<uint32_t>(v, 1, 4);
        if (v > 1)
            Log("gs renderer: UI art drawn %ux larger (ui_upscale)", v);
        return UINT(v);
    }();
    return s;
}

// Enhancements, Sharp UI: gt4.ini sharp_ui, or GT4_SHARP_HUD=0|1 over it
bool SharpHud()
{
    static const char* const e = getenv("GT4_SHARP_HUD");
    return e ? *e != '0' : GetSettings().sharpHud;
}

// A run drawing 2D art (menus, fonts, the race HUD): a texture decoded from local memory, magnified with the
// bilinear filter, at a fixed Q (UV, or STQ with Q 1: no perspective). 3D textures (Q varies), the colour
// passes' tables (point sampled, or read through the 8-bit index path) and render targets stay as they are.
bool UiArt(const hal::GsPrim& p)
{
    if (p.type < 3 || p.type > 6 || !((p.tex1 >> 5) & 1))
        return false;
    if ((p.prim >> 8) & 1)
        return true;
    for (int n = 0; n < p.count; n++)
        if (p.v[n].q != 1.0f)
            return false;
    return true;
}

// The UI texture tx drawn S times larger, made the first time it is drawn (upscaleps) from its decoded copy
// (baseSrv, as TextureFor made it): kept by tx's content hash like the others, so a glyph cache's every
// snapshot gets its own. 0: none (too large). The draw's UVs and CLAMP stay in GS texels (TexelHi), so
// nothing moves; only the texels are finer.
UINT UpscaledFor(const hal::GsTexture& tx, uint64_t tex0, UINT baseSrv, ID3D12GraphicsCommandList* list, UINT S)
{
    const uint64_t key = (tx.hash ^ (0xC2B2AE3D27D4EB4Full * S)) | 1; // (a key of its own beside the decoded texture's)
    if (const auto it = g_r.textures.find(key); it != g_r.textures.end())
    {
        it->second.lastUse = g_r.number;
        return it->second.srv;
    }
    const UINT w = tx.w * S, h = tx.h * S;
    if (!g_r.psoUpscale || !baseSrv || w > 8192 || h > 8192)
        return 0;
    static const bool tint = getenv("GT4_UI_UPSCALE_TINT") != nullptr;
    Texture& t = g_r.textures[key]; // (an unordered_map: other elements stay where they are, iterators may not)
    t.lastUse = g_r.number; // (now: AllocSrv below, with the heap full, retires every texture no picture in flight reads, and a
                            // new one still at 0 was among them, its resource let go while this went on to use it: 0.8.0's
                            // crashes at a race's end, with the UI upscale on)
    // One of the same size that no picture in flight reads any more is drawn anew instead of a new one: HUD textures that
    // change all the time (Hong Kong's) made a new one at about 2 ms each, several a picture. GT4_UP_REUSE=0: never.
    static const bool reuse = !getenv("GT4_UP_REUSE") || atoi(getenv("GT4_UP_REUSE")) != 0;
    auto old = g_r.textures.end();
    for (auto it = g_r.textures.begin(); reuse && it != g_r.textures.end(); ++it)
        if (it->first != key && it->second.upW == w && it->second.upH == h && it->second.tex && it->second.lastUse + kFrames + 2 < g_r.number &&
            (old == g_r.textures.end() || it->second.lastUse < old->second.lastUse))
            old = it;
    if (old != g_r.textures.end())
    {
        t.tex = std::move(old->second.tex), t.srv = old->second.srv, t.bytes = old->second.bytes;
        g_r.textures.erase(old);
        D3D12_RESOURCE_BARRIER rb{};
        rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        rb.Transition.pResource = t.tex.Get();
        rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        rb.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        rb.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &rb);
    }
    else
    {
        t.tex = PlacedTexture2D(g_rtHeaps, w, h, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
        g_texBytes += uint64_t(w) * h * 4 - t.bytes, t.bytes = w * h * 4;
        if (!t.srv)
            t.srv = AllocSrv();
        MakeSrv(t.tex.Get(), t.srv);
    }
    t.hash = key, t.upW = w, t.upH = h;
    t.lastUse = g_r.number;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_r.upRtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(g_r.upRtvNext++ % kUpRtvs) * g_r.rtvStride;
    g_r.device->CreateRenderTargetView(t.tex.Get(), nullptr, rtv);
    FirstUse(list, t.tex.Get());
    Noted(list, __LINE__)->DiscardResource(t.tex.Get(), nullptr); // (a placed target starts undefined: every texel is drawn)
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{ 0, 0, float(w), float(h), 0, 1 };
    const D3D12_RECT rect{ 0, 0, LONG(w), LONG(h) };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    list->SetPipelineState(g_r.psoUpscale.Get());
    g_bound.Forget();
    list->SetGraphicsRootDescriptorTable(1, SrvGpu(baseSrv));
    float c[kConsts] = {};
    c[8] = float(S), c[9] = tint ? 1.0f : 0.0f; // m0
    c[12] = float(tx.w), c[13] = float(tx.h);   // m1
    SetConsts(list, c, kConsts, 0);
    g_cnt.worked = true, g_cnt.draws++, Noted(list, __LINE__)->DrawInstanced(3, 1, 0, 0);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.tex.Get();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    // a glyph atlas the game drew text from, with a PC font (ui_font): its glyphs over the upscaled ones
    uint64_t fontId = 0;
    if (const std::vector<UiGlyphImage> glyphs = UiFontGlyphs(tex0, tx, S, fontId); !glyphs.empty())
    {
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &b);
        for (const UiGlyphImage& g : glyphs)
        {
            const UINT pitch = (g.w * 4 + 255) & ~255u;
            uint8_t* p;
            const auto [from, off] = RingAlloc(UINT64(pitch) * g.h, p);
            for (uint32_t y = 0; y < g.h; y++)
                memcpy(p + size_t(y) * pitch, &g.rgba[size_t(y) * g.w], g.w * 4);
            D3D12_TEXTURE_COPY_LOCATION dst{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            D3D12_TEXTURE_COPY_LOCATION src{ from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            src.PlacedFootprint.Offset = off;
            src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, g.w, g.h, 1, pitch };
            g_cnt.worked = true, g_cnt.copies++, Noted(list, __LINE__)->CopyTextureRegion(&dst, g.x, g.y, 0, &src, nullptr);
        }
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &b);
    g_hitch.textures++, g_hitch.uploadKb += w * h * 4 / 1024;
    static unsigned told = 0;
    if (told < 8)
        told++, Log("gs renderer: UI texture %ux%u drawn %ux larger (%016llX)", tx.w, tx.h, S, (unsigned long long)tx.hash);
    return t.srv;
}
