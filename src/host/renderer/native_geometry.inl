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
        rd.Width = native::kMeshRing + livery::kBytes + dash::kBytes; // (the decals' table and atlas after the meshes: livery.h; then the cockpit dashboard's)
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
    // the livery's decals: the table when it changed, the atlas when its pictures did
    static uint32_t liveryTable = 0, liveryAtlas = 0;
    uint32_t tv = 0, av = 0;
    if (livery::Blob(tv, av))
        for (const bool atlas : { false, true })
        {
            uint32_t& seen = atlas ? liveryAtlas : liveryTable;
            if ((atlas ? av : tv) == seen)
                continue;
            seen = atlas ? av : tv;
            const size_t start = atlas ? livery::kHeaderBytes : 0, bytes = atlas ? livery::kBytes - livery::kHeaderBytes : livery::kHeaderBytes;
            uint8_t* at;
            const auto [from, off] = RingAlloc(bytes, at);
            livery::Copy(at, start, bytes);
            to(D3D12_RESOURCE_STATE_COPY_DEST);
            g_cnt.worked = true, Noted(list, __LINE__)->CopyBufferRegion(g_meshRing.Get(), native::kMeshRing + start, from, off, bytes);
        }
    // the cockpit dashboard's meshes
    static uint32_t dashMade = 0;
    static std::vector<uint8_t> dashMeshes;
    if (dash::Meshes(dashMeshes, dashMade))
    {
        uint8_t* at;
        const auto [from, off] = RingAlloc(dashMeshes.size(), at);
        memcpy(at, dashMeshes.data(), dashMeshes.size());
        to(D3D12_RESOURCE_STATE_COPY_DEST);
        g_cnt.worked = true, Noted(list, __LINE__)->CopyBufferRegion(g_meshRing.Get(), native::kMeshRing + livery::kBytes, from, off, dashMeshes.size());
    }
    // the paint faces painted on since the last picture (1 MB each)
    for (uint64_t dirty = livery::TakePaintDirty(); dirty; dirty &= dirty - 1)
    {
        const size_t face = size_t(std::countr_zero(dirty));
        // (its colours, and how metallic it is)
        for (const auto& [start, bytes] : { std::pair{ livery::kPaintOffset + face * livery::kPaintFaceBytes, size_t(livery::kPaintFaceBytes) },
                                            std::pair{ livery::kMetalOffset + face * livery::kMetalFaceBytes, size_t(livery::kMetalFaceBytes) } })
        {
            uint8_t* at;
            const auto [from, off] = RingAlloc(bytes, at);
            livery::Copy(at, start, bytes);
            to(D3D12_RESOURCE_STATE_COPY_DEST);
            g_cnt.worked = true, Noted(list, __LINE__)->CopyBufferRegion(g_meshRing.Get(), native::kMeshRing + start, from, off, bytes);
        }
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
#include "livery.inl"

// Keep the VU transform separate from the viewport. The GS receives
// truncated screen coordinates and integer depth after perspective division.
void BakeShape(const hal::GsFrame& f, const hal::GsPrim& p, const native::ShapeDraw& s, const VertexRun& r, float* out)
{
    const bool textured = r.textured;
    const float dy = (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
    const float ox = float(int32_t(p.xyoffset & 0xFFFF)) / 16.0f, oy = float(int32_t((p.xyoffset >> 32) & 0xFFFF)) / 16.0f;
    alignas(16) float k[30][4]{};
    memcpy(k, s.k, sizeof s.k);
    k[23][0] = s.k[4][0], k[23][1] = s.k[4][1], k[23][2] = s.k[4][2], k[23][3] = 1.0f / r.zmax;
    k[24][0] = s.k[5][0], k[24][1] = s.k[5][1], k[24][2] = s.k[5][2], k[24][3] = r.zNear;
    k[25][0] = 0.5f - ox, k[25][1] = 0.5f - oy + dy;
    k[25][2] = 2.0f / float(kTargetW), k[25][3] = -2.0f / float(kTargetH);
    const float tw = float(1u << ((p.tex0 >> 26) & 0xF)), th = float(1u << ((p.tex0 >> 30) & 0xF));
    k[4][0] = s.k[4][3], k[4][1] = s.k[5][3], k[4][2] = s.k[6][3], k[4][3] = s.mix;
    k[5][0] = r.fbW > 0 ? tw / r.fbW : 1.0f, k[5][1] = r.fbW > 0 ? th / r.fbH : 1.0f, memcpy(&k[5][2], &s.mesh, 4);
    const uint32_t index = p.shapeIndex;
    const int32_t body = index < g_liveryBody.size() ? g_liveryBody[index] : -1;
    const bool inside = index < g_insideSkip.size() && g_insideSkip[index] >= 2;
    const uint32_t flags = s.pre | uint32_t(s.light) << 8 | uint32_t(s.clips) << 16 | ((p.prim >> 5) & 1) << 17 | uint32_t(s.verts & 127) << 18 | uint32_t(textured) << 25 |
                           uint32_t(body >= 0) << 26 | uint32_t(body >= 0 ? g_liveryClass[index] & 7 : 0) << 27 | uint32_t(inside) << 30;
    memcpy(&k[5][3], &flags, 4);
    static_assert(sizeof k <= kShapeBytes);
    // the player's headlights' glow in the colour painted on them: the tint's scale, limit and offset (rows 7-9) times it
    if (s.light == 7 && !g_beamShapes.empty())
        if (const auto it = g_beamShapes.find(index); it != g_beamShapes.end())
            for (int r = 7; r <= 9; r++)
                for (int c = 0; c < 3; c++)
                    k[r][c] *= it->second[size_t(c)];
    if (body >= 0) // (the livery: the body's box in rows 26 and 27, after the viewport)
    {
        memcpy(k[26], &g_liveryBoxes[size_t(body) * 8], 32);
        if (index < g_liveryPaint.size() && g_liveryPaint[index] > 0)
            k[26][3] = std::floor(k[26][3] + 0.001f) + g_liveryPaint[index];
        // where the eye is: the point whose VU x, y and w are all 0 (so its clip ones too), in metres from the box's middle
        const float* box = k[26];
        double a[3], b[3], d[3], eye[3];
        for (int i = 0; i < 3; i++)
            a[i] = k[i][0], b[i] = k[i][1], d[i] = k[i][3];
        const auto cross = [](const double* u, const double* v, double* o) { o[0] = u[1] * v[2] - u[2] * v[1], o[1] = u[2] * v[0] - u[0] * v[2], o[2] = u[0] * v[1] - u[1] * v[0]; };
        double bd[3], da[3], ab[3];
        cross(b, d, bd), cross(d, a, da), cross(a, b, ab);
        const double det = a[0] * bd[0] + a[1] * bd[1] + a[2] * bd[2];
        for (int i = 0; i < 3; i++)
            eye[i] = det != 0 ? -(k[3][0] * bd[i] + k[3][1] * da[i] + k[3][3] * ab[i]) / det : 0, k[28][i] = float((eye[i] - box[i]) * k[27][3]);
        const bool normals = (s.light >= 1 && s.light <= 4) || (s.light >= 11 && s.light <= 13);
        const float l[3] = { k[7][0], k[8][0], k[9][0] }, len = normals ? std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]) : 0.0f;
        k[28][3] = normals, k[29][3] = len > 1e-3f;
        for (int i = 0; i < 3; i++)
            k[29][i] = len > 1e-3f ? l[i] / len : 0.0f;
        memcpy(out, k, sizeof k);
    }
    else if (inside) // (the cabin: its points and the eye in metres, how light it is)
    {
        const float unit = s.pre >= 1 && s.pre <= 3 ? 1.0f / g_insideUnit : 1.0f;
        for (int i = 0; i < 4; i++)
            k[26][i] = i == 3 ? g_insideLight : 0.0f, k[27][i] = unit, k[28][i] = i == 3 ? float((s.light >= 1 && s.light <= 4) || (s.light >= 11 && s.light <= 13)) : i == 1 || g_insideSkip[index] == 2 ? g_insideEye[i] : -g_insideEye[i], k[29][i] = i == 3 && ((p.prim >> 6) & 1) ? 1.0f : 0.0f;
        k[29][0] = g_insideSkip[index] == 2 ? 1.0f : -1.0f; // (which way is ahead: -z, or turned)
        memcpy(out, k, sizeof k);
    }
    else
        memcpy(out, k, 26 * 16);
}
