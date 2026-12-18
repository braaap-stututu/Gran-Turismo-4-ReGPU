// GT7 tone mapping: the window's last pass (see tonemap.h).
//
// The GT7 curve and its ICtCp chroma handling follow Google Filament's port (filament/src/ToneMapper.cpp,
// GT7ToneMapper; Apache License 2.0, Copyright (C) 2021 The Android Open Source Project) of Polyphony
// Digital's sample code, which carries this licence:
//
//   Copyright (c) 2025 Polyphony Digital Inc.
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
//   associated documentation files (the "Software"), to deal in the Software without restriction,
//   including without limitation the rights to use, copy, modify, merge, publish, distribute,
//   sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or
//   substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
//   NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
//   DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
//   OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "tonemap.h"

#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "log.h"
#include "settings.h"

using Microsoft::WRL::ComPtr;

namespace
{
const char kShader[] = R"(
cbuffer C : register(b0)
{
    float exposure;     // SDR white in the scene (GT7 units: 1 = 100 nits)
    float highlights;   // how far the brightest part is pushed up, in multiples of exposure
    float peak;         // the curve's peak (display target, GT7 units)
    float sdrFactor;    // output scale (SDR: 1 / paper white; HDR: 1)
    float ka, kb, kc;   // the shoulder: ka + kb exp(kc x)
    float targetUcs;    // ICtCp I of the target luminance
    float hdr;          // 1: PQ Rec.2020 out; 0: sRGB Rec.709 out
    float vibrance;     // muted colours made richer (0 off, 1 strong); grey and strong colours left as they are
    float wideGamut;    // strong colours spread out towards Display P3 (0: Rec.709 as authored; 1: fully P3)
    float slice;        // TableMain: the blue this slice is for
    float linearEnd;    // where the curve's linear section ends, a part of the peak (GT7: 0.444)
};
Texture2D<float4> pic : register(t0);
Texture3D<float4> table : register(t1);

struct VO { float4 pos : SV_Position; };
VO VSMain(uint id : SV_VertexID)
{
    VO o;
    const float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

static const float kMid = 0.538, kToe = 1.280, kBlend = 0.6, kFadeStart = 0.98, kFadeEnd = 1.16;

float3 SrgbToLinear(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float3 LinearToSrgb(float3 c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055; }

static const float3x3 k709To2020 = { 0.627404, 0.329283, 0.043313, 0.069097, 0.919540, 0.011362, 0.016391, 0.088013, 0.895595 };
// Display P3 (D65) to Rec.2020: Rec.709 values read through it as P3 values land on wider primaries
static const float3x3 kP3To2020 = { 0.753833, 0.198597, 0.047570, 0.045744, 0.941777, 0.012479, -0.001210, 0.017601, 0.983608 };
static const float3x3 k2020To709 = { 1.660491, -0.587641, -0.072850, -0.124550, 1.132900, -0.008349, -0.018151, -0.100579, 1.118730 };

float3 PqOetf(float3 nits) // nits to PQ (0..1)
{
    const float N = 2610.0 / 4096.0 / 4.0, M = 2523.0 / 4096.0 * 128.0, C1 = 3424.0 / 4096.0, C2 = 2413.0 / 4096.0 * 32.0, C3 = 2392.0 / 4096.0 * 32.0;
    const float3 g = pow(max(nits, 0) / 10000.0, N);
    return pow((C1 + C2 * g) / (1 + C3 * g), M);
}
float3 PqEotf(float3 x) // PQ to nits
{
    const float N = 2610.0 / 4096.0 / 4.0, M = 2523.0 / 4096.0 * 128.0, C1 = 3424.0 / 4096.0, C2 = 2413.0 / 4096.0 * 32.0, C3 = 2392.0 / 4096.0 * 32.0;
    const float3 g = pow(saturate(x), 1.0 / M);
    return pow(max(g - C1, 0) / (C2 - C3 * g), 1.0 / N) * 10000.0;
}
float3 ToICtCp(float3 nits2020)
{
    const float3 lms = PqOetf(float3(dot(nits2020, float3(1688, 2146, 262)), dot(nits2020, float3(683, 2951, 462)), dot(nits2020, float3(99, 309, 3688))) / 4096.0);
    return float3(dot(lms, float3(2048, 2048, 0)), dot(lms, float3(6610, -13613, 7003)), dot(lms, float3(17933, -17390, -543))) / 4096.0;
}
float3 FromICtCp(float3 i) // to Rec.2020 nits
{
    const float3 lin = PqEotf(float3(i.x + 0.00860904 * i.y + 0.11103 * i.z, i.x - 0.00860904 * i.y - 0.11103 * i.z, i.x + 0.560031 * i.y - 0.320627 * i.z));
    return max(float3(dot(lin, float3(3.43661, -2.50645, 0.0698454)), dot(lin, float3(-0.79133, 1.9836, -0.192271)), dot(lin, float3(-0.0259499, -0.0989137, 1.12486))), 0);
}

float Curve(float x)
{
    if (x < 0)
        return 0;
    if (x < linearEnd * peak)
    {
        const float w = smoothstep(0, kMid, x);
        return (1 - w) * kMid * pow(x / kMid, kToe) + w * x;
    }
    return ka + kb * exp(x * kc);
}

float4 Mapped(float3 c)
{
    // the scene: linear light, mid grey kept, the brightest part pushed up into highlights
    float3 lin = SrgbToLinear(saturate(c));
    const float y = dot(lin, float3(0.2126, 0.7152, 0.0722));
    // colour: how saturated the pixel is as GT4 drew it (0 grey, 1 a pure primary), on its sRGB values
    const float hi = max(c.r, max(c.g, c.b)), lo = min(c.r, min(c.g, c.b));
    const float sat = hi > 0.0001 ? (hi - lo) / hi : 0;
    // vibrance: chroma about the pixel's own luminance, raised most for muted colours (grey has none to
    // raise; colours already strong are left alone, so nothing goes neon), in linear light
    lin = max(y + (lin - y) * (1 + vibrance * (1 - sat) * (1 - sat) * 1.5), 0);
    // wide gamut: the strong colours (paint, signs, sunsets, kerbs) read as P3, so they reach past
    // Rec.709 on a wide-gamut display; muted colours, skin, tarmac and grey stay as authored
    const float g = wideGamut * smoothstep(0.25, 0.9, sat);
    const float3 lin2020 = lerp(mul(k709To2020, lin), mul(kP3To2020, lin), g);
    const float t = saturate((y - 0.55) / 0.45);
    const float3 scene = lin2020 * exposure * (1 + highlights * t * t);
    // GT7: the curve per channel, and the scene's hue and chroma in ICtCp, blended
    const float3 ucs = ToICtCp(scene * 100);
    const float3 skewed = float3(Curve(scene.r), Curve(scene.g), Curve(scene.b));
    const float3 skewedUcs = ToICtCp(skewed * 100);
    const float chroma = 1 - smoothstep(kFadeStart, kFadeEnd, ucs.x / targetUcs);
    const float3 scaled = FromICtCp(float3(skewedUcs.x, ucs.y * chroma, ucs.z * chroma)) / 100;
    const float3 mapped = sdrFactor * min(lerp(skewed, scaled, kBlend), peak);
    if (hdr > 0.5)
        return float4(PqOetf(mapped * 100), 1);
    return float4(LinearToSrgb(saturate(mul(k2020To709, mapped))), 1);
}
float4 PSMain(VO v) : SV_Target { return Mapped(pic.Load(int3(v.pos.xy, 0)).rgb); }
// The picture has 8 bits a channel: what becomes of each of its 2^24 colours, worked out once (a slice a blue)
float4 TableMain(VO v) : SV_Target { return Mapped(float3(floor(v.pos.xy), slice) / 255.0); }
float4 LookMain(VO v) : SV_Target { return table.Load(int4(int3(pic.Load(int3(v.pos.xy, 0)).rgb * 255.0 + 0.5), 0)); }
)";

struct State
{
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso[2]; // by output format: [0] RGBA8, [1] R10G10B10A2
    ComPtr<ID3D12PipelineState> make[2], look[2]; // the table made, the picture through it
    ComPtr<ID3D12Resource> table;
    ComPtr<ID3D12DescriptorHeap> tableRtv;
    int tableFormat = -1;       // what `table` holds: the output format and constants it was made with
    float tableFor[16] = {};
    unsigned changed = 0;       // pictures since the constants last changed (a setting being moved: no table yet)
    ComPtr<ID3D12DescriptorHeap> heap;   // the picture's SRV, written afresh each time into the next of kRing
    UINT stride = 0, next = 0;            // (a slot a picture still in flight reads is not written over)
    bool failed = false;
};
constexpr UINT kRing = 16;
State g;

bool Init(ID3D12Device* device)
{
    if (g.root || g.failed)
        return !g.failed;
    g.failed = true;
    ComPtr<ID3DBlob> vs, ps, mk, lk, err;
    if (FAILED(D3DCompile(kShader, sizeof kShader - 1, "tonemap", nullptr, nullptr, "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &err)) ||
        FAILED(D3DCompile(kShader, sizeof kShader - 1, "tonemap", nullptr, nullptr, "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &err)) ||
        FAILED(D3DCompile(kShader, sizeof kShader - 1, "tonemap", nullptr, nullptr, "TableMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &mk, &err)) ||
        FAILED(D3DCompile(kShader, sizeof kShader - 1, "tonemap", nullptr, nullptr, "LookMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &lk, &err)))
    {
        Log("tonemap: shader: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0 };
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = { 0, 0, 16 };
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = { 1, &range };
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd{ 2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> sig;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)) ||
        FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&g.root))))
    {
        Log("tonemap: root signature failed");
        return false;
    }
    for (int k = 0; k < 2; k++)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = g.root.Get();
        pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
        pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = FALSE;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = k ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.SampleDesc.Count = 1;
        if (FAILED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g.pso[k]))))
        {
            Log("tonemap: PSO failed");
            return false;
        }
        pd.PS = { mk->GetBufferPointer(), mk->GetBufferSize() };
        device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g.make[k]));
        pd.PS = { lk->GetBufferPointer(), lk->GetBufferSize() };
        device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g.look[k]));
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kRing * 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.heap))))
        return false;
    g.stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g.failed = false;
    Log("tonemap: GT7 tone mapping pass ready");
    return true;
}

// The curve's constants for a peak of `p` (GT7 units), as GT7Curve::initialize (alpha 0.25, linear section l: GT7's 0.444)
void Shoulder(float p, float l, float& ka, float& kb, float& kc)
{
    const float alpha = 0.25f;
    const float k = (l - 1.0f) / (alpha - 1.0f);
    ka = p * l + p * k;
    kb = -p * k * expf(l / k);
    kc = -1.0f / (k * p);
}

// ICtCp I of a neutral grey of `nits` (Rec2020_to_ICtCp's first row: the LMS rows each sum to 4096)
float GreyUcs(float nits)
{
    const float N = 2610.0f / 4096.0f / 4.0f, M = 2523.0f / 4096.0f * 128.0f, C1 = 3424.0f / 4096.0f, C2 = 2413.0f / 4096.0f * 32.0f,
                C3 = 2392.0f / 4096.0f * 32.0f;
    const float gg = powf(nits / 10000.0f, N);
    return powf((C1 + C2 * gg) / (1 + C3 * gg), M); // (L = M = S, and I = (L + M) / 2)
}
} // namespace

// The table for output format k and constants c, when they have been the same for a while: made into this list when it is
// not there yet (256 small draws, once). False: each pixel is worked out, as without it. GT4_TONE_TABLE=0: never, 2: in turn
// each second (tests).
static bool TableReady(ID3D12Device* device, ID3D12GraphicsCommandList* list, int k, const float (&c)[16])
{
    static const int mode = getenv("GT4_TONE_TABLE") ? atoi(getenv("GT4_TONE_TABLE")) : 1;
    if (!mode || (mode == 2 && (GetTickCount64() / 1000 & 1)) || !g.make[k] || !g.look[k])
        return false;
    if (g.tableFormat == k && !memcmp(g.tableFor, c, sizeof c))
        return true;
    static float last[16];
    if (memcmp(last, c, sizeof c))
        memcpy(last, c, sizeof c), g.changed = 0;
    if (++g.changed < 30)
        return false;
    const DXGI_FORMAT format = k ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    const bool fresh = !g.table || g.table->GetDesc().Format != format;
    if (fresh)
    {
        if (g.table) // (the output format does not change while the game runs; pictures in flight may still read it)
            return false;
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        rd.Width = rd.Height = rd.DepthOrArraySize = 256;
        rd.MipLevels = 1;
        rd.Format = format;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const D3D12_DESCRIPTOR_HEAP_DESC hd{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&g.table))) ||
            FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g.tableRtv))))
        {
            g.make[k].Reset(); // (not again)
            return false;
        }
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Transition = { g.table.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET };
    if (!fresh)
        list->ResourceBarrier(1, &b);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = g.tableRtv->GetCPUDescriptorHandleForHeapStart();
    const D3D12_VIEWPORT vp{ 0, 0, 256, 256, 0, 1 };
    const D3D12_RECT rect{ 0, 0, 256, 256 };
    list->SetPipelineState(g.make[k].Get());
    list->SetGraphicsRoot32BitConstants(0, 16, c, 0);
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (UINT z = 0; z < 256; z++)
    {
        D3D12_RENDER_TARGET_VIEW_DESC vd{};
        vd.Format = format;
        vd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
        vd.Texture3D = { 0, z, 1 };
        device->CreateRenderTargetView(g.table.Get(), &vd, rtv); // (read as the target is set)
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const float slice = float(z);
        list->SetGraphicsRoot32BitConstants(0, 1, &slice, 11);
        list->DrawInstanced(3, 1, 0, 0);
    }
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    memcpy(g.tableFor, c, sizeof c), g.tableFormat = k;
    Log("tonemap: the table of its 2^24 colours made");
    return true;
}

bool TonemapDraw(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* picture, D3D12_CPU_DESCRIPTOR_HANDLE dst, UINT w, UINT h,
                 const TonemapTarget& target)
{
    if (!Init(device))
        return false;
    const UINT slot = g.next++ % kRing * 2;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = g.heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = g.heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(slot) * g.stride, gpu.ptr += UINT64(slot) * g.stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(picture, &sd, cpu);
    const Settings& s = GetSettings();
    // GT7 units: 1 = 100 nits. SDR: the 250-nit paper white is the target and becomes 1.0 out.
    const float peak = target.hdr ? std::max(target.peakNits, 300.0f) / 100.0f : 2.5f;
    float c[16] = {};
    // HDR: paper white (hdr_paper_white, nits); SDR: tonemap_exposure
    c[0] = target.hdr && s.hdrPaperWhite > 0 ? s.hdrPaperWhite / 100.0f : s.tonemapExposure;
    c[1] = target.hdr ? s.hdrHighlights : s.tonemapHighlights;
    c[2] = peak;
    // HDR on a display of under 560 nits: GT7's linear section (0.444 x peak) ends below paper white, so the
    // picture's white came out darker (about 205 nits on a 465-nit display) and everything above it squeezed.
    // The linear section is taken up to paper white instead (at most 0.8 of the peak). GT4_HDR_LINEAR=0: GT7's.
    static const bool linear = !getenv("GT4_HDR_LINEAR") || atoi(getenv("GT4_HDR_LINEAR")) != 0;
    c[12] = target.hdr && linear ? std::clamp(c[0] / peak, 0.444f, 0.8f) : 0.444f;
    Shoulder(peak, c[12], c[4], c[5], c[6]);
    // The brightest the picture can be pushed: white at most where the shoulder reaches the peak. The shoulder
    // runs on towards 1.185 x peak and is cut there, so anything pushed past that point came out as one flat,
    // clipped white (on a 450-nit display the top fifth of the picture). GT4_HDR_HL_CAP=0: as before.
    static const bool cap = !getenv("GT4_HDR_HL_CAP") || atoi(getenv("GT4_HDR_HL_CAP")) != 0;
    if (cap && c[0] > 0)
    {
        const float atPeak = logf((peak - c[4]) / c[5]) / c[6];
        c[1] = std::clamp(atPeak / c[0] - 1.0f, 0.0f, c[1]);
    }
    c[3] = target.hdr ? 1.0f : 1.0f / 2.5f;
    c[7] = GreyUcs(peak * 100.0f);
    c[8] = target.hdr ? 1.0f : 0.0f;
    c[9] = s.vibrance;
    c[10] = target.hdr ? s.wideGamut : 0.0f; // (SDR: Rec.709 out, nothing past it to reach)
    ID3D12DescriptorHeap* heaps[] = { g.heap.Get() };
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(g.root.Get());
    const int k = target.format == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 : 0;
    const bool look = TableReady(device, list, k, c);
    cpu.ptr += g.stride;
    D3D12_SHADER_RESOURCE_VIEW_DESC td{};
    td.Format = k ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    td.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    td.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    td.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(look ? g.table.Get() : nullptr, &td, cpu);
    list->SetPipelineState(look ? g.look[k].Get() : g.pso[k].Get());
    list->SetGraphicsRoot32BitConstants(0, 16, c, 0);
    list->SetGraphicsRootDescriptorTable(1, gpu);
    list->OMSetRenderTargets(1, &dst, FALSE, nullptr);
    const D3D12_VIEWPORT vp{ 0, 0, float(w), float(h), 0, 1 };
    const D3D12_RECT rect{ 0, 0, LONG(w), LONG(h) };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    return true;
}
