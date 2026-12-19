// Ultrawide (src/hal/ultrawide.h): a race picture whose projection was widened is shown across the whole
// window, so what is drawn over the world in the shown buffer (the HUD, the pause menu, messages) is
// squeezed back by the same factor into the middle 16:9. Left as they are: the world's own buffers, the
// passes that read a frame buffer back (the composite of the world into the shown buffer, the colour
// passes' tiles), 3D drawn there (light flares: a perspective Q) and anything across the whole width (a
// fade, a clear, a vignette: a primitive, or a VU1 batch as a whole). A small buffer the HUD is put together
// in first (the tyre display's) is HUD too: only plain sprites were drawn into it.
void UltrawideHud(hal::GsFrame& f)
{
    float k = 1.0f;
    g_r.wide = UltrawidePicture(k);
    if (!g_r.wide)
        return;
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, dw = uint32_t((display >> 32) & 0xFFF) + 1;
    float w = float(dw) / float(magh);
    if (w < 64 || w > 1024)
        w = 640;
    const float x0 = float((f.displayFb >> 32) & 0x7FF), c = x0 + w * 0.5f;
    // a VU1 batch's extent as a whole: an overlay over the whole screen made of many pieces (the menus'
    // and replays' vignette, a ring of triangles reaching past every edge) stays as wide as the window
    static std::unordered_map<uint64_t, std::pair<float, float>> extent;
    extent.clear();
    for (const hal::GsPrim& p : f.prims)
        if (p.batch && uint32_t(p.frame & 0x1FF) * 32 == fbp)
        {
            auto [it, fresh] = extent.try_emplace(p.batch, p.v[0].x, p.v[0].x);
            for (int n = 0; n < p.count; n++)
                it->second.first = std::min(it->second.first, p.v[n].x), it->second.second = std::max(it->second.second, p.v[n].x);
        }
    // a fill of the whole screen (a replay's fade) is sprites side by side, 64 pixels wide each: the
    // last of those that together reach from edge to edge
    size_t across = 0;
    // by FBP, what was last drawn there: 1 sprites of the game's own textures, 2 anything else. Kept from earlier frames for
    // a buffer this frame leaves alone: the tyre display's is redrawn only every few pictures, and on the others its copy
    // onto the screen was not taken for HUD, so it jumped between its squeezed place and its 16:9 one (a flicker).
    static uint8_t drawn[512]{};
    bool seen[512]{}; // (drawn into this frame: its kind starts again)
    const auto fill = [&](const hal::GsPrim& p) {
        return p.type == 6 && p.count == 2 && !((p.prim >> 4) & 1) && uint32_t(p.frame & 0x1FF) * 32 == fbp;
    };
    for (size_t i = 0; i < f.prims.size(); i++)
    {
        hal::GsPrim& p = f.prims[i];
        if (p.type == kDeadPrim)
            continue;
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            if (!seen[into])
                seen[into] = true, drawn[into] = 0;
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            continue;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            continue;
        if (i >= across && fill(p) && p.v[0].x <= x0 + 1)
        {
            size_t e = i + 1;
            while (e < f.prims.size() && fill(f.prims[e]) && std::abs(f.prims[e].v[0].x - f.prims[e - 1].v[1].x) < 1 && f.prims[e].v[0].y == p.v[0].y && f.prims[e].v[1].y == p.v[1].y)
                e++;
            if (f.prims[e - 1].v[1].x >= x0 + w - 1)
                across = e;
        }
        if (i < across)
            continue;
        if (p.batch)
            if (const auto& e = extent[p.batch]; e.first <= x0 + 1 && e.second >= x0 + w - 1)
                continue;
        // (wheel dust and smoke, drawn here after the composite at Q 1: tested against the world's depth,
        // which nothing 2D is)
        if (((p.test >> 16) & 1) && ((p.test >> 17) & 3) >= 2)
            continue;
        // 2D: UV addressing, or Q 1 at every vertex (the world's light flares, drawn here after the
        // composite, carry their perspective Q even untextured)
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            continue;
        for (int n = 0; n < p.count; n++)
            p.v[n].x = c + (p.v[n].x - c) * k;
    }
}
// Triple screen (src/hal/triple.h): each race pass is a frame of its own, tagged with its screen. Its
// picture goes into that screen's third of a wide picture (g_tri), presented once the right screen's is
// in. The side screens get no HUD: what UltrawideHud would squeeze (2D drawn over the world in the shown
// buffer) is left out of their frames.
struct TripleState
{
    ComPtr<ID3D12Resource> tex; // the window's picture, a third per screen
    UINT rtv = 0, srv = 0, w = 0, h = 0;
    int view = -1;              // the screen of the last frame taken (-1: not a triple screen pass)
    bool untagged = false;      // this frame is not a view's, while the views show: drawn, not shown
    int otherRun = 0;           // frames in a row since the last view's that drew something (not a view's)
    // A frame closed between two views' (a readback's: the game reading GS memory) takes the first part
    // of the next view's drawing with it; what is left of that view's frame (a third of its primitives)
    // made a wrong picture in its place. That view keeps its last picture for the step instead.
    bool split = false;
    int64_t at = 0;             // when the last screen's frame was taken (steady_clock ns)
} g_tri;
// GT4_SPLIT_KEEP=1: a view's frame after one closed between views keeps its last picture (A/B; the
// frame between is drawn as ever, so the view's picture is whole without it)
bool SplitKeeps() { static const bool on = getenv("GT4_SPLIT_KEEP") != nullptr; return on; }
int g_drawView = -1; // the triple screen / VR view the picture being drawn is (-1: none)
// Each view's own copy of the frame buffers the game reads back as last picture's (GT4's crash and
// speed blur blends the last picture into the new one): with several views the buffer holds the
// last pass's picture, another view's, and each screen showed the others' pictures blended in. Such
// buffers are learnt when a view reads one another view drew (g_viewFeedback, with the picture that
// last did), and copied for the view at the end of each of its pictures (ViewHistoryKeep).
std::map<uint64_t, Target> g_viewHist;           // view << 32 | FBP
std::map<uint32_t, uint64_t> g_viewFeedback;     // FBP -> the last picture that read it
bool g_triSkipSlot = false; // this view's frame was split (TripleState::split): its slot keeps its last picture
// VR (src/host/xr.h): the images the headset thread reads, a few of each so the next frame's drawing
// waits for no read (they go on the same queue, in order)
struct VrImage
{
    ComPtr<ID3D12Resource> tex;
    UINT rtv = 0, w = 0, h = 0;
};
constexpr int kVrRing = 3;
VrImage g_vrPair[kVrRing], g_vrFlat[kVrRing];
int g_vrPairCur = 0, g_vrFlatCur = 0;
OverlayPicture g_vrHudPage; // VR's F7 HUD adjust mode's panel (VrHudAdjustOpen), drawn into each eye
float g_vrHudPageKey = 0;
OverlayPicture g_vrSeatPage; // the cockpit seat's page likewise (hal/cockpit_seat.h)
uint32_t g_vrSeatPageVersion = 0;
bool g_vrPairBad = false; // an eye of the pair being drawn was left out (a split frame)
int64_t TriNow() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// the window shows the views' wide picture: from the first view's frame until the game draws something
// else for a while (20 frames that drew and were no view's: a menu). A stall that draws nothing (the race
// streaming its scenery) keeps it: it timed out after 100 ms before, and the GS buffer shown instead, one
// pass's world without the HUD, flashed up in the middle.
// VR stereo: the game draws its HUD over each eye's picture as over a flat screen, so it filled each eye's
// whole field of view, and with the headset's lopsided eye fields (each narrower towards the nose) the same
// pixel points a different way in each eye: the eyes converged on it as on something a hand's width away.
// The HUD (what UltrawideHud squeezes: 2D in the shown buffer) is put on a panel locked to the head
// instead, vr_hud_distance in front and vr_hud_size degrees wide, and drawn into each eye as that eye sees it.
void VrHud(hal::GsFrame& f, int eye)
{
    XrEyePoses ps;
    if (eye < 0 || eye > 1 || !XrPoses(f.pose, ps))
        return;
    const float tl = tanf(ps.fov[eye][0]), tr = tanf(ps.fov[eye][1]), tu = tanf(ps.fov[eye][2]), td = tanf(ps.fov[eye][3]);
    if (tr <= tl || tu <= td)
        return;
    const float dx = ps.position[1][0] - ps.position[0][0], dy = ps.position[1][1] - ps.position[0][1], dz = ps.position[1][2] - ps.position[0][2];
    const float ipd = std::clamp(sqrtf(dx * dx + dy * dy + dz * dz), 0.0f, 0.1f);
    const VrSettings& vs = GetSettings().vr;
    const float D = vs.hudDistance, ex = (eye ? 0.5f : -0.5f) * ipd;
    const float hx = tanf(vs.hudFov * 0.5f * 3.14159265f / 180.0f), hy = hx / (MultiviewGameWide() ? 16.0f / 9.0f : 4.0f / 3.0f);
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, magv = uint32_t((display >> 27) & 3) + 1;
    float w = float(uint32_t((display >> 32) & 0xFFF) + 1) / float(magh), h = float(uint32_t((display >> 44) & 0x7FF) + 1) / float(magv);
    if (w < 64 || w > 1024)
        w = 640;
    if ((f.smode2 & 3) == 3)
        h *= 0.5f;
    if (h < 64 || h > 1024)
        h = 448;
    const float x0 = float((f.displayFb >> 32) & 0x7FF), y0 = float((f.displayFb >> 43) & 0x7FF);
    const float cx = x0 + w * 0.5f, cy = y0 + h * 0.5f;
    static std::unordered_map<uint64_t, std::pair<float, float>> extent;
    extent.clear();
    for (const hal::GsPrim& p : f.prims)
        if (p.batch && uint32_t(p.frame & 0x1FF) * 32 == fbp)
        {
            auto [it, fresh] = extent.try_emplace(p.batch, p.v[0].x, p.v[0].x);
            for (int n = 0; n < p.count; n++)
                it->second.first = std::min(it->second.first, p.v[n].x), it->second.second = std::max(it->second.second, p.v[n].x);
        }
    static uint8_t drawn[512]{}; // (as UltrawideHud's: a small buffer of plain sprites, the tyre display's, is HUD too, also
    bool seen[512]{};            // on a picture that leaves it as it was)
    for (hal::GsPrim& p : f.prims)
    {
        if (p.type == kDeadPrim)
            continue;
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            if (!seen[into])
                seen[into] = true, drawn[into] = 0;
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            continue;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            continue;
        if (p.batch)
            if (const auto& e = extent[p.batch]; e.first <= x0 + 1 && e.second >= x0 + w - 1)
                continue;
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            continue;
        // the interlaced field's quarter-line nudge (taken out again when drawn: DrawPicture's dy) is taken
        // out before the panel's scaling and put back after, or a part of it was left: the HUD shook up and
        // down a fraction of a line every frame
        const float fd = (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
        for (int n = 0; n < p.count; n++)
        {
            // the panel's point (head space, y up), seen from this eye: its tangents, then the eye image's NDC
            const float u = (p.v[n].x - cx) / (w * 0.5f), v = (p.v[n].y + fd - cy) / (h * 0.5f);
            const float tx = (u * hx * D - ex) / D, ty = -v * hy;
            const float nx = (2 * tx - (tr + tl)) / (tr - tl), ny = (2 * ty - (tu + td)) / (tu - td);
            p.v[n].x = cx + nx * w * 0.5f, p.v[n].y = cy - ny * h * 0.5f - fd;
        }
        // what it is cut to moves with it (the position's numeral rolls inside a window of its own); a cut at
        // the picture's own edge stays there
        const auto px = [&](float x) { return cx + (2 * (((x - cx) / (w * 0.5f) * hx * D - ex) / D) - (tr + tl)) / (tr - tl) * w * 0.5f; };
        const auto py = [&](float y) { return cy - (2 * (-(y - cy) / (h * 0.5f) * hy) - (tu + td)) / (tu - td) * h * 0.5f; };
        float c[4] = { float(p.scissor & 0x7FF), float((p.scissor >> 16) & 0x7FF) + 1, float((p.scissor >> 32) & 0x7FF), float((p.scissor >> 48) & 0x7FF) + 1 };
        if (c[0] > x0)
            c[0] = floorf(px(c[0]));
        if (c[1] < x0 + w)
            c[1] = ceilf(px(c[1]));
        if (c[2] > y0)
            c[2] = floorf(py(c[2]));
        if (c[3] < y0 + h)
            c[3] = ceilf(py(c[3]));
        const auto bits = [](float v) { return uint64_t(std::clamp(v, 0.0f, 2047.0f)); };
        p.scissor = bits(c[0]) | bits(c[1] - 1) << 16 | bits(c[2]) << 32 | bits(c[3] - 1) << 48;
    }
}

bool TripleShowing() { return MultiviewCount() > 1 && g_tri.at && g_tri.otherRun < 20; }
void TripleHud(hal::GsFrame& f)
{
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, dw = uint32_t((display >> 32) & 0xFFF) + 1;
    float w = float(dw) / float(magh);
    if (w < 64 || w > 1024)
        w = 640;
    const float x0 = float((f.displayFb >> 32) & 0x7FF);
    size_t dropped = 0;
    static uint8_t drawn[512]{}; // (as UltrawideHud's: a small buffer of plain sprites, the tyre display's, is HUD too, also
    bool seen[512]{};            // on a picture that leaves it as it was)
    std::erase_if(f.prims, [&](const hal::GsPrim& p) {
        if (p.type == kDeadPrim)
            return false;
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            if (!seen[into])
                seen[into] = true, drawn[into] = 0;
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            return false;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            return false;
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            return false;
        dropped++;
        return true;
    });
    static int told = 0;
    if (told < 2 && dropped)
        told++, Log("triple: side screen frame: %zu HUD primitives left out", dropped);
}
