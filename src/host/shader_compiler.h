// Which HLSL compiler (d3dcompiler_47.dll) the renderer's shaders are built with, from its image as loaded or as a file.
// Under Wine or Proton it is Microsoft's only if one lies beside gt4pc.exe and WINEDLLOVERRIDES prefers it (linux/play.sh,
// the launcher); otherwise Wine's builtin answers, which can't compile some of the shaders (the native renderer's vertex
// shader: "E5013: Invalid semantic 'SV_ClipDistance'") and gets others wrong without a word (the race HUD's italic
// numerals and edged lettering, sharp_ui, came out invisible). Its identity is part of the shader cache's key
// (gs_renderer.cpp), so bytecode one compiler made is never taken as the other's. No Windows headers: tests/shadercompiler
// checks it on the real files.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace host
{
// Every Wine builtin DLL carries this in its DOS stub, at 0x40 of the file and of the mapped image alike.
inline bool IsWineBuiltin(const void* image, size_t size)
{
    static const char kMark[] = "Wine builtin DLL";
    return image && size >= 0x40 + sizeof kMark - 1 && memcmp(static_cast<const uint8_t*>(image) + 0x40, kMark, sizeof kMark - 1) == 0;
}

// The file version of a version resource (or of a whole image holding one): VS_FIXEDFILEINFO's dwFileVersionMS << 32 |
// dwFileVersionLS, found by its signature 0xFEEF04BD on a 4-byte boundary. 0 if there is none.
inline uint64_t FixedFileVersion(const void* data, size_t size)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t at = 0; p && at + 16 <= size; at += 4)
    {
        uint32_t sig, ms, ls;
        memcpy(&sig, p + at, 4);
        if (sig != 0xFEEF04BDu)
            continue;
        memcpy(&ms, p + at + 8, 4), memcpy(&ls, p + at + 12, 4);
        return uint64_t(ms) << 32 | ls;
    }
    return 0;
}

struct ShaderCompiler
{
    bool found = false;   // d3dcompiler_47.dll is loaded
    bool wine = false;    // and it is Wine's builtin
    uint64_t version = 0; // its file version (FixedFileVersion)
};

// What the cache's key is made of besides the shader text: a different compiler, or another version of it, is another key.
inline uint64_t ShaderCompilerKey(const ShaderCompiler& c)
{
    return (c.version * 0x9E3779B97F4A7C15ull) ^ (uint64_t(c.wine) << 1 | uint64_t(c.found));
}
}
