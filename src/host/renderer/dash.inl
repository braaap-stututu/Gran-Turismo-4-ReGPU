// The cockpit view's dashboard (host/cockpit_dash.h) put among the picture's shapes, right after the car's own: its parts as
// native shapes of our own meshes, which lie in the mesh buffer after GT4's and the livery's (kDashAt).
void CockpitDash(hal::GsFrame& f)
{
    g_insideFor = nullptr;
    if (!SeatViewShown() || !g_meshRing)
        return;
    InsideCar(f);
    g_insideFor = &f; // (DrawPicture need not look again)
    if (g_insideRun.empty() || SeatLooksBack())
        return;
    // a solid piece of the car that is tested and written as depth goes: ours are drawn as it is
    size_t like = SIZE_MAX;
    for (const size_t k : g_insideRun)
        if (const hal::GsPrim& p = f.prims[k]; InsideOf(p.shapeIndex) == 2 && !((p.prim >> 6) & 1) && ((p.test >> 16) & 7) == 5 && !((p.zbuf >> 32) & 1) && f.shapes[p.shapeIndex].light != 7)
        {
            like = k;
            break;
        }
    if (like == SIZE_MAX)
        return;
    static std::vector<dash::Part> parts;
    bool turned = false;
    dash::Parts(parts, g_insideEye, g_insideBright, turned);
    if (parts.empty())
        return;
    const hal::GsPrim base = f.prims[like];
    const native::ShapeDraw car = f.shapes[base.shapeIndex];
    // Depths: all of it nearer than anything of the car's (its blank shell lies just here), yet in its own order: a depth
    // falls with 1 / w, so this is one more plane for the matrix' z column
    const unsigned zpsm = unsigned((base.zbuf >> 24) & 0xF);
    const double zmax = zpsm == 0 ? 4294967295.0 : zpsm == 1 ? 16777215.0 : 65535.0;
    const double metre = g_insideUnit * std::sqrt(double(car.k[0][3]) * car.k[0][3] + double(car.k[1][3]) * car.k[1][3] + double(car.k[2][3]) * car.k[2][3]); // w's
    if (!(metre > 0) || car.k[4][2] == 0)
        return;
    const float za = float((zmax * 0.94 - car.k[5][2]) / car.k[4][2]), zb = float(zmax * 0.05 * 0.15 * metre / car.k[4][2]); // (up to 0.99 at 15 cm)
    static std::vector<int> pictures; // each part's in the frame's textures
    pictures.assign(64, -1);
    static std::vector<hal::GsPrim> prims;
    prims.clear();
    const float side = turned ? -1.0f : 1.0f;
    for (const dash::Part& p : parts)
    {
        native::ShapeDraw s = car;
        // the part's space to the car's units, then the car's matrix
        for (int c = 0; c < 4; c++)
        {
            for (int i = 0; i < 4; i++)
                s.k[i][c] = g_insideUnit * (side * p.at[0][i] * car.k[0][c] + p.at[1][i] * car.k[1][c] + side * p.at[2][i] * car.k[2][c]) + (i == 3 ? car.k[3][c] : 0);
        }
        for (int i = 0; i < 4; i++)
            s.k[i][2] = za * s.k[i][3] + (i == 3 ? zb : 0);
        s.k[6][0] = s.k[6][1] = s.k[6][2] = 3.0e37f; // (the limits: none)
        for (int i = 7; i < 23; i++)
            s.k[i][0] = s.k[i][1] = s.k[i][2] = s.k[i][3] = 0;
        if (p.own > 0)
        {
            s.light = 7; // (its colour times the first row, at most the second)
            for (int c = 0; c < 3; c++)
                s.k[7][c] = p.own, s.k[8][c] = 255;
            s.k[7][3] = 1, s.k[8][3] = 255;
        }
        else
        {
            // light through the windscreen from above, a little of it back from behind the driver, and its shine
            static const double way[3][3] = { { 0.18, 0.80, -0.57 }, { -0.25, 0.35, 0.90 }, { 0.10, 0.78, 0.62 } };
            s.light = 2;
            const double size = std::sqrt(double(p.at[0][0]) * p.at[0][0] + double(p.at[1][0]) * p.at[1][0] + double(p.at[2][0]) * p.at[2][0]);
            for (int n = 0; n < 3; n++)
                for (int i = 0; i < 3; i++)
                    s.k[7 + i][n] = float((p.at[0][i] * way[n][0] + p.at[1][i] * way[n][1] + p.at[2][i] * way[n][2]) / size);
            for (int c = 0; c < 3; c++)
                s.k[10][c] = p.dark[c], s.k[11][c] = p.key[c], s.k[12][c] = p.fill[c], s.k[13][c] = p.shine[c], s.k[15][c] = 255;
            s.k[10][3] = 128, s.k[15][3] = 255;
        }
        s.pre = 0, s.cull = 0, s.clips = 0, s.pad = kOursMark, s.alphaMin = 128, s.mix = 0;
        s.mesh = kDashAt + p.mesh, s.index = (kDashAt + p.index) / 2, s.indices = p.indices, s.verts = uint16_t(p.verts);
        s.z = s.q = 0;
        hal::GsPrim q = base;
        q.shapeIndex = uint32_t(f.shapes.size());
        q.prim &= ~0x70u; // (no texture, fog or blending)
        q.tex = q.fbTex = q.memIdx = q.memPal = q.memIdxFbp = q.memClutFbp = q.pack = -1;
        if (p.picture >= 0)
        {
            if (size_t(p.picture) >= pictures.size())
                continue;
            int& at = pictures[size_t(p.picture)];
            if (at < 0)
            {
                const auto t = dash::Picture(p.picture);
                if (!t)
                    continue;
                at = int(f.textures.size()), f.textures.push_back(t);
            }
            q.prim |= 0x10, q.tex = at;
            const hal::GsTexture& t = *f.textures[size_t(q.tex)];
            // (32-bit, the colours multiplied, its alpha used; smooth, not repeated)
            q.tex0 = (q.tex0 & 0x3FFFull) | 16ull << 14 | uint64_t(std::bit_width(t.w - 1)) << 26 | uint64_t(std::bit_width(t.h - 1)) << 30 | 1ull << 34;
            q.tex1 = 1ull << 5 | 1ull << 6, q.clamp = p.repeat ? 0 : 5;
        }
        q.test = 5ull << 16; // (depth: as near or nearer)
        if (p.blend)
            q.prim |= 0x40, q.alpha = 0x44, q.test |= 1 | 5 << 1 | 6 << 4; // (over what is there by its alpha; nothing at all where it is clear)
        else if (p.cut)
            q.test |= 1 | 5 << 1 | 64 << 4;
        q.v[0].x = q.v[0].y = 0, q.v[1].x = float(((q.scissor >> 16) & 0x7FF) + 1), q.v[1].y = float(((q.scissor >> 48) & 0x7FF) + 1);
        s.box[0] = s.box[1] = 0, s.box[2] = s.box[3] = 4096;
        f.shapes.push_back(s), prims.push_back(q);
    }
    g_insideSkip.resize(f.shapes.size(), 0);
    f.prims.insert(f.prims.begin() + ptrdiff_t(*std::max_element(g_insideRun.begin(), g_insideRun.end())) + 1, prims.begin(), prims.end());
}
