// Variable arguments from the game side of the 64-bit build (docs/X64.md).
//
// Game code walks its variable arguments itself and builds lists by hand, as 4-byte slots (8 for long long
// and double): the 32-bit build's native layout. The 64-bit build keeps it: tools/x64_obj.py packs the
// arguments of every such call into a block and passes its address. This formats from one.
#include "hal/packed_args.h"
#include <cstdint>
#include <cstdio>
#include <cstring>

int FormatPacked(char* out, size_t size, const char* fmt, const char* args)
{
    size_t o = 0;
    int total = 0;
    auto put = [&](const char* s, int n) {
        for (int i = 0; i < n; i++, total++)
            if (o + 1 < size)
                out[o++] = s[i];
    };
    auto next = [&](auto v) {
        memcpy(&v, args, sizeof v);
        args += sizeof v;
        return v;
    };
    for (const char* p = fmt; *p;)
    {
        if (*p != '%')
        {
            put(p++, 1);
            continue;
        }
        char spec[48];
        int n = 0;
        spec[n++] = *p++;
        while (*p && strchr("-+ #0123456789.*", *p) && n < 24)
        {
            if (*p != '*')
                spec[n++] = *p;
            else
                n += snprintf(spec + n, 12, "%d", next(int32_t()));
            p++;
        }
        int wide = 0;
        while (*p && strchr("hlLqjzt", *p) && n < 40)
        {
            wide += *p == 'l' ? 1 : *p == 'L' || *p == 'q' || *p == 'j' ? 2 : 0;
            if (*p == 'h')
                spec[n++] = 'h';
            p++;
        }
        const char c = *p;
        if (!c)
            break;
        p++;
        char text[512];
        int len = 0;
        if (strchr("diuxXo", c) && wide >= 2)
        {
            spec[n++] = 'l', spec[n++] = 'l', spec[n++] = c, spec[n] = 0;
            len = snprintf(text, sizeof text, spec, (long long)next(int64_t()));
        }
        else if (strchr("diuxXoc", c))
        {
            spec[n++] = c, spec[n] = 0;
            len = snprintf(text, sizeof text, spec, next(int32_t()));
        }
        else if (strchr("eEfFgGaA", c))
        {
            spec[n++] = c, spec[n] = 0;
            len = snprintf(text, sizeof text, spec, next(double()));
        }
        else if (c == 'p')
            len = snprintf(text, sizeof text, "%08X", next(uint32_t()));
        else if (c == 's')
        {
            const char* s = reinterpret_cast<const char*>(uintptr_t(next(uint32_t())));
            if (!s)
                s = "(null)";
            if (n == 1) // plain %s: any length
            {
                put(s, int(strlen(s)));
                continue;
            }
            spec[n++] = 's', spec[n] = 0;
            len = snprintf(text, sizeof text, spec, s);
        }
        else if (c == 'n')
            *reinterpret_cast<int32_t*>(uintptr_t(next(uint32_t()))) = total;
        else
            text[0] = c, len = 1; // %% and what isn't a conversion
        put(text, len < int(sizeof text) ? len : int(sizeof text) - 1);
    }
    if (size)
        out[o] = 0;
    return total;
}

#if GT4_X64
extern "C" int GT4_GAME_ABI gt4_format_packed(char* out, unsigned size, const char* fmt, const char* args)
{
    return FormatPacked(out, size, fmt, args);
}
#endif
