// A race picture's last two passes over the whole scene come one after the other: the sun's glare (a small target
// stretched over it, added times the scene's own alpha) and a level taken off everything (Cd * 0x7F >> 7). Both
// read the target and write all of it: done by one draw here, the second's arithmetic after the first's in the
// shader (OWN_BLEND). The first's primitives carry it in composite. GT4_DARKEN=0: never, 2: every other second.
void FoldDarken(hal::GsFrame& f)
{
    static const int mode = getenv("GT4_DARKEN") ? atoi(getenv("GT4_DARKEN")) : 1;
    if (!mode || (mode == 2 && (int(hal::GameSeconds()) & 1)))
        return;
    std::vector<hal::GsPrim>& v = f.prims;
    for (size_t i = 1; i < v.size(); i++)
    {
        const hal::GsPrim& d = v[i];
        if (d.type != 6 || ((d.prim >> 4) & 5) != 4 || (d.alpha & 0xFF) != 0xA9) // a sprite, blended, no texture: (Cd - 0) * FIX + 0
            continue;
        size_t end = i + 1;
        while (end < v.size() && v[end].type == 6 && v[end].prim == d.prim && v[end].alpha == d.alpha && v[end].frame == d.frame && v[end].test == d.test && v[end].scissor == d.scissor && v[end].v[1].rgba == d.v[1].rgba)
            end++;
        const hal::GsPrim& g = v[i - 1];
        size_t from = i;
        while (from > 0 && v[from - 1].type == 6 && v[from - 1].prim == g.prim && v[from - 1].tex0 == g.tex0 && v[from - 1].alpha == g.alpha && v[from - 1].frame == g.frame && v[from - 1].test == g.test &&
               v[from - 1].scissor == g.scissor && v[from - 1].fbTex == g.fbTex)
            from--;
        const auto plain = [](const hal::GsPrim& p) { return !(p.test & 0x4001) && (!((p.test >> 16) & 1) || ((p.test >> 17) & 3) == 1) && ((p.zbuf >> 32) & 1); };
        if (from < i && ((g.prim >> 4) & 5) == 5 && (g.alpha & 0xFF) == 0x58 && g.fbTex >= 0 && uint32_t(g.fbTex) != uint32_t(g.frame & 0x1FF) * 32 && g.frame == d.frame && !(g.frame >> 32) &&
            ((g.frame >> 24) & 0x3F) == 0 && g.scissor == d.scissor && plain(g) && plain(d))
        {
            float a[2][4];
            for (int w = 0; w < 2; w++)
            {
                float* o = a[w];
                o[0] = o[1] = 1e9f, o[2] = o[3] = -1e9f;
                for (size_t k = w ? i : from; k < (w ? end : i); k++)
                    for (int c = 0; c < 2; c++)
                        o[0] = std::min(o[0], v[k].v[c].x), o[1] = std::min(o[1], v[k].v[c].y), o[2] = std::max(o[2], v[k].v[c].x), o[3] = std::max(o[3], v[k].v[c].y);
            }
            if (!memcmp(a[0], a[1], sizeof a[0]))
            {
                for (size_t k = from; k < i; k++)
                {
                    v[k].darken = true;
                    v[k].composite.fix = uint8_t(d.alpha >> 32);
                    v[k].composite.alpha = uint8_t(d.v[1].rgba >> 24);
                }
                v.erase(v.begin() + ptrdiff_t(i), v.begin() + ptrdiff_t(end));
                static bool told = false;
                if (!told)
                    told = true, Log("gs renderer: the glare and the darkening after it in one pass");
                i--;
                continue;
            }
        }
        i = end - 1;
    }
}

// What a picture draws for nothing is left out:
//  - the scene's depths, copied to a half and then a quarter of the size for the spray and the smoke to be tested against, on
//    a track and at a moment with neither (nothing later in the picture uses the copy; the next picture makes its own);
//  - a display buffer cleared, and what little is drawn there, before the finished scene is put over all of it.
// GT4_DROP_DEAD=0: drawn, 2: in turn each second.
void DropDead(hal::GsFrame& f)
{
    static const int mode = getenv("GT4_DROP_DEAD") ? atoi(getenv("GT4_DROP_DEAD")) : 1;
    if (!mode || (mode == 2 && (int(hal::GameSeconds()) & 1)))
        return;
    std::vector<hal::GsPrim>& v = f.prims;
    const auto fbpOf = [](const hal::GsPrim& p) { return uint32_t(p.frame & 0x1FF) * 32; };
    const auto zbpOf = [](const hal::GsPrim& p) { return uint32_t(p.zbuf & 0x1FF) * 32; };
    const auto usesZ = [](const hal::GsPrim& p) { return ((p.test >> 16) & 1) && (((p.test >> 17) & 3) != 1 || !((p.zbuf >> 32) & 1)); };
    const auto reads = [](const hal::GsPrim& p, uint32_t b) { return uint32_t(p.fbTex) == b || uint32_t(p.memIdxFbp) == b || uint32_t(p.memClutFbp) == b; };
    const auto zFormat = [](const hal::GsPrim& p) { return ((p.frame >> 24) & 0x30) == 0x30; };
    static std::vector<uint8_t> dead;
    size_t dropped = 0;
    // from the end: the second copy goes first, and then nothing reads the first
    for (size_t e = v.size(); e > 0;)
    {
        size_t a = e - 1;
        const hal::GsPrim& p = v[a];
        // (depths copied as depths; from a buffer nothing was drawn to as colours they come as a texture of local memory)
        if (p.type != 6 || !zFormat(p) || !((p.prim >> 4) & 1) || ((p.tex0 >> 20) & 0x30) != 0x30 || p.Mem() || !((p.zbuf >> 32) & 1))
        {
            e = a;
            continue;
        }
        while (a > 0 && v[a - 1].type == 6 && v[a - 1].frame == p.frame && ((v[a - 1].tex0 ^ p.tex0) & 0x3FFFFFF) == 0 && ((v[a - 1].prim ^ p.prim) & 0x7F0) == 0)
            a--;
        const uint32_t to = fbpOf(p);
        bool used = false;
        for (size_t k = e; k < v.size() && !used; k++)
            used = (dead.size() != v.size() || !dead[k]) && (reads(v[k], to) || (usesZ(v[k]) && zbpOf(v[k]) == to) || (fbpOf(v[k]) == to && !zFormat(v[k]) && ((v[k].prim >> 6) & 1)));
        if (!used)
        {
            if (dead.size() != v.size())
                dead.assign(v.size(), 0);
            std::fill(dead.begin() + ptrdiff_t(a), dead.begin() + ptrdiff_t(e), uint8_t(1)), dropped += e - a;
        }
        e = a;
    }
    // the picture's first run: a fill of the display buffer
    if (!v.empty() && v[0].type == 6 && !((v[0].prim >> 4) & 1) && !((v[0].prim >> 6) & 1) && !((v[0].test >> 16) & 1) && !(v[0].test & 0x4001) && uint32_t(v[0].frame >> 32) == 0)
    {
        const uint32_t to = fbpOf(v[0]);
        const auto boxOf = [&](size_t a, size_t e, float* o) {
            o[0] = o[1] = 1e9f, o[2] = o[3] = -1e9f;
            for (size_t k = a; k < e; k++)
            {
                const float dy = (f.smode2 & 3) == 3 ? (float((v[k].xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f; // (PrimVertices)
                for (int c = 0; c < 2; c++)
                    o[0] = std::min(o[0], v[k].v[c].x), o[1] = std::min(o[1], v[k].v[c].y + dy), o[2] = std::max(o[2], v[k].v[c].x), o[3] = std::max(o[3], v[k].v[c].y + dy);
            }
        };
        size_t fill = 1;
        while (fill < v.size() && v[fill].frame == v[0].frame && v[fill].type == 6 && v[fill].prim == v[0].prim)
            fill++;
        for (size_t k = fill; k < v.size(); k++)
        {
            // (a Z buffer at the same place is another texture here: GT4 keeps its depths in the display buffer not being drawn)
            const bool read = reads(v[k], to) && ((v[k].tex0 >> 20) & 0x30) != 0x30;
            if (!read && fbpOf(v[k]) != to)
                continue;
            if (read || (usesZ(v[k]) && !((v[k].zbuf >> 32) & 1)) || v[k].type != 6)
            {
                if (static int told = 0; getenv("GT4_DROP_LOG") && hal::GameSeconds() > 10 && told++ < 6)
                    Log("dropdead: FBP %u stopped at %zu: read %d z %d type %d fbTex %d prim %llX zbuf %llX test %llX", to, k, read, usesZ(v[k]), v[k].type, v[k].fbTex, (unsigned long long)v[k].prim, (unsigned long long)v[k].zbuf, (unsigned long long)v[k].test);
                break;
            }
            // (opaque, every pixel, the same channels: over it all)
            if (v[k].memPal >= 0 && v[k].fbTex >= 0 && !((v[k].prim >> 6) & 1) && !(v[k].test & 0x4001) && ((v[k].frame ^ v[0].frame) & 0xFFFFFFFF3F000000ull) == 0)
            {
                size_t end = k + 1;
                while (end < v.size() && v[end].frame == v[k].frame && v[end].type == 6 && v[end].fbTex == v[k].fbTex && v[end].memPal >= 0 && v[end].prim == v[k].prim)
                    end++;
                float a[4], b[4];
                boxOf(0, fill, a), boxOf(k, end, b);
                const uint64_t sc = v[k].scissor;
                float area = 0;
                for (size_t n = k; n < end; n++)
                    area += (v[n].v[1].x - v[n].v[0].x) * (v[n].v[1].y - v[n].v[0].y);
                if (b[0] <= a[0] + 0.01f && b[1] <= a[1] + 0.01f && b[2] >= a[2] - 0.01f && b[3] >= a[3] - 0.01f && std::fabs(area - (b[2] - b[0]) * (b[3] - b[1])) < 1.0f && (sc & 0x7FF) == 0 && ((sc >> 32) & 0x7FF) == 0 &&
                    float((sc >> 16) & 0x7FF) + 0.51f >= a[2] && float((sc >> 48) & 0x7FF) + 0.51f >= a[3])
                {
                    if (dead.size() != v.size())
                        dead.assign(v.size(), 0);
                    for (size_t n = 0; n < k; n++)
                        if (fbpOf(v[n]) == to && !zFormat(v[n]) && !dead[n])
                            dead[n] = 1, dropped++;
                }
                else if (static int told = 0; getenv("GT4_DROP_LOG") && hal::GameSeconds() > 10 && told++ < 6)
                    Log("dropdead: FBP %u fill %.3f,%.3f-%.3f,%.3f scene %.3f,%.3f-%.3f,%.3f area %.1f scissor %llX, %zu between", to, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], area, (unsigned long long)sc, k - fill);
                break;
            }
        }
    }
    if (dropped)
    {
        for (size_t k = 0; k < v.size(); k++)
            if (dead[k])
                v[k].type = kDeadPrim;
        static int told = 0;
        if (told < 3)
            told++, Log("gs renderer: %zu primitives whose results nothing uses left out of a picture", dropped);
    }
    dead.clear();
}

// The glare and the darkening (FoldDarken) are the last thing done to the scene; then it is copied into the display buffer,
// through the colour curves (FoldCurves). With the window's own lines a pixel of the one is a pixel of the other, so one
// pass does all of it: the glare's draw, into the display buffer, reading the scene. The scene itself stays without its
// glare, which nothing sees: the next picture starts it afresh. The glare's primitives carry the scene
// and the copy's colour in composite. GT4_FOLD_SCENE=0: never, 2: every other second.
bool SameGrids(uint32_t scene, uint32_t display);
void FoldScene(hal::GsFrame& f)
{
    static const int mode = getenv("GT4_FOLD_SCENE") ? atoi(getenv("GT4_FOLD_SCENE")) : 1;
    if (!mode || (mode == 2 && (int(hal::GameSeconds()) & 1)) || GetSettings().frameInterpolation || GetSettings().ssLighting)
        return;
    std::vector<hal::GsPrim>& v = f.prims;
    const auto no = [&](int why, size_t at) { static const bool log = getenv("GT4_DROP_LOG") != nullptr; static int told = 0; if (log && hal::GameSeconds() > 10 && told++ < 30) Log("foldscene: not, %d at %zu of %zu (view %d)", why, at, f.prims.size(), int(f.view)); };
    const auto fbpOf = [](const hal::GsPrim& p) { return uint32_t(p.frame & 0x1FF) * 32; };
    const auto dyOf = [&](const hal::GsPrim& p) { return (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f; }; // (PrimVertices)
    size_t g = 0;
    while (g < v.size() && !(v[g].type == 6 && v[g].darken && v[g].composite.scene < 0))
        g++;
    if (g == v.size())
        return;
    const uint32_t scene = fbpOf(v[g]);
    size_t gEnd = g;
    while (gEnd < v.size() && v[gEnd].type == 6 && v[gEnd].darken && v[gEnd].composite == v[g].composite && v[gEnd].frame == v[g].frame)
        gEnd++;
    size_t c = gEnd;
    const auto reads = [](const hal::GsPrim& p, uint32_t b) { return (((p.prim >> 4) & 1) && uint32_t(p.fbTex) == b && ((p.tex0 >> 20) & 0x30) != 0x30) || uint32_t(p.memIdxFbp) == b || uint32_t(p.memClutFbp) == b; };
    while (c < v.size() && (v[c].type == kDeadPrim || (!reads(v[c], scene) && fbpOf(v[c]) != scene)))
        c++;
    if (c == v.size() || v[c].type != 6 || uint32_t(v[c].fbTex) != scene || v[c].memPal < 0 || ((v[c].prim >> 5) & 3) || (v[c].test & 0x4001) || !((v[c].zbuf >> 32) & 1) || ((v[c].tex0 >> 35) & 3) != 0 ||
        ((v[c].frame >> 24) & 0xF) != 1 || (v[c].frame >> 32) || fbpOf(v[c]) == scene)
        return no(1, c);
    size_t cEnd = c;
    float box[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, area = 0;
    for (; cEnd < v.size() && v[cEnd].type == 6 && v[cEnd].frame == v[c].frame && uint32_t(v[cEnd].fbTex) == scene && v[cEnd].memPal == v[c].memPal && v[cEnd].prim == v[c].prim; cEnd++)
    {
        const hal::GsPrim& p = v[cEnd];
        const float dy = dyOf(p), tw = float(1u << ((p.tex0 >> 26) & 0xF)), th = float(1u << ((p.tex0 >> 30) & 0xF));
        for (int n = 0; n < 2; n++)
        {
            // (texel under pixel: straight across, two lines to one)
            const bool fst = (p.prim >> 8) & 1; // (UVs: texels already)
            const float q = !fst && p.v[n].q ? p.v[n].q : 1.0f, u = p.v[n].s * (fst ? 1.0f : tw) / q, w = p.v[n].t * (fst ? 1.0f : th) / q;
            if (std::fabs(u - (p.v[n].x + 0.5f)) > 0.02f || std::fabs(w - 2.0f * (p.v[n].y + 0.5f + dy)) > 0.02f || (p.v[n].rgba & 0xFFFFFF) != (v[c].v[1].rgba & 0xFFFFFF))
            {
                if (static int told = 0; told++ < 2)
                    Log("gs renderer: the scene's copy not folded: texel %.3f,%.3f at pixel %.3f,%.3f (dy %.3f)", u, w, p.v[n].x, p.v[n].y, dy);
                return no(2, c);
            }
            box[0] = std::min(box[0], p.v[n].x), box[1] = std::min(box[1], p.v[n].y + dy), box[2] = std::max(box[2], p.v[n].x), box[3] = std::max(box[3], p.v[n].y + dy);
        }
        area += (p.v[1].x - p.v[0].x) * (p.v[1].y - p.v[0].y);
    }
    for (size_t k = cEnd; k < v.size(); k++) // (the scene read again, or drawn on)
        if (v[k].type != kDeadPrim && (reads(v[k], scene) || fbpOf(v[k]) == scene))
            return no(3, c);
    const uint32_t display = fbpOf(v[c]);
    for (const hal::GsPrim& p : v)
        if (p.memIdxFbp == int(scene) || p.memClutFbp == int(scene) || p.memIdxFbp == int(display) || p.memClutFbp == int(display))
            return no(4, c); // (whole samples then: not pixel for pixel)
    float gb[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, gArea = 0;
    for (size_t k = g; k < gEnd; k++)
    {
        const float dy = dyOf(v[k]);
        for (int n = 0; n < 2; n++)
            gb[0] = std::min(gb[0], v[k].v[n].x), gb[1] = std::min(gb[1], v[k].v[n].y + dy), gb[2] = std::max(gb[2], v[k].v[n].x), gb[3] = std::max(gb[3], v[k].v[n].y + dy);
        gArea += (v[k].v[1].x - v[k].v[0].x) * (v[k].v[1].y - v[k].v[0].y);
    }
    const auto line = [](float y) { return (y + 0.5f) * 0.5f - 0.5f; }; // a scene line's place in the display buffer
    if (std::fabs(gb[0] - box[0]) > 0.01f || std::fabs(line(gb[1]) - box[1]) > 0.01f || std::fabs(gb[2] - box[2]) > 0.01f || std::fabs(line(gb[3]) - box[3]) > 0.01f ||
        std::fabs(area - (box[2] - box[0]) * (box[3] - box[1])) > 1.0f || std::fabs(gArea - (gb[2] - gb[0]) * (gb[3] - gb[1])) > 1.0f || !SameGrids(scene, display))
        return no(5, c);
    static std::vector<hal::GsPrim> moved;
    moved.assign(v.begin() + ptrdiff_t(g), v.begin() + ptrdiff_t(gEnd));
    const hal::GsPrim to = v[c];
    for (hal::GsPrim& p : moved)
    {
        const float dy = dyOf(p), dt = dyOf(to);
        for (int n = 0; n < 2; n++)
            p.v[n].y = line(p.v[n].y + dy) - dt;
        p.frame = to.frame, p.zbuf = to.zbuf, p.xyoffset = to.xyoffset, p.scissor = to.scissor, p.test = to.test, p.memPal = to.memPal;
        p.composite.scene = int16_t(scene), p.composite.rgb = to.v[1].rgba & 0xFFFFFF;
    }
    // the copy's place taken by the glare's draw, the glare's own left out
    for (size_t k = g; k < gEnd; k++)
        v[k].type = kDeadPrim;
    const size_t n = std::min(moved.size(), cEnd - c);
    std::copy(moved.begin(), moved.begin() + ptrdiff_t(n), v.begin() + ptrdiff_t(c));
    if (n < moved.size())
        v.insert(v.begin() + ptrdiff_t(c + n), moved.begin() + ptrdiff_t(n), moved.end());
    for (size_t k = c + n; k < cEnd; k++)
        v[k].type = kDeadPrim;
    static bool told = false;
    if (!std::exchange(told, true))
        Log("gs renderer: the glare, the darkening and the colour curves in the one pass that puts the scene (FBP %u) into the display buffer", scene);
}

// The curves below come straight after the draw that puts the finished scene into the display buffer: that draw
// can send its colours through them itself (the pixel shader's IS_CURVED), and the eleven full-screen passes of
// the tiles are gone. Only as GT4 does it in a race: the whole picture, each channel its own curve of one CLUT,
// nothing in between but the flicker filter's second pass (left out anyway with deflicker off), and nothing
// reading the tiles' buffer after. Returns the primitives taken out before `at` (+ 1; 0: not folded).
// GT4_CURVES=0: never, 2: every other second.
// (present: the tiles that are there, fewer than `tiles` when only the first came (TileSets); box: then what they all cover.
// told, when asked for: what a fold went by)
struct FoldedTiles { size_t tiles = 0, nIn = 0, nOut = 0; uint32_t picture = 0, buffer = 0; float box[4] = {}; uint64_t number = 0; unsigned count = 0; } g_folded;
size_t FoldCurves(hal::GsFrame& f, size_t at, size_t tiles, size_t nIn, size_t nOut, uint32_t picture, uint32_t buffer, size_t present = 0, const float* covers = nullptr)
{
    if (!present)
        present = tiles;
    static const int mode = getenv("GT4_CURVES") ? atoi(getenv("GT4_CURVES")) : 1;
    if (!mode || (mode == 2 && (int(hal::GameSeconds()) & 1)) || GetSettings().deflicker)
        return 0;
    std::vector<hal::GsPrim>& v = f.prims; const auto why = [&](int k) { static int told = 0; if (told < 12) told++, Log("gs renderer: colour curves not folded: %d (%zu tiles, in %zu out %zu, picture %u)", k, tiles, nIn, nOut, picture); return size_t(0); };
    const size_t n = nIn + nOut, end = at + present * n;
    if (nIn % 3 || nIn < 3)
        return why(1);
    // red, blue, green: which byte of the pixel each third reads, and where it writes (its one channel, alone)
    const size_t third = nIn / 3;
    const hal::GsPrim &r = v[at], &b = v[at + third], &g = v[at + 2 * third];
    const auto rgb = [](const hal::GsPrim& p) { return p.v[1].rgba & 0xFFFFFF; };
    const auto samePal = [&](int k) {
        if (k == r.memPal || k < 0 || r.memPal < 0)
            return k == r.memPal;
        const hal::GsTexture &x = *f.textures[size_t(r.memPal)], &y = *f.textures[size_t(k)];
        return &x == &y || (x.hash && x.hash == y.hash && x.w == y.w && x.h == y.h);
    };
    if (rgb(r) != 0x80 || rgb(b) != 0x800000 || rgb(g) != 0x8000 || r.memPal < 0 || !samePal(b.memPal) || !samePal(g.memPal))
        return why(2);
    for (size_t t = 0; t < present; t++) // (one CLUT for them all)
        if (!samePal(v[at + t * n].memPal))
            return why(3);
    const auto box = [&](size_t a, size_t e, size_t step, size_t from, float* o) {
        o[0] = o[1] = 1e9f, o[2] = o[3] = -1e9f;
        for (size_t k = a; k < e; k++)
            if (step == 0 || (k - a) % step >= from)
                for (int c = 0; c < 2; c++)
                    o[0] = std::min(o[0], v[k].v[c].x), o[1] = std::min(o[1], v[k].v[c].y), o[2] = std::max(o[2], v[k].v[c].x), o[3] = std::max(o[3], v[k].v[c].y);
    };
    const auto readLater = [&] { // the tiles' buffer, after them
        for (size_t k = end; k < v.size(); k++)
        {
            if (uint32_t(v[k].frame & 0x1FF) * 32 == buffer && v[k].type == 6 && v[k].fbTex < 0)
                break;
            if (v[k].fbTex == int(buffer) || v[k].memIdxFbp == int(buffer) || v[k].memClutFbp == int(buffer))
                return true;
        }
        return false;
    };
    // Something was drawn over the scene's copy (a wet track's spray, a night track's lights): the curves go over all of the
    // picture then, as one pass of their own in place of the tiles (kCurvePass). GT4_CURVE_PASS=0: the tiles, 2: every
    // other second.
    const auto pass = [&](int k) -> size_t {
        static const int on = getenv("GT4_CURVE_PASS") ? atoi(getenv("GT4_CURVE_PASS")) : 1;
        float c[4];
        if (covers)
            memcpy(c, covers, sizeof c);
        else
            box(at, end, n, nIn, c);
        if (!on || (on == 2 && (int(hal::GameSeconds()) & 1)) || GetSettings().frameInterpolation || float(tiles) * 2048.0f != (c[2] - c[0]) * (c[3] - c[1]) || readLater() || (uint32_t(v[at + nIn].frame >> 32) & 0xFFFFFF))
            return why(k);
        hal::GsPrim p = v[at + nIn];
        p.type = kCurvePass, p.count = 2, p.prim = (p.prim & ~0x7F7u) | 0x16, p.test = 0, p.zbuf |= 1ull << 32;
        p.tex = p.memIdx = p.memIdxFbp = p.memClutFbp = -1, p.memIdxFbw = p.memClutFbw = 0, p.fbTex = int(picture), p.memPal = r.memPal;
        p.v[0].x = c[0], p.v[0].y = c[1], p.v[1].x = c[2], p.v[1].y = c[3];
        g_folded = { tiles, nIn, nOut, picture, buffer, { c[0], c[1], c[2], c[3] }, g_r.number, g_folded.count + 1 };
        v[at] = p;
        if (present < tiles)
            for (size_t d = at + 1; d < end; d++)
                v[d].type = kDeadPrim;
        else
            v.erase(v.begin() + ptrdiff_t(at + 1), v.begin() + ptrdiff_t(end));
        static bool toldPass = false;
        if (!toldPass)
            toldPass = true, Log("gs renderer: the colour curves (FBP %u through %u, %zu tiles) as one pass over the picture", picture, buffer, tiles);
        return 1;
    };
    // the picture's own draw before them
    const auto runBefore = [&](size_t e) {
        size_t a = e;
        while (a > 0 && uint32_t(v[a - 1].frame & 0x1FF) * 32 == picture && v[a - 1].type == 6 && v[a - 1].fbTex >= 0 && v[a - 1].alpha == v[e - 1].alpha && v[a - 1].prim == v[e - 1].prim &&
               v[a - 1].fbTex == v[e - 1].fbTex && v[a - 1].frame == v[e - 1].frame)
            a--;
        return a;
    };
    size_t drawEnd = at, draw = runBefore(drawEnd);
    if (draw < drawEnd && ((v[draw].prim >> 6) & 1))
    {
        if (v[draw].alpha != 0x4000000064ull)
            return pass(4);
        drawEnd = draw, draw = runBefore(drawEnd);
    }
    if (draw == drawEnd || ((v[draw].prim >> 6) & 1) || !((v[draw].prim >> 4) & 1) || uint32_t(v[draw].fbTex) == picture || (v[draw].test & 0x4001) || !((v[draw].zbuf >> 32) & 1))
        return pass(5);
    // both over the same rectangle
    float d[4], c[4];
    box(draw, drawEnd, 0, 0, d), box(at, end, n, nIn, c);
    if (covers)
        memcpy(c, covers, sizeof c);
    if (std::fabs(d[0] - c[0]) > 0.75f || std::fabs(d[1] - c[1]) > 0.75f || std::fabs(d[2] - c[2]) > 0.75f || std::fabs(d[3] - c[3]) > 0.75f || float(tiles) * 2048.0f != (c[2] - c[0]) * (c[3] - c[1]))
        return pass(6);
    if (readLater())
        return why(7);
    const int pal = r.memPal;
    for (size_t k = draw; k < drawEnd; k++)
        v[k].memPal = pal; // (a CLUT without 8-bit reads, GsPrim::Mem: the curves)
    g_folded = { tiles, nIn, nOut, picture, buffer, { c[0], c[1], c[2], c[3] }, g_r.number, g_folded.count + 1 };
    const size_t cut = at - drawEnd;
    if (present < tiles)
        for (size_t k = drawEnd; k < end; k++)
            v[k].type = kDeadPrim;
    else
        v.erase(v.begin() + ptrdiff_t(drawEnd), v.begin() + ptrdiff_t(end));
    static bool told = false;
    if (!told)
        told = true, Log("gs renderer: the colour curves (FBP %u through %u, %zu tiles) applied by the scene's own copy", picture, buffer, tiles);
    return cut + 1;
}
// GT4's colour curves are drawn tile by tile: a 64 x 32 tile of the picture (a page of GS memory) has its
// channels, read as 8-bit indices through the curve's CLUT, written side by side into a page-sized buffer (three
// runs of sprites), and is then written back from there (eight strips, the buffer their CLUT); the next tile does
// the same through the same buffer. Seventy tiles a race picture, the GPU finishing each half before the other
// starts and each strip a draw of its own: 770 draws and 140 waits, a third of the picture's GPU time.
// A tile reads and writes its own page of the picture only, so here each gets a page of the buffer to itself and
// the halves go together: all tiles' first run, the second, ... (eleven draws, two waits), the same texels read
// and written. Which tile a sprite is of goes with it as a page number (tilePage; the shader's g_page).
// The last tile takes the buffer's first page, where the game's own order leaves it.
void BatchTiles(hal::GsFrame& f);
// The sets of tiles a picture came with (hal::GsTileSet): one seen for the first time is kept, and once its picture has
// been drawn without the tiles (FoldCurves) a few times the GS side is told; from then on the first tile comes alone, and is
// folded by what was found about the whole set. Where that does not go (a picture put together differently), the others
// are made from the ones kept, and all is as if they had come.
void TileSets(hal::GsFrame& f)
{
    struct Kept { std::vector<hal::GsPrim> prims; FoldedTiles how; unsigned folded = 0; };
    static std::map<uint64_t, Kept> kept;
    std::vector<hal::GsPrim>& v = f.prims;
    static const bool plain = (!getenv("GT4_TILES") || atoi(getenv("GT4_TILES")) == 1) && (!getenv("GT4_CURVES") || atoi(getenv("GT4_CURVES")) == 1);
    for (size_t s = f.tileSets.size(); s-- > 0;)
    {
        const hal::GsTileSet& t = f.tileSets[s];
        if (!t.first || t.end > v.size() || t.begin >= t.end)
            continue;
        const auto k = kept.find(t.hash);
        if (k == kept.end() || k->second.prims.size() != size_t(t.end - t.begin) * t.count)
        {
            static int told = 0;
            if (told < 5)
                told++, Log("gs renderer: the colour curves' other tiles are not there (%u of %u)", t.end - t.begin, t.count);
            continue;
        }
        const Kept& whole = k->second;
        const FoldedTiles& h = whole.how;
        const size_t n = t.end - t.begin;
        // (the buffers may be elsewhere now; all else about the first tile is as it was)
        bool alike = h.nIn + h.nOut == n;
        for (size_t p = 0; p < n && alike; p++)
        {
            const hal::GsPrim &a = whole.prims[p], &b = v[t.begin + p];
            alike = a.type == b.type && a.prim == b.prim && a.count == b.count && a.tex1 == b.tex1 && a.clamp == b.clamp && a.alpha == b.alpha && a.test == b.test && ((a.frame ^ b.frame) & ~0x1FFull) == 0 && a.scissor == b.scissor &&
                    a.texa == b.texa && a.v[0].x == b.v[0].x && a.v[0].y == b.v[0].y && a.v[1].x == b.v[1].x && a.v[1].y == b.v[1].y && (a.memIdxFbp >= 0) == (b.memIdxFbp >= 0) && (a.memClutFbp >= 0) == (b.memClutFbp >= 0) &&
                    a.memIdxFbw == b.memIdxFbw && a.memClutFbw == b.memClutFbw && (a.memPal >= 0) == (b.memPal >= 0);
        }
        const uint32_t picture = alike ? uint32_t(v[t.begin].memIdxFbp) : 0, buffer = uint32_t(v[t.begin].frame & 0x1FF) * 32;
        alike = alike && v[t.begin].memIdxFbp >= 0 && uint32_t(v[t.begin].tex0 & 0x3FFF) - picture == uint32_t(whole.prims[0].tex0 & 0x3FFF) - h.picture && uint32_t(v[t.begin + h.nIn].frame & 0x1FF) * 32 == picture;
        static const bool make = getenv("GT4_TILE_SETS") && atoi(getenv("GT4_TILE_SETS")) == 2; // (to check the making of them)
        static const bool turns = getenv("GT4_TILE_SETS") && atoi(getenv("GT4_TILE_SETS")) == 4;
        if (plain && alike && !make && !(turns && (int(hal::GameSeconds()) & 1)) && FoldCurves(f, t.begin, h.tiles, h.nIn, h.nOut, picture, buffer, 1, h.box))
            continue;
        std::vector<hal::GsPrim> rest(whole.prims.begin() + ptrdiff_t(n), whole.prims.end());
        for (size_t p = 0; p < rest.size(); p++)
        {
            // (the first tile's draw of now, at the kept one's place in the picture)
            const hal::GsPrim was = rest[p], &first = whole.prims[p % n];
            hal::GsPrim& q = rest[p];
            q = v[t.begin + p % n];
            for (int c = 0; c < 2; c++)
                q.v[c].x += was.v[c].x - first.v[c].x, q.v[c].y += was.v[c].y - first.v[c].y, q.v[c].s = was.v[c].s, q.v[c].t = was.v[c].t;
            q.tex0 = (q.tex0 & ~0x3FFFull) | ((q.tex0 + (was.tex0 & 0x3FFF) - (first.tex0 & 0x3FFF)) & 0x3FFF);
        }
        v.insert(v.begin() + ptrdiff_t(t.end), rest.begin(), rest.end());
        static int told = 0;
        if (told < 5)
            told++, Log("gs renderer: the colour curves' other %zu tiles made from the ones kept", t.count - size_t(1));
    }
    // (a picture with one whole set of them)
    const hal::GsTileSet* set = plain && f.tileSets.size() == 1 && !f.tileSets[0].first ? &f.tileSets[0] : nullptr;
    const unsigned before = g_folded.count;
    static std::vector<hal::GsPrim> copy;
    if (set && set->end <= v.size() && set->begin < set->end && (set->end - set->begin) % set->count == 0)
    {
        if (kept.size() >= 16) // (about 1 MB each, never let go: one the GS side was told of must stay. A race has one or two)
            set = nullptr;
        else if (!kept.count(set->hash))
            copy.assign(v.begin() + set->begin, v.begin() + set->end);
    }
    else
        set = nullptr;
    BatchTiles(f);
    if (set && g_folded.count == before + 1 && g_folded.tiles == set->count && (g_folded.nIn + g_folded.nOut) * g_folded.tiles == set->end - set->begin)
    {
        Kept& k = kept[set->hash];
        if (k.prims.empty())
            k.prims = std::move(copy), copy.clear(), k.how = g_folded; // (both of the one picture: its buffers are in them)
        if (++k.folded == 3)
            hal::TilesLearned(set->hash), Log("gs renderer: the colour curves' tiles known (%016llX): the first will do", (unsigned long long)set->hash);
    }
}
void BatchTiles(hal::GsFrame& f)
{
    static const int mode = getenv("GT4_TILES") ? atoi(getenv("GT4_TILES")) : 1; // 0: off; 2: off every other second (tests)
    if (!mode || (mode == 2 && (int(hal::GameSeconds()) & 1)))
        return;
    std::vector<hal::GsPrim>& v = f.prims;
    const auto fbpOf = [](const hal::GsPrim& p) { return uint32_t(p.frame & 0x1FF) * 32; };
    // the first half's sprites: indices from a target, the CLUT from local memory, into another buffer
    const auto isIn = [&](const hal::GsPrim& p) { return p.type == 6 && p.count == 2 && p.memIdxFbp >= 0 && p.memClutFbp < 0 && uint32_t(p.memIdxFbp) != fbpOf(p); };
    const auto same = [](const hal::GsPrim& a, const hal::GsPrim& b, uint64_t tex0Mask) {
        return ((a.tex0 ^ b.tex0) & tex0Mask) == 0 && a.prim == b.prim && a.type == b.type && a.count == b.count && a.tex1 == b.tex1 && a.clamp == b.clamp && a.alpha == b.alpha && a.test == b.test &&
               a.frame == b.frame && a.zbuf == b.zbuf && a.scissor == b.scissor && a.texa == b.texa && a.fogcol == b.fogcol && a.xyoffset == b.xyoffset && a.regBits == b.regBits && a.memIdxFbp == b.memIdxFbp &&
               a.memClutFbp == b.memClutFbp && a.memIdxFbw == b.memIdxFbw && a.memClutFbw == b.memClutFbw;
    };
    const auto sameTexture = [&](int a, int b) {
        if (a == b)
            return true;
        if (a < 0 || b < 0)
            return false;
        const hal::GsTexture &x = *f.textures[size_t(a)], &y = *f.textures[size_t(b)];
        return &x == &y || (x.hash && x.hash == y.hash && x.w == y.w && x.h == y.h);
    };
    const auto inside = [](const hal::GsPrim& p, float x0, float y0, float x1, float y1) {
        for (int n = 0; n < 2; n++)
            if (p.v[n].x < x0 || p.v[n].x > x1 || p.v[n].y < y0 || p.v[n].y > y1)
                return false;
        return true;
    };
    constexpr uint64_t kTbp = 0x3FFF, kAll = ~0ull;
    static std::vector<uint32_t> pages;
    static std::vector<hal::GsPrim> out;
    for (size_t i = 0; i < v.size(); i++)
    {
        if (!isIn(v[i]))
            continue;
        const hal::GsPrim& p0 = v[i];
        const uint32_t buffer = fbpOf(p0), picture = uint32_t(p0.memIdxFbp), bufferW = uint32_t(p0.frame >> 16) & 0x3F;
        // a tile: nIn sprites in, nOut out
        size_t nIn = 0, nOut = 0;
        while (i + nIn < v.size() && isIn(v[i + nIn]) && fbpOf(v[i + nIn]) == buffer && uint32_t(v[i + nIn].memIdxFbp) == picture && (v[i + nIn].tex0 & kTbp) == (p0.tex0 & kTbp))
            nIn++;
        const auto isOut = [&](const hal::GsPrim& p) { return p.type == 6 && p.count == 2 && p.memIdxFbp < 0 && p.memClutFbp >= 0 && uint32_t(p.memClutFbp) == buffer && fbpOf(p) == picture; };
        while (i + nIn + nOut < v.size() && isOut(v[i + nIn + nOut]))
            nOut++;
        const size_t n = nIn + nOut;
        const uint32_t pictureW = nOut ? uint32_t(v[i + nIn].frame >> 16) & 0x3F : 0;
        size_t tiles = 0;
        pages.clear();
        if (nIn >= 1 && nOut >= 1 && n <= 256 && bufferW && pictureW && p0.memIdxFbw == pictureW && v[i + nIn].memClutFbw == bufferW && !((p0.prim >> 6) & 1))
            for (size_t at = i; at + n <= v.size() && tiles < 128; at += n, tiles++)
            {
                const uint32_t off = uint32_t(v[at].tex0 & kTbp) - picture, page = off / 32;
                if (uint32_t(v[at].tex0 & kTbp) < picture || off % 32 || page >= 512 || std::find(pages.begin(), pages.end(), page) != pages.end())
                    break;
                const float px = float(page % pictureW * 64), py = float(page / pictureW * 32);
                bool ok = true;
                for (size_t k = 0; k < n && ok; k++)
                {
                    const hal::GsPrim &a = v[i + k], &b = v[at + k];
                    const uint32_t test = uint32_t(b.test);
                    // (nothing that depends on depth or on the target as it was)
                    ok = ((b.zbuf >> 32) & 1) && (!((test >> 16) & 1) || ((test >> 17) & 3) == 1) && !((test >> 14) & 1) && b.tilePage == 0;
                    if (!ok)
                        break;
                    if (k < nIn)
                        ok = isIn(b) && same(a, b, ~kTbp) && (b.tex0 & kTbp) == (v[at].tex0 & kTbp) && sameTexture(a.memPal, b.memPal) && ((b.tex0 >> 20) & 0x3F) == 0x13 && ((b.tex0 >> 14) & 0x3F) == 2 &&
                             ((b.tex0 >> 26) & 0xF) <= 7 && ((b.tex0 >> 30) & 0xF) <= 6 && ((b.clamp >> 2) & 3) == 0 && ((b.clamp & 3) == 0 || (b.clamp & 3) == 3) && inside(b, 0, 0, 64, 32);
                    else
                    {
                        const uint32_t cbp = uint32_t((b.tex0 >> 37) & 0x3FFF);
                        ok = isOut(b) && same(a, b, kAll) && sameTexture(a.memIdx, b.memIdx) && cbp >= buffer && cbp + 4 <= buffer + 32 && !((b.prim >> 6) & 1) && inside(b, px, py, px + 64, py + 32);
                    }
                }
                if (!ok)
                    break;
                pages.push_back(page);
            }
        if (tiles < 2)
        {
            i += nIn ? nIn - 1 : 0;
            continue;
        }
        if (const size_t cut = FoldCurves(f, i, tiles, nIn, nOut, picture, buffer))
        {
            i -= cut; // (the tiles are gone, and the flicker filter's pass before them)
            continue;
        }
        // run by run (GsPrims alike one after the other), each with every tile's sprites
        out.clear();
        const auto alike = [&](const hal::GsPrim& a, const hal::GsPrim& b) { return same(a, b, kAll) && a.memIdx == b.memIdx && a.memPal == b.memPal; };
        for (size_t from = 0; from < n;)
        {
            size_t to = from + 1;
            while (to < n && to != nIn && alike(v[i + from], v[i + to]))
                to++;
            for (size_t t = 0; t < tiles; t++)
            {
                const uint32_t place = uint32_t(tiles - 1 - t);
                for (size_t k = from; k < to; k++)
                {
                    hal::GsPrim p = v[i + t * n + k];
                    p.memIdx = v[i + from].memIdx, p.memPal = v[i + from].memPal;
                    if (k < nIn)
                    {
                        p.tex0 = (p.tex0 & ~kTbp) | picture;
                        p.tilePage = uint16_t(pages[t]);
                        for (int c = 0; c < 2; c++)
                            p.v[c].x += float(place % bufferW * 64), p.v[c].y += float(place / bufferW * 32);
                    }
                    else
                        p.tilePage = uint16_t(place);
                    out.push_back(p);
                }
            }
            from = to;
        }
        std::copy(out.begin(), out.end(), v.begin() + ptrdiff_t(i));
        static bool told = false;
        if (!told)
            told = true, Log("gs renderer: the colour curves' %zu tiles (FBP %u through %u, %zu sprites each) drawn together", tiles, picture, buffer, n);
        i += tiles * n - 1;
    }
}
