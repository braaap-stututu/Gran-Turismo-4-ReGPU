// Liveries: decals projected onto the cars' bodies (native renderer only).
//
// GT4's car bodies are drawn as native shapes (docs/NATIVE-RENDERER.md): a car's body pieces share one matrix and
// their vertices are in the car's own space (x across, y up, z along; about 4096 to the metre). The renderer finds
// each car's body in a picture and measures its box; a livery made for a body of that size (one car model) goes on
// it. The pixel shader projects the decals from the sides, the top or the ends of the box onto the paint, before
// fog and before GT4's reflection layer goes over it.
//
// One file a car in the livery folder beside gt4pc.exe (name.txt; # starts a comment):
//
//     car Ford Ka '01                      (its name: shown, not used to match)
//     body 1.930 1.527 3.800               (the body's box in metres, as the editor measured it;
//                                           left out: the livery goes on every car without one of its own)
//     for mine                             (mine: on the player's car alone, the default with a body line;
//                                           all: on every car of that model)
//     decal roundel7.png right 0 -0.35 0.5 0 1 mirror
//
//   decal picture side u v size angle opacity [mirror] [glass] [lights] [gloss=G] [metallic=M]
//     side: left, right, top, front or back: where it is projected from.
//     u, v: the picture's middle on that face of the box, each from -1 to 1:
//           sides: u along the car (-1 back .. 1 front), v up (-1 bottom .. 1 top)
//           top:   u across (-1 left .. 1 right), v along (-1 back .. 1 front: the picture's top to the front)
//           ends:  u across (-1 left .. 1 right), v up
//     size: the picture's height in metres (its width as its proportions make it); angle: turned, degrees.
//     Each picture is shown the right way round from outside the car.
//     mirror: on a side, the same decal at the same place on the other side too.
//     glass, lights: on the windows, and on lights and trim (grilles, badges, black plastic), too; only on the
//     paint otherwise.
//     gloss: 1 as glossy as the paint (GT4's reflection over it as over the paint), 0 matte (none).
//     metallic: 0 solid, 0.3 a fine metallic, 0.6 a metallic, 1 heavy flake.
//
//   paint [gloss] [metallic=M]             (the editor's painting: name_left.png, name_right.png, name_top.png,
//                                           name_front.png and name_back.png beside the file, 512 x 512; on lights
//                                           and trim name_lights_left.png and so on, on glass name_glass_left.png;
//                                           how metallic each point is, black solid to white heavy flake, in
//                                           name_left_metal.png ...: metallic=M where there is none)
//
// The pictures (PNG, JPG, BMP; their alpha used) are packed into one 2048 x 2048 atlas. The files are read again
// within a second of being saved. The editor (F4 in a race) writes them. GT4_LIVERY=0: off.
#pragma once
#include <string>
#include <cstddef>
#include <cstdint>
#include <vector>

struct ChasePageRow;

namespace livery
{
constexpr uint32_t kAtlas = 2048;                          // atlas side, pixels
constexpr uint32_t kHeaderBytes = 4096;                    // the decal table before the atlas
constexpr uint32_t kDecalBytes = 80;
constexpr uint32_t kMaxDecals = (kHeaderBytes - 16) / kDecalBytes; // 51
// Paint (the editor's brush, spray can and eraser): for each kind of surface (paint, lights and trim, glass) a picture
// for each face of the body's box, 512 x 512, in the face's own terms as u, v above (not turned to be read from
// outside); up to kPaintSlots liveries have paint. A face's place: slot * 15 + kind * 5 + face
constexpr uint32_t kPaintSide = 512;
constexpr uint32_t kPaintSlots = 4;
constexpr uint32_t kPaintFaces = 15; // (a slot's)
constexpr uint32_t kPaintFaceBytes = kPaintSide * kPaintSide * 4;
constexpr size_t kPaintOffset = kHeaderBytes + kAtlas * kAtlas * 4;
// (and after all of them, how metallic each point of them is: a byte a point, 0 solid, 255 heavy flake)
constexpr uint32_t kMetalFaceBytes = kPaintSide * kPaintSide;
constexpr size_t kMetalOffset = kPaintOffset + size_t(kPaintSlots) * kPaintFaces * kPaintFaceBytes;
constexpr size_t kBytes = kMetalOffset + size_t(kPaintSlots) * kPaintFaces * kMetalFaceBytes;
constexpr float kUnitsPerMetre = 4096.0f;

// The decal table and the atlas as the shader reads them (kBytes): null when there are no decals. tableVersion
// changes with the table (the first kHeaderBytes), atlasVersion with the atlas.
const uint8_t* Blob(uint32_t& tableVersion, uint32_t& atlasVersion);
// bytes of it from `from` on, copied while nothing changes it
void Copy(uint8_t* dst, size_t from, size_t bytes);
// The paint faces changed since the last call: bit slot * 15 + kind * 5 + face (their bytes at kPaintOffset + that *
// kPaintFaceBytes)
uint64_t TakePaintDirty();
// The colour the paint on a livery's front lights gives their light (its lights-and-trim paint on the front, by its
// alpha; the brightest channel 1, mixed with white as thinly as it is painted): false when they are not painted
bool HeadlightTint(int livery, float rgb[3]);
// Any decals to draw, or the editor open
bool On();
// The livery for a body (its size in GT4's units): its number, -1 none. who: 1 the player's car (its livery found by
// the car's name first), 0 another car (liveries for all of a model only), 2 not known which is the player's (by size)
int Match(const float dims[3], int who);

// --- the editor (F4 in a race; it takes the pad's report while open, as the triple screen page does)
bool EditorOpen();
void EditorToggle();
// One pad report while open: the buttons held (report bits, set = pressed); the mouse's place on the picture
// (0..1, or -1 when off it), its buttons (bit 0 left) and wheel notches (Shift: turning)
void EditorInput(uint16_t held, float mouseU, float mouseV, unsigned mouseButtons, int wheel, bool shift);
// The renderer, each picture while the editor is open: the player's car's body (its size), and where the
// last click landed on it (side 0..4 as livery.txt's order left, right, top, front, back; u, v on that face)
void EditorTarget(const float dims[3], bool race); // (race: the player's car found by its place)
void EditorPicked(int side, float u, float v);
// Where the last click was (0..1 on the picture), once: false when there is none to look for
bool EditorTakeClick(float& u, float& v);
int EditorRows(ChasePageRow* rows, int max, int& selected, uint32_t& version);
// The kinds of a body's shapes the mouse may pick (bit 0 paint, 1 lights and trim, 2 glass): a paint tool's surface,
// or for the decals the paint and trim, and glass where the decal goes on glass
unsigned EditorPickClasses();

// The player's car's name (the game's, while a race runs: discord.cpp's hook)
void SetPlayerCar(const char* name);
std::string PlayerCar();
// The riding car's name (the game's, as each menu page starts: telemetry.c): the player's car on the menus' screens
void SetRidingCar(const char* name);
bool WantsCarName();
// The game's menu page as it changes (events.cpp)
void NotePage(const char* page);
// Where the race's cars are in GT4's world (metres, y up: src/game/runtime/telemetry.c), each step of a race or a replay,
// and which is the player's. The last of them, newest first (a picture is some steps old by the time it is drawn); none
// outside a race: they stay while it is paused, and go when a menu page opens
constexpr int kMaxCars = 32;
constexpr size_t kPlaces = 20;
struct Places { float at[kMaxCars][3]; int count = 0, player = 0; };
void SetPlaces(const float (*at)[3], int count, int player);
void ForgetPlaces();
void RacePlaces(std::vector<Places>& out);
}
