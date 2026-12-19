// The player's own steering wheel in the cockpit view (cockpit_wheel.h).
#include "cockpit_wheel.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include "hal/chase_camera.h"
#include "hal/mod_mesh.h"
#include "log.h"
#include "wheel.h"

namespace ownwheel
{
namespace
{
std::mutex g_lock;
Settings g_set;
std::shared_ptr<const Model> g_model;
std::string g_asked;             // the file being read or read last
std::vector<std::string> g_files; // the folder's
std::string g_trouble;            // why the chosen one is not shown

constexpr size_t kMostTriangles = 150000; // (all its pieces together: more are thinned out)
constexpr uint32_t kMostSide = 2048;      // of a picture

std::wstring Wide(const std::string& s)
{
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), int(w.size()));
    return w;
}
std::string Narrow(const std::wstring& w)
{
    std::string s(size_t(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}
std::wstring Folder()
{
    wchar_t p[MAX_PATH];
    const std::wstring exe(p, GetModuleFileNameW(nullptr, p, MAX_PATH));
    return exe.substr(0, exe.find_last_of(L"\\/") + 1) + L"steering_wheels\\";
}
std::string Ending(const std::string& file)
{
    const size_t dot = file.rfind('.');
    std::string e = dot == std::string::npos ? "" : file.substr(dot + 1);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(tolower(c)); });
    return e;
}
std::string Stem(const std::string& file) { return file.substr(0, file.rfind('.')); }
// (a name from gt4.ini or an .obj's material file: one in the folder, not a way out of it)
bool Plain(const std::string& file) { return !file.empty() && file.find_first_of("/\\:") == std::string::npos && file != ".." && file != "."; }
mods::Bytes ReadFile(const std::string& file, size_t most = 256u << 20)
{
    std::ifstream in(Wide("") + Folder() + Wide(file), std::ios::binary | std::ios::ate);
    if (!in)
        return {};
    const std::streamoff size = in.tellg();
    if (size <= 0 || size_t(size) > most)
        return {};
    mods::Bytes b(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(b.data()), size);
    return in ? b : mods::Bytes{};
}

// <its name>.ini beside it: diameter = centimetres, turn = degrees about x, y and z (a model that lies or faces another way)
struct Notes { float diameter = 0, turn[3] = {}; bool turned = false; };
Notes ReadNotes(const std::string& file)
{
    Notes n;
    const mods::Bytes b = ReadFile(Stem(file) + ".ini", 65536);
    std::istringstream in(std::string(b.begin(), b.end()));
    for (std::string line; std::getline(in, line);)
    {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key;
        for (const char c : line.substr(0, eq))
            if (!isspace((unsigned char)c))
                key += char(tolower((unsigned char)c));
        std::istringstream v(line.substr(eq + 1));
        if (key == "diameter")
            v >> n.diameter;
        else if (key == "turn")
            n.turned = bool(v >> n.turn[0] >> n.turn[1] >> n.turn[2]);
    }
    if (!(n.diameter >= 5 && n.diameter <= 100))
        n.diameter = 0;
    for (float& t : n.turn)
        if (!std::isfinite(t))
            t = 0;
    return n;
}

std::shared_ptr<const hal::GsTexture> Picture(const mods::Image& from, uint64_t seed)
{
    if (from.empty())
        return nullptr;
    // (the GS has its pictures' sides in powers of two)
    const uint32_t w = std::min(std::bit_ceil(from.w), kMostSide), h = std::min(std::bit_ceil(from.h), kMostSide);
    const mods::Image im = w == from.w && h == from.h ? from : mods::Resize(from, w, h);
    auto t = std::make_shared<hal::GsTexture>();
    t->w = w, t->h = h, t->pixels.resize(size_t(w) * h);
    if (im.rgba.size() < t->pixels.size() * 4)
        return nullptr;
    memcpy(t->pixels.data(), im.rgba.data(), t->pixels.size() * 4);
    uint64_t hash = 0xCBF29CE484222325ull ^ seed;
    for (const uint32_t p : t->pixels)
        hash = (hash ^ p) * 0x100000001B3ull;
    t->hash = hash ^ (uint64_t(w) << 32 | h);
    return t;
}

// A model's material and triangles as the GPU takes them: at most 65535 points a piece
void Add(Model& m, const mods::Mesh& mesh, const mods::Material& mat, int picture)
{
    Piece kind;
    kind.picture = picture;
    for (int c = 0; c < 3; c++)
        kind.color[c] = std::clamp(mat.color[c], 0.0f, 1.0f);
    kind.blend = mat.alpha == mods::Material::Blend && picture >= 0, kind.cut = mat.alpha == mods::Material::Mask;
    for (const mods::Vertex& v : mesh.vertices)
        kind.repeat |= v.uv[0] < -0.01f || v.uv[0] > 1.01f || v.uv[1] < -0.01f || v.uv[1] > 1.01f;
    std::vector<int> place(mesh.vertices.size(), -1);
    Piece now = kind;
    const auto done = [&] {
        if (!now.indices.empty())
            m.pieces.push_back(std::move(now));
        now = kind;
        std::fill(place.begin(), place.end(), -1);
    };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
    {
        const uint32_t* t = &mesh.indices[i];
        if (t[0] >= mesh.vertices.size() || t[1] >= mesh.vertices.size() || t[2] >= mesh.vertices.size())
            continue;
        if (now.vertices.size() > 65000 - 3)
            done();
        for (int k = 0; k < 3; k++)
        {
            if (place[t[k]] < 0)
            {
                const mods::Vertex& v = mesh.vertices[t[k]];
                place[t[k]] = int(now.vertices.size());
                now.vertices.push_back({ { v.p[0], v.p[1], v.p[2] }, { v.uv[0], v.uv[1] }, { v.n[0], v.n[1], v.n[2] } });
            }
            now.indices.push_back(uint16_t(place[t[k]]));
        }
    }
    done();
}

// A Wavefront .obj with its .mtl: points, texture places, normals, faces of any number of sides; colours (Kd), pictures (map_Kd)
bool ReadObj(const std::string& file, mods::Model& out, std::string& error)
{
    const mods::Bytes b = ReadFile(file);
    if (b.empty())
        return error = "it could not be read", false;
    std::vector<std::array<float, 3>> p, n;
    std::vector<std::array<float, 2>> uv;
    std::map<std::string, int> names;
    struct Building { std::map<std::array<int, 3>, uint32_t> at; mods::Mesh mesh; bool normals = true; };
    std::map<int, Building> parts;
    int material = -1;
    const auto use = [&](const std::string& name) {
        const auto [it, fresh] = names.try_emplace(name, int(out.materials.size()));
        if (fresh)
        {
            mods::Material m;
            m.name = name;
            for (int c = 0; c < 3; c++)
                m.color[c] = 0.6f;
            out.materials.push_back(m);
        }
        return it->second;
    };
    const auto rest = [](std::istringstream& in) { // (a name may have spaces)
        std::string s;
        std::getline(in >> std::ws, s);
        while (!s.empty() && isspace((unsigned char)s.back()))
            s.pop_back();
        return s;
    };
    const auto materials = [&](const std::string& name) {
        const mods::Bytes mb = Plain(name) ? ReadFile(name, 16u << 20) : mods::Bytes{};
        std::istringstream in(std::string(mb.begin(), mb.end()));
        int at = -1;
        for (std::string line; std::getline(in, line);)
        {
            std::istringstream l(line);
            std::string word;
            l >> word;
            if (word == "newmtl")
                at = use(rest(l));
            else if (at < 0)
                continue;
            else if (word == "Kd")
                l >> out.materials[size_t(at)].color[0] >> out.materials[size_t(at)].color[1] >> out.materials[size_t(at)].color[2];
            else if (word == "map_Kd")
            {
                std::string pic = rest(l);
                pic = pic.substr(pic.find_last_of("/\\") + 1); // (often a place on its maker's disk: looked for beside the model)
                const mods::Bytes pb = Plain(pic) ? ReadFile(pic) : mods::Bytes{};
                mods::Image im = pb.empty() ? mods::Image{} : mods::ReadImage(pb.data(), pb.size());
                if (im.empty())
                {
                    Log("steering wheel: %s: its picture %s could not be read", file.c_str(), pic.c_str());
                    continue;
                }
                mods::Material& m = out.materials[size_t(at)];
                m.color[0] = m.color[1] = m.color[2] = 1; // (its colour is the picture's)
                for (size_t i = 3; i < im.rgba.size() && m.alpha == mods::Material::Opaque; i += 4)
                    if (im.rgba[i] < 250)
                        m.alpha = mods::Material::Mask;
                m.image = int(out.images.size()), out.images.push_back(std::move(im));
            }
        }
    };
    std::istringstream in(std::string(b.begin(), b.end()));
    for (std::string line; std::getline(in, line);)
    {
        std::istringstream l(line);
        std::string word;
        l >> word;
        if (word == "v")
        {
            std::array<float, 3> v{};
            l >> v[0] >> v[1] >> v[2], p.push_back(v);
        }
        else if (word == "vn")
        {
            std::array<float, 3> v{};
            l >> v[0] >> v[1] >> v[2], n.push_back(v);
        }
        else if (word == "vt")
        {
            std::array<float, 2> v{};
            l >> v[0] >> v[1], uv.push_back(v);
        }
        else if (word == "mtllib")
            materials(rest(l));
        else if (word == "usemtl")
            material = use(rest(l));
        else if (word == "f")
        {
            if (material < 0)
                material = use("");
            Building& g = parts[material];
            std::vector<uint32_t> face;
            for (std::string c; l >> c;)
            {
                int i[3] = {}; // point, texture place, normal: from 1, or back from the last; 0 none
                const char* s = c.c_str();
                for (int k = 0; k < 3 && *s; k++)
                {
                    char* e;
                    i[k] = int(strtol(s, &e, 10));
                    s = *e == '/' ? e + 1 : e;
                    if (*e != '/')
                        break;
                }
                const auto place = [](int v, size_t count) { return v > 0 ? (size_t(v) <= count ? v - 1 : -1) : v < 0 && size_t(-int64_t(v)) <= count ? int(count) + v : -1; };
                const std::array<int, 3> key{ place(i[0], p.size()), place(i[1], uv.size()), place(i[2], n.size()) };
                if (key[0] < 0)
                    continue;
                const auto [it, fresh] = g.at.try_emplace(key, uint32_t(g.mesh.vertices.size()));
                if (fresh)
                {
                    mods::Vertex v{};
                    memcpy(v.p, p[size_t(key[0])].data(), 12);
                    if (key[1] >= 0)
                        v.uv[0] = uv[size_t(key[1])][0], v.uv[1] = 1 - uv[size_t(key[1])][1]; // (its pictures stand on their last row)
                    if (key[2] >= 0)
                        memcpy(v.n, n[size_t(key[2])].data(), 12);
                    else
                        g.normals = false;
                    g.mesh.vertices.push_back(v);
                }
                face.push_back(it->second);
            }
            for (size_t k = 2; k < face.size(); k++)
                for (const uint32_t i : { face[0], face[k - 1], face[k] })
                    g.mesh.indices.push_back(i);
        }
    }
    for (auto& [m, g] : parts)
    {
        g.mesh.material = m;
        if (!g.normals) // none of its own: the faces' about each point
        {
            std::map<std::array<float, 3>, std::array<float, 3>> sum;
            auto& v = g.mesh.vertices;
            for (size_t i = 0; i + 2 < g.mesh.indices.size(); i += 3)
            {
                const float *a = v[g.mesh.indices[i]].p, *c = v[g.mesh.indices[i + 1]].p, *d = v[g.mesh.indices[i + 2]].p;
                const float s[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, t[3] = { d[0] - a[0], d[1] - a[1], d[2] - a[2] };
                const float q[3] = { s[1] * t[2] - s[2] * t[1], s[2] * t[0] - s[0] * t[2], s[0] * t[1] - s[1] * t[0] };
                for (const float* at : { a, c, d })
                    for (int k = 0; k < 3; k++)
                        sum[{ at[0], at[1], at[2] }][size_t(k)] += q[k];
            }
            for (mods::Vertex& x : v)
                memcpy(x.n, sum[{ x.p[0], x.p[1], x.p[2] }].data(), 12);
        }
        out.meshes.push_back(std::move(g.mesh));
    }
    return out.meshes.empty() ? (error = "it has no faces", false) : true;
}

// The model turned to face the driver, its axis to 0, its rim to radius 1
bool Settle(Model& m, const Notes& notes, std::string& error)
{
    const auto each = [&](auto&& fn) {
        for (Piece& p : m.pieces)
            for (Vertex& v : p.vertices)
                fn(v);
    };
    bool finite = true;
    each([&](Vertex& v) {
        for (const float f : { v.p[0], v.p[1], v.p[2], v.n[0], v.n[1], v.n[2], v.uv[0], v.uv[1] })
            finite = finite && std::isfinite(f) && std::fabs(f) < 1e7f;
    });
    if (!finite)
        return error = "its numbers are broken", false;
    float lo[3], hi[3];
    const auto box = [&] {
        for (int c = 0; c < 3; c++)
            lo[c] = 1e30f, hi[c] = -1e30f;
        each([&](Vertex& v) {
            for (int c = 0; c < 3; c++)
                lo[c] = std::min(lo[c], v.p[c]), hi[c] = std::max(hi[c], v.p[c]);
        });
    };
    if (notes.turned)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            const float a = notes.turn[axis] * 3.14159265f / 180, c = std::cos(a), s = std::sin(a);
            const int j = (axis + 1) % 3, k = (axis + 2) % 3;
            each([&](Vertex& v) {
                for (float* q : { v.p, v.n })
                {
                    const float x = q[j], y = q[k];
                    q[j] = x * c - y * s, q[k] = x * s + y * c;
                }
            });
        }
        box();
    }
    else
    {
        // a wheel is flat: the way it is thinnest is the way it faces. Up and towards +z as glTF has it, else lying on its
        // back, else seen from the side
        box();
        const float e[3] = { hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] };
        const int thin = int(std::min_element(e, e + 3) - e);
        if (thin != 2)
            each([&](Vertex& v) {
                for (float* q : { v.p, v.n })
                {
                    const float x = q[0], y = q[1], z = q[2];
                    if (thin == 1)
                        q[1] = -z, q[2] = y;
                    else
                        q[0] = -z, q[2] = x;
                }
            });
        box();
    }
    const float half = std::max(hi[0] - lo[0], hi[1] - lo[1]) / 2;
    if (!(half > 1e-6f))
        return error = "it is flat", false;
    // (its own 0 where that is near its middle: a rim flat at the bottom turns about its hub, not about its middle)
    float mid[3];
    for (int c = 0; c < 2; c++)
        mid[c] = (lo[c] + hi[c]) / 2, mid[c] = std::fabs(mid[c]) < 0.25f * half ? 0 : mid[c];
    const float wide = std::max(std::fabs(lo[0] - mid[0]), std::fabs(hi[0] - mid[0]));
    // the rim's depth: the middle of what is far out
    std::vector<float> depth;
    each([&](Vertex& v) {
        if (std::hypot(v.p[0] - mid[0], v.p[1] - mid[1]) > 0.8f * wide)
            depth.push_back(v.p[2]);
    });
    mid[2] = (lo[2] + hi[2]) / 2;
    if (!depth.empty())
    {
        std::nth_element(depth.begin(), depth.begin() + ptrdiff_t(depth.size() / 2), depth.end());
        mid[2] = depth[depth.size() / 2];
    }
    each([&](Vertex& v) {
        for (int c = 0; c < 3; c++)
            v.p[c] = (v.p[c] - mid[c]) / wide;
        const float l = std::sqrt(v.n[0] * v.n[0] + v.n[1] * v.n[1] + v.n[2] * v.n[2]);
        if (l > 1e-12f)
            v.n[0] /= l, v.n[1] /= l, v.n[2] /= l;
        else
            v.n[0] = v.n[1] = 0, v.n[2] = 1;
    });
    // (metres, as glTF's are, when that makes a steering wheel)
    m.size = notes.diameter > 0 ? notes.diameter / 100 : 2 * wide > 0.22f && 2 * wide < 0.50f ? 2 * wide : 0;
    return true;
}

std::shared_ptr<const Model> Read(const std::string& file, std::string& error)
{
    auto m = std::make_shared<Model>();
    m->file = file;
    const Notes notes = ReadNotes(file);
    const std::string kind = Ending(file);
    if (kind == "glb" || kind == "obj")
    {
        mods::Model from;
        if (kind == "glb")
        {
            const mods::Bytes b = ReadFile(file);
            if (b.empty())
                return error = "it could not be read", nullptr;
            if (!mods::ReadGlb(b, from, error))
                return nullptr;
        }
        else if (!ReadObj(file, from, error))
            return nullptr;
        size_t triangles = 0;
        for (const mods::Mesh& x : from.meshes)
            if (x.level == 0)
                triangles += x.indices.size() / 3;
        if (triangles > 3000000)
            return error = "it has more than 3 million triangles", nullptr;
        if (triangles > kMostTriangles)
        {
            Log("steering wheel: %s has %zu triangles, thinned out to %zu", file.c_str(), triangles, kMostTriangles);
            for (mods::Mesh& x : from.meshes)
                if (x.level == 0)
                    mods::Simplify(x, std::max<size_t>(x.indices.size() / 3 * kMostTriangles / triangles, 12));
        }
        std::vector<int> picture(from.images.size(), -1);
        for (size_t i = 0; i < from.images.size() && m->pictures.size() < 24; i++)
            if (auto t = Picture(from.images[i], i + 1))
                picture[i] = int(m->pictures.size()), m->pictures.push_back(std::move(t));
        // (what is blended after the rest)
        for (const bool blended : { false, true })
            for (const mods::Mesh& x : from.meshes)
                if (x.level == 0 && size_t(x.material) < from.materials.size())
                {
                    const mods::Material& mat = from.materials[size_t(x.material)];
                    if ((mat.alpha == mods::Material::Blend) == blended)
                        Add(*m, x, mat, mat.image >= 0 && size_t(mat.image) < picture.size() ? picture[size_t(mat.image)] : -1);
                }
        if (m->pieces.empty())
            return error = "it has no triangles", nullptr;
        if (!Settle(*m, notes, error))
            return nullptr;
    }
    else
    {
        const mods::Bytes b = ReadFile(file);
        const mods::Image im = b.empty() ? mods::Image{} : mods::ReadImage(b.data(), b.size());
        if (im.empty())
            return error = "it could not be read", nullptr;
        // its middle the axis; its rim as far out as anything on it
        double wide = 0;
        bool clear = false;
        const double cx = im.w / 2.0, cy = im.h / 2.0;
        for (uint32_t y = 0; y < im.h; y++)
            for (uint32_t x = 0; x < im.w; x++)
                if (im.rgba[(size_t(y) * im.w + x) * 4 + 3] > 127)
                    wide = std::max(wide, std::fabs(x + 0.5 - cx));
                else
                    clear = true;
        if (!(wide > 4))
            return error = "it is empty", nullptr;
        if (!clear)
            Log("steering wheel: %s has no see-through parts: a .png with the background cut out looks better", file.c_str());
        auto t = Picture(im, 0);
        if (!t)
            return error = "it could not be used", nullptr;
        m->pictures.push_back(std::move(t));
        Piece p;
        p.picture = 0, p.blend = p.flat = true;
        const float w = float(cx / wide), h = float(cy / wide);
        for (int k = 0; k < 4; k++)
            p.vertices.push_back({ { k & 1 ? w : -w, k & 2 ? h : -h, 0 }, { k & 1 ? 1.0f : 0.0f, k & 2 ? 0.0f : 1.0f }, { 0, 0, 1 } });
        p.indices = { 0, 1, 2, 1, 3, 2 };
        m->pieces.push_back(std::move(p));
        m->size = notes.diameter / 100;
    }
    return m;
}

// The chosen file read, when it is another than before. Under g_lock
void Load()
{
    if (g_set.file == g_asked)
        return;
    g_asked = g_set.file, g_model = nullptr, g_trouble.clear();
    if (g_asked.empty())
        return;
    std::thread([file = g_asked] {
        const ULONGLONG t0 = GetTickCount64();
        std::string error;
        std::shared_ptr<const Model> m;
        try
        {
            m = Read(file, error);
        }
        catch (const std::exception& e) // (a broken file's sizes)
        {
            error = e.what();
        }
        size_t triangles = 0;
        if (m)
            for (const Piece& p : m->pieces)
                triangles += p.indices.size() / 3;
        if (m)
            Log("steering wheel: %s: %zu pieces, %zu triangles, %zu pictures, %.0f cm across (0: the car's), read in %llu ms", file.c_str(), m->pieces.size(), triangles, m->pictures.size(), m->size * 100, GetTickCount64() - t0);
        else
            Log("steering wheel: %s cannot be used: %s", file.c_str(), error.c_str());
        std::lock_guard lock(g_lock);
        if (g_asked == file)
            g_model = m, g_trouble = m ? "" : error;
    }).detach();
}

const char kReadMe[] =
    "Your own steering wheel for the cockpit view\r\n"
    "============================================\r\n\r\n"
    "Put a picture or a 3D model of your wheel in this folder, then pick it in the game: pause a race in the cockpit view,\r\n"
    "press Tab (View / Select on a pad), and open \"Steering wheel\".\r\n\r\n"
    "Pictures   .png (best: with the background cut out) or .jpg. Straight from the front, the hub in the picture's middle.\r\n"
    "Models     .glb, or .obj with its .mtl and pictures beside it.\r\n\r\n"
    "If a model faces the wrong way or has the wrong size, put a text file beside it with the same name and .ini at the end\r\n"
    "(mywheel.glb: mywheel.ini):\r\n\r\n"
    "    diameter = 30        centimetres across\r\n"
    "    turn = 90 0 0        degrees about x, y and z\r\n";

void LookThrough()
{
    const std::wstring folder = Folder();
    if (CreateDirectoryW(folder.c_str(), nullptr))
    {
        std::ofstream out(folder + L"READ ME.txt", std::ios::binary);
        out.write(kReadMe, sizeof kReadMe - 1);
    }
    std::vector<std::string> files;
    WIN32_FIND_DATAW fd;
    if (const HANDLE h = FindFirstFileW((folder + L"*").c_str(), &fd); h != INVALID_HANDLE_VALUE)
    {
        do
        {
            const std::string name = Narrow(fd.cFileName), e = Ending(name);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (e == "png" || e == "jpg" || e == "jpeg" || e == "glb" || e == "obj"))
                files.push_back(name);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // (a model's own pictures are not wheels: those an .obj's materials name)
    std::vector<std::string> theirs;
    for (const std::string& f : files)
        if (Ending(f) == "obj")
        {
            const mods::Bytes b = ReadFile(Stem(f) + ".mtl", 16u << 20);
            theirs.emplace_back(b.begin(), b.end());
        }
    std::erase_if(files, [&](const std::string& f) { return std::any_of(theirs.begin(), theirs.end(), [&](const std::string& t) { return t.find(f) != std::string::npos; }); });
    std::sort(files.begin(), files.end());
    g_files = std::move(files);
}

enum Row { kWhich, kSize, kAheadRow, kUpRow, kRightRow, kTiltRow, kPlace, kTurns, kOpenCars, kShowFolder, kDefaults, kBack, kRows };
struct Slide { float Settings::*at; float lo, hi, step; };
constexpr Slide kSlides[] = { { &Settings::size, 0.20f, 0.45f, 0.005f }, { &Settings::ahead, -0.25f, 0.30f, 0.01f }, { &Settings::up, -0.25f, 0.25f, 0.01f },
                              { &Settings::right, -0.15f, 0.15f, 0.01f }, { &Settings::tilt, -45, 45, 1 } };
}

Settings Get()
{
    std::lock_guard lock(g_lock);
    return g_set;
}
std::shared_ptr<const Model> Chosen()
{
    std::lock_guard lock(g_lock);
    Load();
    return g_model;
}

void PageOpens()
{
    std::lock_guard lock(g_lock);
    LookThrough();
}

int PageRows(ChasePageRow* rows, int max)
{
    if (max < kRows)
        return 0;
    std::lock_guard lock(g_lock);
    Load();
    const Settings& s = g_set;
    for (int i = 0; i < kRows; i++)
        rows[i] = ChasePageRow{}, rows[i].fill = -1;
    const auto label = [&](int r, const char* t) { strncpy_s(rows[r].label, t, _TRUNCATE); };
    const auto two = [&](int r, const char* t, const char* a, const char* b, bool second) {
        label(r, t);
        rows[r].choices = 2, rows[r].choice = second;
        strncpy_s(rows[r].names[0], a, _TRUNCATE), strncpy_s(rows[r].names[1], b, _TRUNCATE);
    };
    label(kWhich, "Wheel");
    std::string name = s.file.empty() ? g_files.empty() ? "Built-in (the folder is empty)" : "Built-in" : s.file;
    if (!s.file.empty() && !g_trouble.empty())
        name = "Can't be used: " + name;
    else if (!s.file.empty() && !g_model)
        name = "Reading " + name;
    if (name.size() > 40)
        name = name.substr(0, 37) + "...";
    strncpy_s(rows[kWhich].value, name.c_str(), _TRUNCATE);
    const auto slide = [&](int r, const char* t, const char* value) {
        label(r, t);
        const Slide& k = kSlides[r - kSize];
        rows[r].fill = (s.*k.at - k.lo) / (k.hi - k.lo);
        strncpy_s(rows[r].value, value, _TRUNCATE);
    };
    char t[48];
    if (s.size > 0)
        snprintf(t, sizeof t, "%.1f cm", double(s.size * 100));
    else if (g_model && g_model->size > 0)
        snprintf(t, sizeof t, "Its own, %.0f cm", double(g_model->size * 100));
    else
        snprintf(t, sizeof t, "The car's");
    slide(kSize, "Size", t);
    if (!(s.size > 0))
        rows[kSize].fill = -1;
    const auto cm = [&](float v) { snprintf(t, sizeof t, v == 0 ? "0 cm" : "%+.0f cm", double(v * 100)); return t; };
    if (s.fixed)
        snprintf(t, sizeof t, "%.0f cm away", double((kAhead + s.ahead) * 100)), slide(kAheadRow, "Distance", t);
    else
        slide(kAheadRow, "Forward / back", cm(s.ahead));
    if (s.fixed)
        snprintf(t, sizeof t, "%.0f cm down", double((kBelow - s.up) * 100)), slide(kUpRow, "Height, from your eyes", t);
    else
        slide(kUpRow, "Height", cm(s.up));
    slide(kRightRow, "Left / right", cm(s.right));
    snprintf(t, sizeof t, s.tilt == 0 ? "0 deg" : "%+.0f deg", double(s.tilt));
    slide(kTiltRow, "Tilt", t);
    two(kPlace, "Stands", "Car's place", "Same always", s.fixed);
    two(kTurns, "Turns with", "Your wheel", "The car", s.withCar);
    two(kOpenCars, "In open cars", "Yours", "The car's", !s.open);
    label(kShowFolder, "Open the wheels' folder"), rows[kShowFolder].button = true;
    label(kDefaults, "Reset the wheel"), rows[kDefaults].button = true;
    label(kBack, "Back to the seat"), rows[kBack].button = true;
    return kRows;
}

bool PageRepeats(int row) { return row >= kSize && row <= kTiltRow; }

Did PageAdjust(int row, int dir)
{
    if (row == kBack)
        return dir == 0 ? Did::Leave : Did::Nothing;
    if (row == kShowFolder)
    {
        if (dir == 0)
            ShellExecuteW(nullptr, L"open", Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return Did::Nothing;
    }
    std::lock_guard lock(g_lock);
    Settings& s = g_set;
    if (row == kWhich)
    {
        LookThrough(); // (put there while the page is open)
        const int n = int(g_files.size()) + 1;
        const auto it = std::find(g_files.begin(), g_files.end(), s.file);
        const int at = s.file.empty() || it == g_files.end() ? 0 : int(it - g_files.begin()) + 1, to = (at + (dir < 0 ? n - 1 : 1)) % n;
        s.file = to ? g_files[size_t(to - 1)] : "";
        return Did::Changed;
    }
    if (row == kDefaults)
    {
        if (dir != 0)
            return Did::Nothing;
        s = Settings{};
        return Did::Changed;
    }
    for (const auto& [r, at] : { std::pair{ int(kPlace), &Settings::fixed }, { int(kTurns), &Settings::withCar } })
        if (row == r)
        {
            const bool to = dir == 0 ? !(s.*at) : dir > 0;
            return to == s.*at ? Did::Nothing : (s.*at = to, Did::Changed);
        }
    if (row == kOpenCars)
    {
        const bool to = dir == 0 ? !s.open : dir < 0;
        return to == s.open ? Did::Nothing : (s.open = to, Did::Changed);
    }
    if (!PageRepeats(row) || dir == 0)
        return Did::Nothing;
    const Slide& k = kSlides[row - kSize];
    float& v = s.*k.at;
    if (row == kSize && !(v > 0)) // (from the size it has now)
        v = g_model && g_model->size > 0 ? g_model->size : 0.33f;
    v = std::clamp(float(std::lround(v / k.step) + dir) * k.step, k.lo, k.hi);
    return Did::Changed;
}

Did PageReset(int row)
{
    std::lock_guard lock(g_lock);
    const Settings none;
    if (row == kWhich)
        g_set.file.clear();
    else if (PageRepeats(row))
        g_set.*kSlides[row - kSize].at = none.*kSlides[row - kSize].at;
    else
        return Did::Nothing;
    return Did::Changed;
}

bool SettingsKey(const std::string& key, const std::string& value)
{
    if (key.rfind("cockpit_wheel", 0) != 0)
        return false;
    const auto num = [&](const Slide& k) {
        const float v = std::strtof(value.c_str(), nullptr);
        return std::isfinite(v) ? std::clamp(v, k.lo, k.hi) : 0.0f;
    };
    std::lock_guard lock(g_lock);
    if (key == "cockpit_wheel")
        g_set.file = value != "built-in" && Plain(value) ? value : "";
    else if (key == "cockpit_wheel_size")
        g_set.size = std::strtof(value.c_str(), nullptr) > 0 ? num(kSlides[0]) : 0;
    else if (key == "cockpit_wheel_forward")
        g_set.ahead = num(kSlides[1]);
    else if (key == "cockpit_wheel_height")
        g_set.up = num(kSlides[2]);
    else if (key == "cockpit_wheel_right")
        g_set.right = num(kSlides[3]);
    else if (key == "cockpit_wheel_tilt")
        g_set.tilt = num(kSlides[4]);
    else if (key == "cockpit_wheel_place")
        g_set.fixed = value == "fixed";
    else if (key == "cockpit_wheel_turns")
        g_set.withCar = value == "car";
    else if (key == "cockpit_wheel_open_cars")
        g_set.open = !(value == "false" || value == "0" || value == "off" || value == "no");
    else
        return false;
    return true;
}

void SettingsWanted(std::vector<std::pair<std::string, std::string>>& want)
{
    std::lock_guard lock(g_lock);
    const auto num = [&](const char* key, float v) {
        char t[32];
        snprintf(t, sizeof t, "%.3f", double(v));
        want.emplace_back(key, t);
    };
    want.emplace_back("cockpit_wheel", g_set.file.empty() ? "built-in" : g_set.file);
    num("cockpit_wheel_size", g_set.size), num("cockpit_wheel_forward", g_set.ahead), num("cockpit_wheel_height", g_set.up);
    num("cockpit_wheel_right", g_set.right), num("cockpit_wheel_tilt", g_set.tilt);
    want.emplace_back("cockpit_wheel_place", g_set.fixed ? "fixed" : "car");
    want.emplace_back("cockpit_wheel_turns", g_set.withCar ? "car" : "wheel");
    want.emplace_back("cockpit_wheel_open_cars", g_set.open ? "true" : "false");
}
}
