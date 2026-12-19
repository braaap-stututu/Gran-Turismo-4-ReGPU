// One-frame diagnostic. Replay before GsRecycle so the mesh tickets and
// immutable texture references remain valid. Shadow targets start with the
// pre-draw colour, alpha and depth snapshots. No new GS frame is consumed.
struct CommandReplay
{
    hal::GsFrame commands;
    uint32_t target = 0;
    struct Plane
    {
        ComPtr<ID3D12Resource> buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 bytes = 0;
        void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* resource)
        {
            const auto desc = resource->GetDesc();
            g_r.device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
            D3D12_HEAP_PROPERTIES heap{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = bytes;
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(g_r.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer))))
                return;
            D3D12_TEXTURE_COPY_LOCATION dst{ buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            dst.PlacedFootprint = layout;
            D3D12_TEXTURE_COPY_LOCATION src{ resource, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            src.SubresourceIndex = 0;
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        bool Read(std::vector<uint8_t>& out) const
        {
            if (!buffer)
                return false;
            const auto& fp = layout.Footprint;
            const UINT row = fp.Width * (fp.Format == DXGI_FORMAT_R8_UNORM ? 4 : 1);
            out.resize(size_t(row) * fp.Height);
            D3D12_RANGE read{ 0, SIZE_T(bytes) }, written{ 0, 0 };
            void* ptr;
            if (FAILED(buffer->Map(0, &read, &ptr)))
                return false;
            for (UINT y = 0; y < fp.Height; ++y)
                memcpy(out.data() + size_t(y) * row, static_cast<uint8_t*>(ptr) + size_t(y) * fp.RowPitch, row);
            buffer->Unmap(0, &written);
            return true;
        }
    };
    Plane colour[2], alpha[2];

    void Capture(const hal::GsFrame& frame)
    {
        commands = frame;
        commands.sync = 0;
        commands.presentAt = commands.vblankAt = 0;
        unsigned counts[512]{}, most = 0;
        for (const auto& p : commands.prims)
            if (p.Operation() == hal::GsPrim::Op::Shape)
            {
                const unsigned n = ++counts[p.Destination() / 32];
                if (n > most)
                    most = n, target = p.Destination();
            }
    }
    void Record(ID3D12GraphicsCommandList* list, bool shadow)
    {
        Target* t = ShownTarget(target);
        if (!t || !t->tex || !t->ab || t->writeNum != g_r.number)
            return; // the probe must never compare a real target to itself
        const auto state = t->state, ab = t->abState;
        Transition(list, *t, D3D12_RESOURCE_STATE_COPY_SOURCE);
        AbTransition(list, *t, D3D12_RESOURCE_STATE_COPY_SOURCE);
        colour[shadow].Record(list, t->tex.Get());
        alpha[shadow].Record(list, t->ab.Get());
        Transition(list, *t, state);
        AbTransition(list, *t, ab);
    }
    void Replay()
    {
        g_r.shadowGen++;
        DrawPicture(commands, true, true, commands.displayFb);
        PresenterWaitIdle();
        std::vector<uint8_t> a, b;
        const auto same = [&](const Plane (&planes)[2]) {
            const auto& x = planes[0].layout.Footprint;
            const auto& y = planes[1].layout.Footprint;
            return x.Width == y.Width && x.Height == y.Height && x.Format == y.Format &&
                planes[0].Read(a) && planes[1].Read(b) && a == b;
        };
        const bool rgb = same(colour), ab = same(alpha);
        Log("command replay: %s (%zu commands, %zu shapes, FBP %u, %ux%u, RGBA %d, alpha bytes %d)",
            rgb && ab ? "PASS" : "FAIL", commands.prims.size(), commands.shapes.size(), target,
            colour[0].layout.Footprint.Width, colour[0].layout.Footprint.Height, int(rgb), int(ab));
    }
};
CommandReplay* g_commandReplay = nullptr;

bool CaptureCommands(const hal::GsFrame& f)
{
    static int remaining = getenv("GT4_COMMAND_REPLAY") ? atoi(getenv("GT4_COMMAND_REPLAY")) : 0;
    return remaining > 0 && !f.shapes.empty() && f.view < 0 && !f.sync &&
        MultiviewCount() <= 1 && !GetSettings().frameInterpolation && --remaining == 0;
}
