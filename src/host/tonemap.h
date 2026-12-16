// GT7 tone mapping (src/host/tonemap.cpp): the window's last pass. The game and every overlay draw into
// an ordinary 8-bit picture as before; when gt4.ini tonemap or hdr is on, the presenter draws that
// picture into the swap chain through this pass instead of drawing into the swap chain directly.
//
// The picture is SDR, display-referred: GT4 drew its colours for a TV, highlights clipped. The pass makes
// a scene-referred image of it first: linear light, Rec.2020, mid grey where the GT7 curve keeps it
// (tonemap_exposure: SDR white at 2.5, GT7's 250-nit paper white) and the brightest part of the picture
// pushed up into highlights (tonemap_highlights in SDR, hdr_highlights in HDR: how far, in multiples of
// paper white). Then Polyphony Digital's Gran Turismo 7 tone mapper ("Driving Toward Reality: Physically
// Based Tone Mapping and Perceptual Fidelity in Gran Turismo 7", SIGGRAPH 2025; MIT licensed sample
// code, here after Google Filament's port of it) maps that to the display:
//  - SDR (tonemap = true): GT7's SDR target (250-nit paper white), into the 8-bit window. GT7's toe,
//    linear section and shoulder, and its hue-preserving blend in ICtCp (highlights roll off towards
//    white instead of skewing in hue).
//  - HDR (hdr = true, a display in Windows' HDR mode): the display's peak (hdr_peak, 0: as Windows
//    reports it) as the target, into an HDR10 swap chain (Rec.2020, PQ).
#pragma once
#include <cstdint>

#include <d3d12.h>
#include <dxgiformat.h>

struct TonemapTarget
{
    bool hdr = false;      // HDR10 out (PQ, Rec.2020); false: SDR (sRGB, Rec.709)
    float peakNits = 250;  // the display's peak (HDR); SDR: GT7's paper white, 250
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
};

// The picture (RGBA8, `w` x `h`, in PIXEL_SHADER_RESOURCE) into `dst` (a render target of its size).
// False when the pass could not be made (the caller then copies the picture as it is).
bool TonemapDraw(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* picture, D3D12_CPU_DESCRIPTOR_HANDLE dst, UINT w, UINT h,
                 const TonemapTarget& target);
