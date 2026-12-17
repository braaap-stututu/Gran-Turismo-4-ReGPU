#pragma once
// GT4's own model files made from a mod's glTF models (docs/MODS.md, docs/formats in the source notes):
// car/lod/<model> and car/menu/<model> ("CAR4": a body "MDLS", wheels, tyres, driver), wheel/lod|menu/<label> ("MDLS")
// and the menus' pictures ("Tex1"). A car file starts as another car's: its wheel mounts, brakes, shadows, tyres and
// driver stay, the body is the mod's.

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "hal/mod_mesh.h"

namespace mods
{
struct Lamp
{
    float at[3] = {};
    float scale = 1;
};

struct MaterialSettings // of the materials whose names have this in them; what is not set stays
{
    std::string name;
    std::optional<std::array<float, 3>> ambient, diffuse, specular, emission; // ambient and diffuse: times the colour
    std::optional<float> shininess, reflection;                               // reflection: 0 none, to 1
};

struct BodyOptions
{
    bool menu = false;
    float lift = 0;                               // metres from the road to the model's own zero (the ride height)
    struct Paint
    {
        std::array<uint8_t, 3> rgb{};
        bool metallic = false;
    };
    std::vector<Paint> paints;                    // none: the glTF's own paint colour
    std::vector<MaterialSettings> materials;
    std::vector<Lamp> head, tail, brake;          // in the mod's frame (z forward)
    size_t most = 0x96000;                        // the biggest the file may be (gt4_car_room)
    bool roomy = false;                           // more RAM than the PS2's: the model keeps its triangles
};
// donor: a car's unpacked car/lod or car/menu file. paints: the Pat0 for car/lod/<model>.pat (in the menu file itself
// the paints are inside). Empty, with why in error, when it can't be made.
Bytes MakeCar(const Bytes& donor, const Model& model, const BodyOptions& options, Bytes& paints, std::string& error);

// a rim: unit radius, its axle along X, the outer face at +X. donor: a wheel file of the same kind
Bytes MakeWheel(const Bytes& donor, const Model& model, std::string& error);
// The name a wheel file says it has (8 letters; the game compares it with the one the car should have): another one
void NameWheel(Bytes& wheel, const std::string& name);
// A car file with another rim inside (a wheel/lod or wheel/menu file); empty when the car file isn't as expected
Bytes WithWheel(const Bytes& car, const Bytes& wheel);

// a menu picture as piece/.../<label>.img: 16 or 256 colours
Bytes MakePicture(const Image& image, uint32_t w, uint32_t h, uint32_t colours);
}
