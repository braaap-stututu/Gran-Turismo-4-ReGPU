// the copy of a texture's pixels into its new resource, from the ring
struct MipPlan { UINT n = 0; struct { UINT w = 0, h = 0, pitch = 0; UINT64 at = 0; } l[8]; UINT64 bytes = 0; };
void RecordUpload(ID3D12GraphicsCommandList* list, ID3D12Resource* tex, ID3D12Resource* from, UINT64 off, UINT tw, UINT th, UINT pitch, const MipPlan* plan = nullptr)
{
    FirstUse(list, tex);
    for (UINT k = 1; plan && k < plan->n; k++)
    {
        D3D12_TEXTURE_COPY_LOCATION md{ tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, ms{ from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        md.SubresourceIndex = k;
        ms.PlacedFootprint.Offset = off + plan->l[k].at;
        ms.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, plan->l[k].w, plan->l[k].h, 1, plan->l[k].pitch };
        g_cnt.copies++, Noted(list, __LINE__)->CopyTextureRegion(&md, 0, 0, 0, &ms, nullptr);
    }
    D3D12_TEXTURE_COPY_LOCATION dst{ tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
    D3D12_TEXTURE_COPY_LOCATION src{ from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
    src.PlacedFootprint.Offset = off;
    src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, tw, th, 1, pitch };
    g_cnt.worked = true, g_cnt.copies++, Noted(list, __LINE__)->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &b);
}

// A texture for TEX0, decoded from local memory: 32/24/16-bit colour, and 8/4-bit indices through the CLUT.
UINT TextureFor(const hal::GsTexture& tx, ID3D12GraphicsCommandList* list)
{
    // keyed by content: one frame can hold several snapshots of the same TEX0 (glyph caches)
    const uint32_t tw = tx.w, th = tx.h;
    const std::vector<uint32_t>& pixels = tx.pixels;
    const uint64_t hash = tx.hash, key = tx.hash;
    auto it = g_r.textures.find(key);
    if (it != g_r.textures.end() && it->second.hash == hash)
    {
        it->second.lastUse = g_r.number;
        g_texAlphaMin = it->second.alphaMin, g_texMips = it->second.mips, g_texCut = it->second.cutout;
        return it->second.srv;
    }
    const auto texT0 = std::chrono::steady_clock::now();
    struct TexTime { std::chrono::steady_clock::time_point t0; ~TexTime() { g_hitch.texMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); } } texTime{ texT0 };
    Texture& t = g_r.textures[key];
    g_hitch.textures++, g_hitch.uploadKb += tw * th * 4 / 1024;
    t.hash = hash;
    t.lastUse = g_r.number;
    g_texAlphaMin = t.alphaMin = LeastAlpha(tx), g_texMips = t.mips = false, g_texCut = t.cutout = false;
    const auto ms = [](std::chrono::steady_clock::time_point a) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); };
    auto c0 = std::chrono::steady_clock::now();
    t.tex = GsTexture2D(tw, th);
    g_texBytes += uint64_t(tw) * th * 4 - t.bytes, t.bytes = tw * th * 4;
    g_hitch.createMs += ms(c0);
    if (!t.srv)
        t.srv = AllocSrv();
    MakeSrv(t.tex.Get(), t.srv);
    const UINT pitch = (tw * 4 + 255) & ~255u;
    c0 = std::chrono::steady_clock::now();
    uint8_t* p;
    const auto [from, off] = RingAlloc(UINT64(pitch) * th, p);
    g_hitch.bufMs += ms(c0);
    c0 = std::chrono::steady_clock::now();
    for (uint32_t y = 0; y < th; y++)
        memcpy(p + size_t(y) * pitch, &pixels[size_t(y) * tw], tw * 4);
    g_hitch.copyMs += ms(c0);
    RecordUpload(list, t.tex.Get(), from, off, tw, th, pitch);
    return t.srv;
}
