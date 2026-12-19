// ---- native shapes (src/native) ----
// PsoFor's key bits: a shape, and its culling (0 none, 1 back faces, 2 front faces)
constexpr uint32_t kNativeBit = 1u << 24;
inline uint32_t NativeKey(uint32_t cull) { return kNativeBit | cull << 25; }
ComPtr<ID3D12Resource> g_meshRing;
uint8_t* g_meshMirror = nullptr; // the same bytes for the CPU (the cars' triangles for the ray-traced shadows)

// The meshes the VU1 thread has put in its ring since the last picture, into the GPU's copy of it
void UploadMeshes(ID3D12GraphicsCommandList* list)
{
    static std::vector<native::MeshUpload> ups;
    static std::vector<uint8_t> data;
    constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDEX_BUFFER;
    static D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    if (!g_meshRing)
    {
        static bool unavailable = getenv("GT4_TEST_NO_MESH") != nullptr;
        if (unavailable)
            return;
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = native::kMeshRing;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_meshRing))))
        {
            unavailable = true;
            Log("native: GPU mesh allocation failed, using VU1 for geometry");
            return;
        }
        state = D3D12_RESOURCE_STATE_COMMON;
    }
    native::TakeUploads(ups, data);
    const auto to = [&](D3D12_RESOURCE_STATES s) {
        if (state == s)
            return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { g_meshRing.Get(), 0, state, s };
        NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &b);
        state = s;
    };
    if (!ups.empty())
    {
        uint8_t* at;
        const auto [from, off] = RingAlloc(data.size(), at);
        memcpy(at, data.data(), data.size());
        if (!g_meshMirror)
            g_meshMirror = static_cast<uint8_t*>(VirtualAlloc(nullptr, native::kMeshRing, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        for (const native::MeshUpload& u : ups)
            if (g_meshMirror)
                memcpy(g_meshMirror + u.at, data.data() + u.from, u.bytes);
        to(D3D12_RESOURCE_STATE_COPY_DEST);
        for (const native::MeshUpload& u : ups)
            g_cnt.worked = true, Noted(list, __LINE__)->CopyBufferRegion(g_meshRing.Get(), u.at, from, off + u.from, u.bytes);
    }
    to(kRead);
}

// The frame's shape constants copied to the GPU's own memory first (recorded here, run once the picture's draws
// have filled `from` in): every small draw reads its 256 bytes before it can start, and over PCIe that showed
D3D12_GPU_VIRTUAL_ADDRESS ShapeConstants(ID3D12GraphicsCommandList* list, ID3D12Resource* from, UINT64 off, UINT64 bytes, int which = 0)
{
    static const bool direct = getenv("GT4_NATIVE_CB") && atoi(getenv("GT4_NATIVE_CB")) == 0; // (tests)
    static struct { ComPtr<ID3D12Resource> buf; UINT64 size = 0; } own[2][kFrames]; // (which 1: the merged shapes' indices)
    auto& o = own[which][g_r.frame];
    if (direct)
        return from->GetGPUVirtualAddress() + off;
    if (o.size < bytes)
    {
        if (o.buf)
            g_r.uploads[g_r.frame].push_back(o.buf);
        o.size = std::max<UINT64>(bytes * 2, 1u << 20);
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = o.size;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        o.buf.Reset();
        if (FAILED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&o.buf))))
        {
            o.size = 0;
            return from->GetGPUVirtualAddress() + off;
        }
    }
    // (a buffer: COMMON at the start of every command list, promoted to COPY_DEST by the copy)
    Noted(list, __LINE__)->CopyBufferRegion(o.buf.Get(), 0, from, off, bytes);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = { o.buf.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, which ? D3D12_RESOURCE_STATE_INDEX_BUFFER : D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE };
    g_cnt.worked = true, NoteBarrier(), Noted(list, __LINE__)->ResourceBarrier(1, &b);
    return o.buf->GetGPUVirtualAddress();
}

constexpr size_t kShapeBytes = 512; // a shape's constants in the picture's upload memory (a constant buffer starts at a multiple of 256)
// A shape's constants for the vertex shader (vsn), into the picture's upload memory: PrimVertices' arithmetic on
// the matrix instead of on each vertex
void BakeShape(const hal::GsFrame& f, const hal::GsPrim& p, const native::ShapeDraw& s, const VertexRun& r, float* out)
{
    const bool textured = r.textured;
    const float dy = (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
    const float ox = float(int32_t(p.xyoffset & 0xFFFF)) / 16.0f, oy = float(int32_t((p.xyoffset >> 32) & 0xFFFF)) / 16.0f;
    // (the GS's vertices are cut to 1/16 of a pixel: half of that off, as they are on average)
    const float sx = 2.0f / float(kTargetW), sy = 2.0f / float(kTargetH), cut = 1.0f / 32.0f, iz = 1.0f / r.zmax;
    const float xx = s.k[4][0] * sx, xw = (s.k[5][0] - ox + 0.5f - cut) * sx - 1.0f;
    const float yy = -s.k[4][1] * sy, yw = 1.0f - (s.k[5][1] - oy + 0.5f - cut + dy) * sy;
    const float zz = s.k[4][2] * iz, zw = s.k[5][2] * iz;
    alignas(16) float k[23][4];
    for (int i = 0; i < 4; i++)
    {
        const float* m = s.k[i];
        k[i][0] = m[0] * xx + m[3] * xw, k[i][1] = m[1] * yy + m[3] * yw, k[i][2] = m[2] * zz + m[3] * zw, k[i][3] = m[3];
        k[6][i] = m[2];
    }
    const float tw = float(1u << ((p.tex0 >> 26) & 0xF)), th = float(1u << ((p.tex0 >> 30) & 0xF));
    k[4][0] = s.k[4][3], k[4][1] = s.k[5][3], k[4][2] = s.k[6][3], k[4][3] = s.k[6][0];
    k[5][0] = r.fbW > 0 ? tw / r.fbW : 1.0f, k[5][1] = r.fbW > 0 ? th / r.fbH : 1.0f, memcpy(&k[5][2], &s.mesh, 4);
    const uint32_t flags = s.pre | uint32_t(s.light) << 8 | uint32_t(s.clips) << 16 | ((p.prim >> 5) & 1) << 17 | uint32_t(s.verts & 127) << 18 | uint32_t(textured) << 25;
    memcpy(&k[5][3], &flags, 4);
    const size_t lights = s.light >= 11 ? 16 : 9; // (the routines with eight lights)
    memcpy(k[7], s.k[7], lights * 16);
    static_assert(sizeof k <= kShapeBytes);
    memcpy(out, k, (7 + lights) * 16);
}
