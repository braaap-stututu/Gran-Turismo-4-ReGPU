#pragma once
// What mod cars are made from (docs/MODS.md): binary glTF models and pictures, read into plain arrays, and the two
// things GT4's formats need done to them: fewer triangles, and pictures with a palette.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mods
{
using Bytes = std::vector<uint8_t>;

struct Image
{
    uint32_t w = 0, h = 0;
    Bytes rgba; // w * h * 4, alpha 0..255
    bool empty() const { return rgba.empty(); }
};
// PNG or JPEG bytes; empty when they are neither
Image ReadImage(const uint8_t* data, size_t size);
Image Resize(const Image& from, uint32_t w, uint32_t h);

struct Vertex
{
    float p[3], n[3], uv[2];
};

struct Material
{
    std::string name;
    float color[4] = { 1, 1, 1, 1 }; // sRGB, as a picture's
    int image = -1;                  // Model::images
    enum Alpha { Opaque, Mask, Blend } alpha = Opaque;
    bool doubleSided = false;
};

struct Mesh // the triangles of one material at one level of detail
{
    int material = 0, level = 0;
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

struct Model
{
    std::vector<Image> images;
    std::vector<Material> materials;
    std::vector<Mesh> meshes;
    int levels = 1;
};
// A .glb; false with why in error
bool ReadGlb(const Bytes& file, Model& out, std::string& error);

// Edges collapsed, the least visible first, until no more than target triangles are left (open borders stay put)
void Simplify(Mesh& mesh, size_t target);
// Triangles as strips of vertex numbers
std::vector<std::vector<uint32_t>> Strips(const Mesh& mesh);

struct Paletted
{
    uint32_t w = 0, h = 0;
    Bytes pixels;                                // a byte each
    std::vector<std::array<uint8_t, 4>> palette; // RGBA, alpha 0..255
};
Paletted Quantise(const Image& image, uint32_t colours);
}
