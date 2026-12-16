// Screen-space lighting (src/host/sslight.cpp): a path-traced look without tracing rays. GT4 bakes most
// of its lighting into the scenery and gives the cars a flat drop shadow: nothing darkens where two
// surfaces meet. After the race world's last opaque draw (before the HUD, the glare and the picture's
// composite) this pass reads the world's Z buffer, rebuilds each pixel's position from the race
// camera's projection, and darkens the target where the surroundings hide the sky:
//  - ambient occlusion (GTAO: Jimenez et al., "Practical Real-Time Strategies for Accurate Indirect
//    Occlusion", 2016): the soft dark where a car meets the road, in wheel arches, at the foot of
//    barriers, walls and trees. Occluded light loses more red than blue (what is left is sky light).
//  - contact shadows: short shadows traced through the Z buffer towards the sun (gt4.ini
//    ss_shadows; needs the sun's direction: SsLightSun).
//
// gt4.ini ss_lighting (on/off), ss_lighting_strength (0..2), ss_lighting_radius (world units, GT4's
// metres). GT4_SSLIGHT=0/1 overrides ss_lighting.
#pragma once
#include <cstdint>

#include <d3d12.h>

// The race camera of a view (game thread, from the projection hooks): NDC x = fx * X / w + ox,
// NDC y = fy * Y / w + oy, w the distance along the view (the GS Z buffer holds K / w). view: the
// triple screen or VR eye (0..2), -1 the ordinary race view.
// yaw: a triple side screen's turn (its frame is the view's turned by it: the sun is turned with it)
void SsLightCamera(int view, float fx, float ox, float fy, float oy, float yaw = 0.0f);
// The sun's direction in the view's frame (x right, y up, z ahead), if the race has one (gt4_sun_view)
bool SsLightSunGet(int view, float out[3]);
// From the race's projection matrix (row vectors, PS2: w = -z): fx p[0], ox -p[8], fy p[5], oy -p[9]
void SsLightCameraFromMatrix(int view, const float* p);

struct SsLightFrame
{
    int view = -1;          // the picture's view (g_drawView)
    float depthK = 0.1f;    // w = depthK / depth (the D32 value): the frame's (SsLightDepthK)
    UINT gsW = 640, gsH = 448; // the world's picture in GS pixels (from 0,0)
    float sx = 1, sy = 1;     // target pixels a GS pixel
};

bool SsLightOn();
// The view's camera (fx, ox, fy, oy) if known and current (a race picture)
bool SsLightCameraGet(int view, float out[4]);
// Whether the view's camera is known and current (a race picture)
bool SsLightCameraFor(int view);
// GT4 draws the ground (the road, verges, run-off) depth-tested but without writing depth: the world's
// Z buffer has nothing there. The pass works from a copy of it (this, a DSV of it in DEPTH_WRITE) into
// which the renderer draws those primitives' depths again; GT4's own buffer is left as it drew it.
D3D12_CPU_DESCRIPTOR_HANDLE SsLightDepthCopy(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* depth);
// Draws the pass into `target` (an RGBA8 render target, in RENDER_TARGET; its RTV `rtv`) from `depth`
// (R32_TYPELESS, in DEPTH_WRITE; left there). Sets its own descriptor heap, root signature and
// pipeline: the caller sets its own again.
// useCopy: read the copy SsLightDepthCopy made (and the ground drawn into it) in place of `depth`.
// rtTris: triangles in view space (9 floats each: the cars', SsLightRtOn) for ray-traced sun shadows; frameSlot:
// the renderer's frame slot (its upload memory is reused once that slot comes round, after its fence).
void SsLightDraw(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv, ID3D12Resource* depth,
                 const SsLightFrame& f, bool useCopy, const float* rtTris, UINT rtTriCount, UINT frameSlot);
// Ray-traced shadows (gt4.ini rt_shadows; DXR tier 1.1 and shader model 6.5 on the device): the cars' sun
// shadows traced against their triangles (in place of GT4's flattened projection shadows)
bool SsLightRtOn(ID3D12Device* device);
