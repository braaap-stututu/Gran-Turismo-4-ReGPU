// The native shape path (docs/NATIVE-RENDERER.md): GT4's models drawn by the GPU from a cached mesh and
// a block of constants, instead of VU1 programs run on the CPU and their triangles sent one by one.
//
// VU1 thread: TryShape (src/native/shape.cpp) takes a program start it knows, keeps the mesh in a ring of
// GPU memory and hands on a ShapeDraw. GS threads: it becomes one GsPrim of type kPrimShape among the
// frame's primitives, with the GS registers in force. Renderer: one indexed draw (src/host/gs_renderer.cpp).
#pragma once
#include <cstdint>
#include <vector>
#include "hal/vu1_rt.h"

namespace native
{
constexpr int kPrimShape = 7;            // GsPrim::type (7 is no GS primitive); v[0], v[1] its box, shapeIndex GsFrame::shapes' index
constexpr uint32_t kMeshRing = 64u << 20; // bytes of GPU memory for meshes
void RetireMeshes(uint64_t ticket); // render thread, after final use of a frame

struct alignas(16) ShapeDraw
{
    float k[23][4];     // shape_math.inl's constants: 0..6, then the lighting block's 16 (9 but for the routines with eight lights)
    uint64_t ticket = 0; // ordered VU submission, including repeated uses of cached geometry
    uint32_t mesh = 0;   // its vertices, bytes into the ring
    uint32_t index = 0;  // its indices, in 16-bit units into the ring
    uint32_t indices = 0;
    uint8_t pre = 0, light = 0, cull = 0, clips = 0;
    float box[4];       // GS coordinates (XYOFFSET not removed)
    float z = 0, q = 0;  // a point of it: depth and 1 / w
    uint32_t prim = 0;   // PRIM, from its GIF tag
    float mix = 0; // blend factor for the paired sets of vertices
    uint16_t verts = 0;
    uint8_t alphaMin = 0, pad = 0; // no vertex's alpha is under this (0x80 = 1.0)
};
static_assert(sizeof(ShapeDraw) == 432);

constexpr uint32_t kVertexBytes = 40; // position xyz, texture xyz, colour xyzw as VU1 data memory holds them

// VU1 thread. A shape taken: true (nothing of the program is left to run)
bool TryShape(uint8_t* mem, hal::Vu1& vu, uint32_t entry);
// The renderer's word on whether shapes may come at all (screen-space lighting and frame interpolation
// still want triangles)
void Allow(bool on);
bool On();

// Meshes new since the last call: where they go in the ring, with their bytes
struct MeshUpload { uint32_t at, from, bytes; };
void TakeUploads(std::vector<MeshUpload>& list, std::vector<uint8_t>& data);
}
