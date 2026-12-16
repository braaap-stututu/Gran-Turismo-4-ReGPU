// Screen-space lighting (see sslight.h).
//
// The ambient occlusion integral follows GTAO (Jimenez, Wu, Pesce, Jarabo, "Practical Real-Time
// Strategies for Accurate Indirect Occlusion", SIGGRAPH 2016), laid out as Intel's XeGTAO (MIT) does
// it: per pixel a few slices through the view direction, each slice's two horizons found by stepping
// through the Z buffer, the visible arc between them integrated against the pixel's normal, and the
// multiple-bounce fit of the paper to give the light back that bounces off what occludes.
#include "hal/game_abi.h"
#include "sslight.h"

#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <mutex>

#include "log.h"
#include "settings.h"
#include "sslight_rt_ps.h"
#include "sslight_rt_vs.h"

using Microsoft::WRL::ComPtr;

namespace
{
const char kShader[] = R"(
cbuffer C : register(b0)
{
    float2 texSize;   // the world's picture in target pixels
    float2 scl;       // target pixels a GS pixel
    float2 gsSize;    // the world's picture in GS pixels
    float fx, ox;     // NDC x = fx X / w + ox
    float fy, oy;     // NDC y = fy Y / w + oy
    float depthK;     // w = depthK / depth
    float radius;     // world units
    float strength;   // 0..2
    float maxPx;      // the longest a slice reaches, GS pixels
    float farW;       // fades out by here (world units)
    float debug;      // GT4_SSLIGHT_DEBUG: 1 the light left, 2 normals, 3 distance
    float shadows;    // contact shadows: how dark (0 off)
    float2 occScl;    // occlusion pixels a GS pixel (at most 2: it is soft, made at less than a high render scale)
    float pad4;
    float3 sun;       // the sun's direction in the view (SsLightSunGet)
    float sunOn;      // 0: no sun (contact shadows go straight up)
};
Texture2D<float> dep : register(t0);
Texture2D<float2> occ : register(t1); // r: ambient occlusion, g: the ray-traced sun shadow (1 lit)

static const float PI = 3.14159265, HALF_PI = 1.57079633;

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float WOf(float d) { return depthK / max(d, 1e-9); }
// view space: x right, y up, z the distance w ahead
float3 ViewPos(float2 tc, float d)
{
    const float2 gs = tc / scl;
    const float2 ndc = float2(gs.x / gsSize.x * 2 - 1, 1 - gs.y / gsSize.y * 2);
    const float w = WOf(d);
    return float3((ndc.x - ox) / fx * w, (ndc.y - oy) / fy * w, w);
}
float3 PosAt(int2 tc)
{
    tc = clamp(tc, int2(0, 0), int2(texSize) - 1);
    return ViewPos(float2(tc) + 0.5, dep.Load(int3(tc, 0)));
}
// a 4x4 pattern (the blur's footprint takes it out again)
float Pattern(uint2 p, uint k)
{
    static const float b[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    return (b[((p.y + k) & 3) * 4 + ((p.x + k * 3) & 3)] + 0.5) / 16.0;
}

float4 AoPS(float4 sv : SV_Position) : SV_Target
{
    const int2 tc = int2(floor(sv.xy * scl / occScl)); // (the target pixel this occlusion pixel stands for)
    const float d = dep.Load(int3(tc, 0));
    if (d <= 0)
        return 1;
    const float3 P = PosAt(tc);
    if (P.z > farW)
        return 1;
    // the normal from the nearer neighbour on each axis (no blending across an edge)
    const float3 l = PosAt(tc - int2(1, 0)), r = PosAt(tc + int2(1, 0)), u = PosAt(tc - int2(0, 1)), b = PosAt(tc + int2(0, 1));
    const float3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
    const float3 dy = abs(b.z - P.z) < abs(P.z - u.z) ? b - P : P - u;
    float3 N = normalize(cross(dx, dy));
    const float3 V = normalize(-P);
    if (dot(N, V) < 0)
        N = -N;
    // the radius on screen, in GS pixels (a target pixel is scl of them: not square at every scale)
    const float rpx = min(radius * abs(fx) * 0.5 * gsSize.x / P.z, maxPx);
    if (rpx < 1)
        return 1;
    const float minStep = 1 / min(scl.x, scl.y);
    const float n0 = Pattern(uint2(sv.xy), 0), n1 = Pattern(uint2(sv.xy), 1); // (in occlusion pixels: the blur's 4x4)
    const int kSlices = 2, kSteps = 6;
    float vis = 0;
    [unroll] for (int s = 0; s < kSlices; s++)
    {
        const float phi = (s + n0) * PI / kSlices;
        const float2 omega = float2(cos(phi), -sin(phi)); // screen (y down)
        const float3 dirV = float3(cos(phi), sin(phi), 0); // view (y up)
        const float3 orthoDir = dirV - dot(dirV, V) * V;
        const float3 axis = normalize(cross(dirV, V));
        const float3 projN = N - axis * dot(N, axis);
        const float projLen = length(projN);
        const float cosN = saturate(dot(projN, V) / max(projLen, 1e-4));
        const float n = (dot(orthoDir, projN) < 0 ? -1 : 1) * acos(cosN);
        const float lo0 = cos(n + HALF_PI), lo1 = cos(n - HALF_PI);
        float h0c = lo0, h1c = lo1;
        [unroll] for (int k = 0; k < kSteps; k++)
        {
            float t = (k + n1) / kSteps;
            t *= t;
            const float2 off = omega * max(t * rpx, (k + 1) * minStep) * scl;
            const float3 d0 = PosAt(tc + int2(round(off))) - P, d1 = PosAt(tc - int2(round(off))) - P;
            const float l0 = length(d0), l1 = length(d1);
            const float c0 = dot(d0, V) / max(l0, 1e-5), c1 = dot(d1, V) / max(l1, 1e-5);
            // what is further than the radius counts less, and nothing past 1.6 radius
            const float w0 = saturate((radius * 1.6 - l0) / (radius * 0.6)), w1 = saturate((radius * 1.6 - l1) / (radius * 0.6));
            h0c = max(h0c, lerp(lo0, c0, w0));
            h1c = max(h1c, lerp(lo1, c1, w1));
        }
        float h0 = -acos(clamp(h1c, -1, 1)), h1 = acos(clamp(h0c, -1, 1));
        h0 = n + clamp(h0 - n, -HALF_PI, HALF_PI);
        h1 = n + clamp(h1 - n, -HALF_PI, HALF_PI);
        const float sinN = sin(n);
        vis += projLen * ((cosN + 2 * h0 * sinN - cos(2 * h0 - n)) + (cosN + 2 * h1 * sinN - cos(2 * h1 - n))) * 0.25;
    }
    vis = saturate(vis / kSlices);
    // contact shadows: a short march up towards the sky through the Z buffer (what overhangs the pixel
    // within 70 cm: under a car's body, a barrier's lip, a kerb's edge)
    if (shadows > 0)
    {
        // towards the sun where it faces it (GT4's own shading darkens what faces away), else up
        const float3 L = sunOn > 0.5 ? sun : float3(0, 1, 0);
        const float facing = sunOn > 0.5 ? saturate(dot(N, L) * 4) : 1;
        const float3 start = P + N * (0.015 * P.z);
        float hit = 0;
        [unroll] for (int k = 1; k <= 8; k++)
        {
            const float3 Q = start + L * (0.6 * (k - 0.5 + n1) / 8);
            const float2 ndc = float2(fx * Q.x / Q.z + ox, fy * Q.y / Q.z + oy);
            const float2 tq = float2((ndc.x + 1) * 0.5 * gsSize.x, (1 - ndc.y) * 0.5 * gsSize.y) * scl;
            if (any(tq < 0) || any(tq >= texSize))
                break;
            const float sd = dep.Load(int3(int2(tq), 0));
            if (sd <= 0)
                continue;
            const float sw = WOf(sd), gap = Q.z - sw;
            // in front of the march point and not by more than a car's height: it is under that
            if (gap > 0.02 * Q.z && gap < 1.5)
                hit = max(hit, 1 - (k - 1) / 8.0 * 0.6);
        }
        vis *= 1 - shadows * hit * facing;
    }
    return float4(lerp(vis, 1, saturate((P.z - farW * 0.6) / (farW * 0.4))), 1, 1, 1);
}

// the 4x4 neighbourhood, weighted by how near in depth, then onto the target (multiplied)
float4 ApplyPS(float4 sv : SV_Position) : SV_Target
{
    const int2 tc = int2(sv.xy);
    const float2 occSize = floor(texSize / scl * occScl);
    const float d = dep.Load(int3(tc, 0));
    if (d <= 0)
        return debug >= 2.5 && debug < 5.5 ? float4(1, 0, 0, 1) : 1;
    if (debug >= 1.5 && debug < 4.5)
    {
        const float3 P = PosAt(tc);
        const float3 l = PosAt(tc - int2(1, 0)), r = PosAt(tc + int2(1, 0)), u = PosAt(tc - int2(0, 1)), b = PosAt(tc + int2(0, 1));
        const float3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
        const float3 dy = abs(b.z - P.z) < abs(P.z - u.z) ? b - P : P - u;
        float3 N = normalize(cross(dx, dy));
        if (dot(N, -P) < 0)
            N = -N;
        if (debug >= 3.5 && debug < 4.5)
            return float4(frac(P.z) < 0.5 ? 1 : 0, frac(P.z / 10) < 0.5 ? 1 : 0, P.z > 20 ? 1 : 0, 1); // stripes: R every metre, G every 10, B past 20
        return debug < 2.5 ? float4(N * 0.5 + 0.5, 1) : float4(frac(P.z / 10).xxx, 1);
    }
    const float wc = WOf(d);
    float2 sum = 0;
    float wsum = 0;
    const int2 oc = int2(floor((float2(tc) + 0.5) / scl * occScl));
    [unroll] for (int y = -1; y <= 2; y++)
        [unroll] for (int x = -1; x <= 2; x++)
        {
            const int2 o = clamp(oc + int2(x, y), int2(0, 0), int2(occSize) - 1);
            const int2 p = clamp(int2(floor((float2(o) + 0.5) * scl / occScl)), int2(0, 0), int2(texSize) - 1);
            const float ws = WOf(dep.Load(int3(p, 0)));
            const float k = saturate(1 - abs(ws - wc) / (wc * 0.03 + 0.05));
            sum += occ.Load(int3(o, 0)) * k, wsum += k;
        }
    const float2 o2 = wsum > 0 ? sum / wsum : 1;
    float a = pow(saturate(o2.x), strength);
    const float sh = saturate(o2.y);
    // light bounced off what occludes (the paper's fit, albedo 0.4)
    const float al = 0.4;
    const float A = 2.0404 * al - 0.3324, B = -4.7951 * al + 0.6417, Cc = 2.7552 * al + 0.6903;
    a = max(a, ((a * A + B) * a + Cc) * a);
    if (debug >= 5.5 && tc.x * 2 >= texSize.x) // split screen: the right half as GT4 drew it
        return 1;
    if (debug >= 4.5 && debug < 5.5) // the occlusion, four times as dark; the sun shadow in blue
        return float4((1 - saturate((1 - a) * 4)).xx, sh, 1);
    // what is left in the hollows, and in a car's shadow, is sky light: red goes first, blue last
    return float4(float3(pow(a, 1.2), a, pow(a, 0.8)) * lerp(float3(0.50, 0.56, 0.68), 1, sh), 1);
}
)";

struct Camera
{
    float fx = 0, ox = 0, fy = 0, oy = 0;
    int64_t at = 0;
    float yaw = 0;
};
std::mutex g_camLock;
Camera g_cam[4]; // views 0..2, [3] the ordinary race view
// The sun (gt4_sun_view): its direction in each view's space (x right, y up, z ahead), and when
std::mutex g_sunLock;
struct Sun { float d[3] = {}; int64_t at = 0; };
Sun g_sun[4];


int64_t NowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct State
{
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> ao, apply, debug; // (debug: GT4_SSLIGHT_DEBUG=1, the light left drawn as it is)
    ComPtr<ID3D12DescriptorHeap> srvHeap, rtvHeap;
    UINT stride = 0, next = 0;
    ComPtr<ID3D12DescriptorHeap> dsvHeap;
    ComPtr<ID3D12Resource> zcopy; // the world's Z buffer with the ground's depths (SsLightDepthCopy)
    UINT64 zcopyW = 0;
    UINT zcopyH = 0;
    ComPtr<ID3D12Resource> occ; // R8G8: the occlusion, the ray-traced sun shadow
    // ray-traced shadows
    int rt = -1; // -1 not asked yet, 0 unavailable, 1 ready
    ComPtr<ID3D12RootSignature> rtRoot;
    ComPtr<ID3D12PipelineState> rtPso;
    ComPtr<ID3D12Resource> blas, tlas, scratch, upload[8];
    UINT64 blasSize = 0, tlasSize = 0, scratchSize = 0, uploadSize[8] = {}, uploadOff = 0;
    UINT lastSlot = ~0u;
    UINT occW = 0, occH = 0;
    std::deque<std::pair<int64_t, ComPtr<ID3D12Resource>>> dead; // grown out of, freed a second later
    bool failed = false;
};
constexpr UINT kRing = 256; // SRV slots, two a draw
State g;

constexpr int kZCopies = 4; // SsLightDepthCopy
bool Init(ID3D12Device* device)
{
    if (g.root || g.failed)
        return !g.failed;
    g.failed = true;
    ComPtr<ID3DBlob> vs, ao, ap, err;
    const auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        if (SUCCEEDED(D3DCompile(kShader, sizeof kShader - 1, "sslight", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err)))
            return true;
        Log("sslight: shader %s: %s", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return false;
    };
    if (!compile("VSMain", "vs_5_0", vs) || !compile("AoPS", "ps_5_0", ao) || !compile("ApplyPS", "ps_5_0", ap))
        return false;
    D3D12_DESCRIPTOR_RANGE range{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0 };
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = { 0, 0, 24 };
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = { 1, &range };
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{ 2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> sig;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
        FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g.root))))
    {
        Log("sslight: root signature failed");
        return false;
    }
    for (int k = 0; k < 3; k++)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = g.root.Get();
        pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
        pd.PS = k ? D3D12_SHADER_BYTECODE{ ap->GetBufferPointer(), ap->GetBufferSize() } : D3D12_SHADER_BYTECODE{ ao->GetBufferPointer(), ao->GetBufferSize() };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = FALSE;
        D3D12_RENDER_TARGET_BLEND_DESC& b = pd.BlendState.RenderTarget[0];
        if (k == 1)
        {
            // the target times the light left: colour only (its alpha is GT4's data)
            b.BlendEnable = TRUE;
            b.SrcBlend = D3D12_BLEND_ZERO, b.DestBlend = D3D12_BLEND_SRC_COLOR, b.BlendOp = D3D12_BLEND_OP_ADD;
            b.SrcBlendAlpha = D3D12_BLEND_ZERO, b.DestBlendAlpha = D3D12_BLEND_ONE, b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
        }
        else if (k == 2)
            b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
        else
            b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = k ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8_UNORM;
        pd.SampleDesc.Count = 1;
        if (FAILED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(k == 2 ? &g.debug : k ? &g.apply : &g.ao))))
        {
            Log("sslight: PSO failed");
            return false;
        }
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kRing, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    D3D12_DESCRIPTOR_HEAP_DESC rh{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    D3D12_DESCRIPTOR_HEAP_DESC dh{ D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kZCopies, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.srvHeap))) || FAILED(device->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&g.rtvHeap))) ||
        FAILED(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&g.dsvHeap))))
        return false;
    g.stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g.failed = false;
    Log("sslight: screen-space lighting ready (strength %.2f, radius %.2f)", GetSettings().ssLightingStrength, GetSettings().ssLightingRadius);
    {
        // ray tracing (inline ray queries, DXR tier 1.1)?
        ComPtr<ID3D12Device5> d5;
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
        D3D12_FEATURE_DATA_SHADER_MODEL sm{ D3D_SHADER_MODEL_6_5 };
        const bool has5 = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d5)));
        const HRESULT h5 = device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5);
        const HRESULT hs = device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm);
        Log("sslight: ray tracing: Device5 %d, tier %d (hr %08lX), shader model %X (hr %08lX)", int(has5), int(o5.RaytracingTier), (unsigned long)h5, unsigned(sm.HighestShaderModel), (unsigned long)hs);
    }
    return true;
}

bool MakeOcc(ID3D12Device* device, UINT w, UINT h)
{
    if (g.occ && g.occW >= w && g.occH >= h)
        return true;
    if (g.occ)
        g.dead.emplace_back(NowNs(), std::move(g.occ));
    w = std::max(w, g.occW), h = std::max(h, g.occH);
    D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8_UNORM, { 1, 1, 1, 1 } };
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&g.occ))))
    {
        Log("sslight: occlusion texture %ux%u failed", w, h);
        return false;
    }
    g.occW = w, g.occH = h;
    device->CreateRenderTargetView(g.occ.Get(), nullptr, g.rtvHeap->GetCPUDescriptorHandleForHeapStart());
    return true;
}

void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from, b.Transition.StateAfter = to;
    list->ResourceBarrier(1, &b);
}

// --- ray-traced shadows ---
ComPtr<ID3D12Resource> RtBuffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_HEAP_PROPERTIES hp{ heap };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size, rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;
    ComPtr<ID3D12Resource> r;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r))))
        return nullptr;
    return r;
}

// a buffer at least `need` bytes (grown by half again; the old one let go a second later: the GPU may still read it)
bool RtGrow(ID3D12Device* device, ComPtr<ID3D12Resource>& b, UINT64& size, UINT64 need, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags)
{
    if (b && size >= need)
        return true;
    if (b)
        g.dead.emplace_back(NowNs(), std::move(b));
    const UINT64 n = std::max<UINT64>(need + need / 2, 65536);
    b = RtBuffer(device, n, heap, state, flags);
    size = b ? n : 0;
    return b != nullptr;
}

bool RtInit(ID3D12Device* device)
{
    if (g.rt >= 0)
        return g.rt == 1;
    g.rt = 0;
    ComPtr<ID3D12Device5> d5;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
    D3D12_FEATURE_DATA_SHADER_MODEL sm{ D3D_SHADER_MODEL_6_5 };
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&d5))) || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5)) ||
        o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1 || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) ||
        sm.HighestShaderModel < D3D_SHADER_MODEL_6_5)
    {
        Log("sslight: ray-traced shadows unavailable (DXR tier %d, shader model %X): GT4's own car shadows", int(o5.RaytracingTier), unsigned(sm.HighestShaderModel));
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0 };
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = { 0, 0, 24 };
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = { 1, &range };
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[2].Descriptor = { 1, 0 };
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{ 3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> sig, err;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
        FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g.rtRoot))))
    {
        Log("sslight: ray tracing root signature failed");
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g.rtRoot.Get();
    pd.VS = { kSsRtVS, sizeof kSsRtVS };
    pd.PS = { kSsRtPS, sizeof kSsRtPS };
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = FALSE;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_GREEN; // (the occlusion's sun shadow)
    pd.SampleMask = UINT_MAX;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8_UNORM;
    pd.SampleDesc.Count = 1;
    if (const HRESULT hr = device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g.rtPso)); FAILED(hr))
    {
        Log("sslight: ray tracing PSO failed (%08lX)", (unsigned long)hr);
        return false;
    }
    g.rt = 1;
    Log("sslight: ray-traced shadows ready (DXR tier %d)", int(o5.RaytracingTier));
    return true;
}

// The picture's scene: the triangles (view space) into a bottom-level structure, one instance of it on top.
// Returns the top level's address, 0 when it could not be built.
D3D12_GPU_VIRTUAL_ADDRESS RtBuild(ID3D12Device* device, ID3D12GraphicsCommandList* list, const float* tris, UINT n, UINT frameSlot)
{
    ComPtr<ID3D12Device5> d5;
    ComPtr<ID3D12GraphicsCommandList4> l4;
    if (!n || FAILED(device->QueryInterface(IID_PPV_ARGS(&d5))) || FAILED(list->QueryInterface(IID_PPV_ARGS(&l4))))
        return 0;
    // upload memory: a buffer a frame slot, its offset back to 0 when a new slot starts (the renderer waits for a
    // slot's fence before reusing it)
    const UINT us = frameSlot % 8;
    if (us != g.lastSlot)
        g.lastSlot = us, g.uploadOff = 0;
    const UINT64 vbytes = UINT64(n) * 36, need = g.uploadOff + ((vbytes + 255) & ~255ull) + 256;
    if (g.upload[us] && g.uploadSize[us] < need)
    {
        // grown mid-slot: what this slot already holds is in use this frame, so the old one is kept a while
        g.dead.emplace_back(NowNs(), std::move(g.upload[us]));
        g.uploadSize[us] = 0, g.uploadOff = 0;
    }
    if (!RtGrow(device, g.upload[us], g.uploadSize[us], std::max(need, UINT64(1) << 20), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE))
        return 0;
    uint8_t* mapped = nullptr;
    const D3D12_RANGE none{ 0, 0 };
    if (FAILED(g.upload[us]->Map(0, &none, reinterpret_cast<void**>(&mapped))))
        return 0;
    const UINT64 vOff = g.uploadOff, iOff = vOff + ((vbytes + 255) & ~255ull);
    memcpy(mapped + vOff, tris, size_t(vbytes));
    const D3D12_GPU_VIRTUAL_ADDRESS ub = g.upload[us]->GetGPUVirtualAddress();
    D3D12_RAYTRACING_GEOMETRY_DESC gd{};
    gd.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    gd.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    gd.Triangles.VertexBuffer = { ub + vOff, 12 };
    gd.Triangles.VertexCount = n * 3;
    gd.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bin{};
    bin.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bin.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    bin.NumDescs = 1, bin.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY, bin.pGeometryDescs = &gd;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tin{};
    tin.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tin.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    tin.NumDescs = 1, tin.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY, tin.InstanceDescs = ub + iOff;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bp{}, tp{};
    d5->GetRaytracingAccelerationStructurePrebuildInfo(&bin, &bp);
    d5->GetRaytracingAccelerationStructurePrebuildInfo(&tin, &tp);
    const D3D12_RESOURCE_STATES as = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
    const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    // (the structures and scratch are rebuilt in place each picture: what read them before is done first)
    D3D12_RESOURCE_BARRIER all{};
    all.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &all);
    if (!RtGrow(device, g.blas, g.blasSize, bp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, as, uav) ||
        !RtGrow(device, g.tlas, g.tlasSize, tp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, as, uav) ||
        !RtGrow(device, g.scratch, g.scratchSize, std::max(bp.ScratchDataSizeInBytes, tp.ScratchDataSizeInBytes), D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, uav))
    {
        g.upload[us]->Unmap(0, nullptr);
        return 0;
    }
    D3D12_RAYTRACING_INSTANCE_DESC inst{};
    inst.Transform[0][0] = inst.Transform[1][1] = inst.Transform[2][2] = 1.0f;
    inst.InstanceMask = 0xFF;
    inst.AccelerationStructure = g.blas->GetGPUVirtualAddress();
    memcpy(mapped + iOff, &inst, sizeof inst);
    const D3D12_RANGE written{ SIZE_T(vOff), SIZE_T(iOff + sizeof inst) };
    g.upload[us]->Unmap(0, &written);
    g.uploadOff = iOff + 256;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd{};
    bd.DestAccelerationStructureData = g.blas->GetGPUVirtualAddress();
    bd.Inputs = bin;
    bd.ScratchAccelerationStructureData = g.scratch->GetGPUVirtualAddress();
    l4->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
    D3D12_RESOURCE_BARRIER ub2{};
    ub2.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ub2.UAV.pResource = g.blas.Get();
    l4->ResourceBarrier(1, &ub2);
    // (the scratch is reused: the bottom level's build finishes first)
    ub2.UAV.pResource = g.scratch.Get();
    l4->ResourceBarrier(1, &ub2);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td{};
    td.DestAccelerationStructureData = g.tlas->GetGPUVirtualAddress();
    td.Inputs = tin;
    td.ScratchAccelerationStructureData = g.scratch->GetGPUVirtualAddress();
    l4->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
    ub2.UAV.pResource = g.tlas.Get();
    l4->ResourceBarrier(1, &ub2);
    return g.tlas->GetGPUVirtualAddress();
}
} // namespace

bool SsLightRtOn(ID3D12Device* device)
{
    static const int env = [] {
        const char* e = getenv("GT4_RT_SHADOWS");
        return e ? atoi(e) : -1;
    }();
    if (!(env >= 0 ? env != 0 : GetSettings().rtShadows) || !SsLightOn())
        return false;
    return Init(device) && RtInit(device);
}

void SsLightCamera(int view, float fx, float ox, float fy, float oy, float yaw)
{
    const int k = view >= 0 && view < 3 ? view : 3;
    if (!(std::fabs(fx) > 1e-4f && std::fabs(fy) > 1e-4f))
        return;
    std::lock_guard<std::mutex> l(g_camLock);
    g_cam[k] = { fx, ox, fy, oy, NowNs(), yaw };
}

bool SsLightSunGet(int view, float out[3])
{
    const int k = view >= 0 && view < 3 ? view : 3;
    float yaw;
    {
        std::lock_guard<std::mutex> l(g_camLock);
        yaw = g_cam[k].yaw;
    }
    std::lock_guard<std::mutex> l(g_sunLock);
    if (!g_sun[k].at || NowNs() - g_sun[k].at >= 500'000'000)
        return false;
    // a triple screen's frame: x' = x cos - z sin, z' = x sin + z cos (MapOf's turn)
    const float c = std::cos(yaw), s = std::sin(yaw), x = g_sun[k].d[0], z = g_sun[k].d[2];
    out[0] = c * x - s * z, out[1] = g_sun[k].d[1], out[2] = s * x + c * z;
    return true;
}


extern "C" void GT4_GAME_ABI gt4_sun_view(int view, const float* m, const float* sun, int on)
{
    static int told = 0;
    float dir[3] = { sun[0], sun[1], sun[2] };
    const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    // the camera's position (p.x r0 + p.y r1 + p.z r2 + r3 = 0, rows orthogonal)
    float cp[3] = {};
    for (int r = 0; r < 3; r++)
    {
        float pa = 0, la = 0;
        for (int k = 0; k < 3; k++)
            pa -= m[12 + k] * m[r * 4 + k], la += m[r * 4 + k] * m[r * 4 + k];
        cp[r] = la > 0 ? pa / la : 0;
    }
    float v[3];
    for (int c = 0; c < 3; c++)
        v[c] = dir[0] * m[c] + dir[1] * m[4 + c] + dir[2] * m[8 + c];
    static unsigned calls = 0;
    if (told < 2 || (told < 30 && ++calls % 900 == 0))
        told++, Log("sslight: sun %s raw %.3f %.3f %.3f (length %.2f), camera at %.1f %.1f %.1f, in the view %.3f %.3f %.3f", on ? "on" : "off", sun[0], sun[1], sun[2], len, cp[0], cp[1],
                    cp[2], v[0], v[1], v[2]);
    if (!on || !(len > 1e-6f))
        return;
    const float vl = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(vl > 1e-6f))
        return;
    const int k = view >= 0 && view < 3 ? view : 3;
    std::lock_guard<std::mutex> l(g_sunLock);
    g_sun[k].d[0] = v[0] / vl, g_sun[k].d[1] = v[1] / vl, g_sun[k].d[2] = -v[2] / vl; // (PS2 view: z behind)
    g_sun[k].at = NowNs();
}

void SsLightCameraFromMatrix(int view, const float* p)
{
    SsLightCamera(view, p[0], -p[8], p[5], -p[9]);
}

bool SsLightOn()
{
    static const int env = [] {
        const char* e = getenv("GT4_SSLIGHT");
        return e ? atoi(e) : -1;
    }();
    return env >= 0 ? env != 0 : GetSettings().ssLighting;
}

bool SsLightCameraGet(int view, float out[4])
{
    const int k = view >= 0 && view < 3 ? view : 3;
    std::lock_guard<std::mutex> l(g_camLock);
    if (!g_cam[k].at || NowNs() - g_cam[k].at >= 250'000'000)
        return false;
    out[0] = g_cam[k].fx, out[1] = g_cam[k].ox, out[2] = g_cam[k].fy, out[3] = g_cam[k].oy;
    return true;
}

bool SsLightCameraFor(int view)
{
    const int k = view >= 0 && view < 3 ? view : 3;
    std::lock_guard<std::mutex> l(g_camLock);
    return g_cam[k].at && NowNs() - g_cam[k].at < 250'000'000;
}

D3D12_CPU_DESCRIPTOR_HANDLE SsLightDepthCopy(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* depth)
{
    if (!Init(device))
        return {};
    const D3D12_RESOURCE_DESC dd = depth->GetDesc();
    // one copy for each size (a race draws its world with two Z buffers, frame by frame in turn: one copy remade
    // whenever the size changed was a new 20 MB texture every picture, and video memory ran full within seconds)
    static struct { ComPtr<ID3D12Resource> tex; UINT64 w = 0; UINT h = 0; int64_t used = 0; } copies[kZCopies];
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    int at = -1, oldest = 0;
    for (int k = 0; k < kZCopies; k++)
    {
        if (copies[k].tex && copies[k].w == dd.Width && copies[k].h == dd.Height)
            at = k;
        if (copies[k].used < copies[oldest].used)
            oldest = k;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = g.dsvHeap->GetCPUDescriptorHandleForHeapStart();
    if (at < 0)
    {
        at = oldest;
        auto& c = copies[at];
        if (c.tex)
            g.dead.emplace_back(NowNs(), std::move(c.tex));
        c.w = 0;
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_CLEAR_VALUE cv{};
        cv.Format = DXGI_FORMAT_D32_FLOAT;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, IID_PPV_ARGS(&c.tex))))
        {
            Log("sslight: Z buffer copy %llux%u failed", (unsigned long long)dd.Width, dd.Height);
            g.zcopy.Reset();
            return {};
        }
        c.w = dd.Width, c.h = dd.Height;
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(c.tex.Get(), &dv, { dsv.ptr + SIZE_T(at) * step });
    }
    copies[at].used = NowNs();
    g.zcopy = copies[at].tex;
    dsv.ptr += SIZE_T(at) * step;
    Barrier(list, depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Barrier(list, g.zcopy.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(g.zcopy.Get(), depth);
    Barrier(list, g.zcopy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    Barrier(list, depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    return dsv;
}

void SsLightDraw(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv, ID3D12Resource* depth,
                 const SsLightFrame& f, bool useCopy, const float* rtTris, UINT rtTriCount, UINT frameSlot)
{
    if (!Init(device))
        return;
    // the cars' triangles into the ray-tracing scene first (sets nothing the passes below rely on)
    const D3D12_GPU_VIRTUAL_ADDRESS tlas = rtTriCount && g.rt == 1 ? RtBuild(device, list, rtTris, rtTriCount, frameSlot) : 0;
    if (useCopy && g.zcopy)
        depth = g.zcopy.Get();
    Camera cam;
    {
        std::lock_guard<std::mutex> l(g_camLock);
        cam = g_cam[f.view >= 0 && f.view < 3 ? f.view : 3];
    }
    const UINT tw = UINT(std::lround(f.gsW * f.sx)), th = UINT(std::lround(f.gsH * f.sy));
    const UINT ox = std::clamp(UINT(f.sx), 1u, 2u), oy = std::clamp(UINT(f.sy), 1u, 2u), ow = f.gsW * ox, oh = f.gsH * oy; // the occlusion's size
    if (!tw || !th || !MakeOcc(device, ow, oh))
        return;
    while (!g.dead.empty() && NowNs() - g.dead.front().first > 1'000'000'000)
        g.dead.pop_front();
    const UINT slot = (g.next++ % (kRing / 2)) * 2;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = g.srvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = g.srvHeap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(slot) * g.stride, gpu.ptr += UINT64(slot) * g.stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(depth, &sd, cpu);
    cpu.ptr += g.stride;
    sd.Format = DXGI_FORMAT_R8G8_UNORM;
    device->CreateShaderResourceView(g.occ.Get(), &sd, cpu);

    const Settings& s = GetSettings();
    float sunDir[3] = {};
    const bool sunOn = SsLightSunGet(f.view, sunDir);
    const float c[24] = { float(tw), float(th), float(f.sx), float(f.sy), float(f.gsW), float(f.gsH), cam.fx, cam.ox, cam.fy, cam.oy, f.depthK,
                          s.ssLightingRadius, s.ssLightingStrength, float(f.gsH) * 0.25f, 400.0f, getenv("GT4_SSLIGHT_DEBUG") ? float(atof(getenv("GT4_SSLIGHT_DEBUG"))) : 0.0f,
                          s.ssShadows ? 0.45f : 0.0f, float(ox), float(oy), 0, sunDir[0], sunDir[1], sunDir[2], sunOn ? 1.0f : 0.0f };
    Barrier(list, depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12DescriptorHeap* heaps[] = { g.srvHeap.Get() };
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(g.root.Get());
    list->SetGraphicsRoot32BitConstants(0, 24, c, 0);
    list->SetGraphicsRootDescriptorTable(1, gpu);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VIEWPORT vp{ 0, 0, float(tw), float(th), 0, 1 };
    const D3D12_RECT rect{ 0, 0, LONG(tw), LONG(th) };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    // the occlusion
    const D3D12_CPU_DESCRIPTOR_HANDLE occRtv = g.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    list->OMSetRenderTargets(1, &occRtv, FALSE, nullptr);
    const D3D12_VIEWPORT ovp{ 0, 0, float(ow), float(oh), 0, 1 };
    const D3D12_RECT orect{ 0, 0, LONG(ow), LONG(oh) };
    list->RSSetViewports(1, &ovp);
    list->RSSetScissorRects(1, &orect);
    list->SetPipelineState(g.ao.Get());
    list->DrawInstanced(3, 1, 0, 0);
    if (tlas)
    {
        // the sun's shadow, traced: into the occlusion's green
        list->SetGraphicsRootSignature(g.rtRoot.Get());
        list->SetGraphicsRoot32BitConstants(0, 24, c, 0);
        list->SetGraphicsRootDescriptorTable(1, gpu); // (the depth's view, first of the pair)
        list->SetGraphicsRootShaderResourceView(2, tlas);
        list->SetPipelineState(g.rtPso.Get());
        list->DrawInstanced(3, 1, 0, 0);
        list->SetGraphicsRootSignature(g.root.Get());
        list->SetGraphicsRoot32BitConstants(0, 24, c, 0);
        list->SetGraphicsRootDescriptorTable(1, gpu);
    }
    Barrier(list, g.occ.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // onto the target
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    static const bool debug = getenv("GT4_SSLIGHT_DEBUG") && atof(getenv("GT4_SSLIGHT_DEBUG")) < 5.5; // (6: split screen, blended)
    list->SetPipelineState(debug ? g.debug.Get() : g.apply.Get());
    list->DrawInstanced(3, 1, 0, 0);
    Barrier(list, g.occ.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Barrier(list, depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    static int told = 0;
    if (told < 2 || (told < 40 && g.next % 600 == 0))
        told++, Log("sslight: view %d: %ux%u GS pixels (x%.2f, x%.2f), K %.4f, camera fx %.3f ox %.3f fy %.3f oy %.3f, sun %s, %u car triangles traced", f.view, f.gsW, f.gsH, f.sx, f.sy,
                    f.depthK, cam.fx, cam.ox, cam.fy, cam.oy, sunOn ? "on" : "off", tlas ? rtTriCount : 0u);
}
