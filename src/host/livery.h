// Liveries: decals projected onto the cars' bodies (native renderer only).
//
// GT4's car bodies are drawn as native shapes (docs/NATIVE-RENDERER.md): a car's body pieces share one matrix and
// their vertices are in the car's own space (x across, y up, z along). The renderer finds each car's body in a
// picture, gives its pieces the body's box (BakeShape), and the pixel shader projects the decals from the sides,
// the top or the ends of that box onto the paint, before fog and before GT4's reflection layer goes over it.
//
// livery/livery.txt beside gt4pc.exe, one decal a line (# starts a comment):
//
//     picture.png  side  u0 u1  v0 v1  [mirror] [opacity]
//
//   side: left, right, top, front or back: where it is projected from.
//   u, v: the decal's rectangle on that face of the body's box, each from -1 to 1:
//         sides: u along the car (-1 back .. 1 front), v up (-1 bottom .. 1 top)
//         top:   u across (-1 left .. 1 right), v along (-1 back .. 1 front: the picture's top to the front)
//         ends:  u across (-1 left .. 1 right), v up
//   Each picture is shown the right way round from outside the car (on the right side and on the back its
//   left edge is at u1).
//   mirror: on a side, the same decal at the same place on the other side too.
//   opacity: 0..1, 1 if left out.
//
// The pictures (PNG, JPG, BMP; their alpha used) are packed into one 2048 x 2048 atlas. livery.txt is read again
// within a second of being saved, so a livery can be edited with the game running.
//
// For now every car in the race gets the livery (GT4_LIVERY_CAR=n: only the n-th body drawn in a picture), and a
// decal is lit by the paint's own brightness under it. GT4_LIVERY=0: off.
#pragma once
#include <cstddef>
#include <cstdint>

namespace livery
{
constexpr uint32_t kAtlas = 2048;                          // atlas side, pixels
constexpr uint32_t kHeaderBytes = 4096;                    // the decal table before the atlas
constexpr uint32_t kMaxDecals = (kHeaderBytes - 16) / 64;  // 63
constexpr uint32_t kBytes = kHeaderBytes + kAtlas * kAtlas * 4;

// The decal table and the atlas, as the shader reads them (kBytes), once loaded; null when there are no decals.
// `version` changes when they do (loaded again).
const uint8_t* Blob(uint32_t& version);
// Any decals to draw
bool On();
}
