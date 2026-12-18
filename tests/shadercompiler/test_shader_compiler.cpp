// src/host/shader_compiler.h: which d3dcompiler_47.dll the shaders compile with, and the shader cache key it gives.
// A cache keyed by the shader text alone kept Wine's bytecode after Microsoft's compiler was put beside the exe (the race
// HUD's numbers stayed invisible). Synthetic images always; the real DLLs when their paths are given:
//   GT4_D3DCOMPILER_MS: Microsoft's d3dcompiler_47.dll, GT4_D3DCOMPILER_WINE: Wine's builtin (Proton: files/lib/wine/
//   x86_64-windows/d3dcompiler_47.dll). tests/shadercompiler/build_shader_compiler.sh builds and runs it.
#include "host/shader_compiler.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

static int g_failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_failed++; } } while (0)

static std::vector<uint8_t> Read(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

// a DOS stub (Wine's mark or not) and a version resource's VS_FIXEDFILEINFO further on, at a 4-byte boundary
static std::vector<uint8_t> Image(bool wine, uint32_t ms, uint32_t ls)
{
    std::vector<uint8_t> v(0x200, 0);
    v[0] = 'M', v[1] = 'Z';
    if (wine)
        memcpy(v.data() + 0x40, "Wine builtin DLL", 16);
    const uint32_t info[4] = { 0xFEEF04BDu, 0x00010000u, ms, ls };
    memcpy(v.data() + 0x120, info, sizeof info);
    return v;
}

static uint64_t Version(unsigned a, unsigned b, unsigned c, unsigned d) { return uint64_t(a) << 48 | uint64_t(b) << 32 | uint64_t(c) << 16 | d; }

int main()
{
    // synthetic: the mark, the version, and the key
    const auto ms = Image(false, 10u << 16 | 0, 26100u << 16 | 9457), wine = Image(true, 6u << 16 | 3, 9600u << 16 | 16984);
    CHECK(!host::IsWineBuiltin(ms.data(), ms.size()));
    CHECK(host::IsWineBuiltin(wine.data(), wine.size()));
    CHECK(!host::IsWineBuiltin(wine.data(), 0x48)); // (too short to hold the mark)
    CHECK(host::FixedFileVersion(ms.data(), ms.size()) == Version(10, 0, 26100, 9457));
    CHECK(host::FixedFileVersion(wine.data(), wine.size()) == Version(6, 3, 9600, 16984));
    CHECK(host::FixedFileVersion(ms.data(), 0x100) == 0); // (the signature lies past what was given)

    const host::ShaderCompiler a{ true, false, Version(10, 0, 26100, 9457) }, b{ true, true, Version(10, 0, 26100, 9457) },
        c{ true, false, Version(10, 0, 22621, 1) }, none{};
    CHECK(host::ShaderCompilerKey(a) != host::ShaderCompilerKey(b)); // Wine's builtin against Microsoft's, same version
    CHECK(host::ShaderCompilerKey(a) != host::ShaderCompilerKey(c)); // another version of Microsoft's
    CHECK(host::ShaderCompilerKey(a) != host::ShaderCompilerKey(none));
    CHECK(host::ShaderCompilerKey(a) == host::ShaderCompilerKey(host::ShaderCompiler{ true, false, Version(10, 0, 26100, 9457) }));

    // the real files, as the renderer sees them (the mark and the resource are at the same places in the file)
    int real = 0;
    host::ShaderCompiler seen[2];
    const char* names[2] = { "GT4_D3DCOMPILER_MS", "GT4_D3DCOMPILER_WINE" };
    for (int k = 0; k < 2; k++)
        if (const char* path = std::getenv(names[k]); path && *path)
        {
            const std::vector<uint8_t> f = Read(path);
            CHECK(f.size() > 0x1000);
            seen[k] = { true, host::IsWineBuiltin(f.data(), f.size()), host::FixedFileVersion(f.data(), f.size()) };
            CHECK(seen[k].wine == (k == 1));
            CHECK(seen[k].version != 0);
            std::printf("%s: %s, %u.%u.%u.%u\n", path, seen[k].wine ? "Wine builtin" : "Microsoft", unsigned(seen[k].version >> 48),
                        unsigned(seen[k].version >> 32) & 0xFFFF, unsigned(seen[k].version >> 16) & 0xFFFF, unsigned(seen[k].version) & 0xFFFF);
            real++;
        }
    if (real == 2)
        CHECK(host::ShaderCompilerKey(seen[0]) != host::ShaderCompilerKey(seen[1]));
    std::printf("%s (%d real DLLs)\n", g_failed ? "FAIL" : "PASS", real);
    return g_failed ? 1 : 0;
}
