// One vertex of a GT4 shape, as its VU1 programs compute it. Compiled twice: as HLSL (the vertex
// shader of src/native/shape_gpu.cpp) and as C++ (tools/native_check.cpp, which compares it with
// recorded runs of the programs themselves). Before including it define:
//   SH_OUT(name)   an output float parameter        SH_K(i, j)  lane j of constant i
//   SH_F(bits)     the bits as a float              SH_I(bits)  the bits as a signed integer, to float
//   SH_BITS(f), SH_IBITS(f)  a float's bits; it cut to an integer's
// Constants: 0..3 the matrix (vf28..vf31), 4 the viewport scale (vf25), 5 its offset (vf26), 6 the
// upper limits (vf24), 8.. the lighting block (VU1 TOP+0xC9..).
// Vertex data: p position, t texture coordinates (or the normal), c colour (or the normal).
#define SH_L(i, j) SH_K(8 + (i), j)

// prefixes (what the program does with the data first)
#define SH_PRE_NONE 0
#define SH_PRE_INT 1        // L1810: positions integers, texture coordinates 4.12
#define SH_PRE_INT_NORMAL 2 // L1878: and the colour slot a signed byte normal
#define SH_PRE_INT_REFLECT 3 // L1908: positions integers, the texture slot a signed byte normal
#define SH_PRE_MIX 4        // L1990: two sets of vertices mixed (the second 32 on in VU1 memory)
#define SH_PRE_MIX_COLOUR 5 // L1A38: the same with integer colours
// lighting routines
#define SH_LIGHT_NONE 0
#define SH_LIGHT_SPEC4 1   // ITOP 23: two lights, specular ^4
#define SH_LIGHT_SPEC8 2   // 52
#define SH_LIGHT_SPEC16 3  // 83
#define SH_LIGHT_DIFFUSE 4 // 169: four lights
#define SH_LIGHT_GLINT 5   // 1D4: one light's reflection ^16
#define SH_LIGHT_REFLECT 6 // 215: sphere map coordinates and a fresnel term
#define SH_LIGHT_TINT 7    // 2A1: the colour scaled, offset, limited
#define SH_LIGHT_PROJECT 8 // 2C1: texture coordinates projected from the position
#define SH_LIGHT_SIDES 9   // 259: as 215, the reflection looked up in the four sides of a box laid out in a row
// (10 is 2DF, which shape_decode.h makes 7)
#define SH_LIGHT_FULL4 11  // B6: four lights and four more, specular ^4 (the second four's block after the first's)
#define SH_LIGHT_FULL8 12  // F1
#define SH_LIGHT_FULL16 13 // 12C
#define SH_LIGHT_GLINT8 14 // 195: as 1D4, ^8

float ShMax0(float a) { return a > 0.0f ? a : 0.0f; }
float ShMin(float a, float b) { return a < b ? a : b; }
// a vertex's value between its two sets (as bits; an integer colour is cut to one again)
uint ShMix(uint a, uint b, float t) { return SH_BITS(SH_F(a) * (1.0f - t) + SH_F(b) * t); }
uint ShMixI(uint a, uint b, float t) { return SH_IBITS(SH_I(a) * (1.0f - t) + SH_I(b) * t); }
float ShDot3(float ax, float ay, float az, float bx, float by, float bz) { return ax * bx + ay * by + az * bz; }

void ShShape(uint pre, uint light, uint px, uint py, uint pz, uint tx, uint ty, uint tz, uint cx, uint cy, uint cz, uint cw,
             SH_OUT(X), SH_OUT(Y), SH_OUT(Z), SH_OUT(W), SH_OUT(S), SH_OUT(T), SH_OUT(R), SH_OUT(G), SH_OUT(B), SH_OUT(A))
{
    float x, y, z, n0, n1, n2;
    if (pre == SH_PRE_NONE) { x = SH_F(px); y = SH_F(py); z = SH_F(pz); }
    else { x = SH_I(px); y = SH_I(py); z = SH_I(pz); }
    if (pre == SH_PRE_INT || pre == SH_PRE_INT_NORMAL) { S = SH_I(tx) * (1.0f / 4096.0f); T = SH_I(ty) * (1.0f / 4096.0f); }
    else { S = SH_F(tx); T = SH_F(ty); }
    if (light == SH_LIGHT_REFLECT || light == SH_LIGHT_SIDES)
    {
        if (pre == SH_PRE_INT_REFLECT) { n0 = SH_I(tx) * 0.00787401572f; n1 = SH_I(ty) * 0.00787401572f; n2 = SH_I(tz) * 0.00787401572f; }
        else { n0 = SH_F(tx); n1 = SH_F(ty); n2 = SH_F(tz); }
    }
    else if (pre == SH_PRE_INT_NORMAL) { n0 = SH_I(cx) * 0.00787401572f; n1 = SH_I(cy) * 0.00787401572f; n2 = SH_I(cz) * 0.00787401572f; }
    else { n0 = SH_F(cx); n1 = SH_F(cy); n2 = SH_F(cz); }

    X = SH_K(0, 0) * x + SH_K(1, 0) * y + SH_K(2, 0) * z + SH_K(3, 0);
    Y = SH_K(0, 1) * x + SH_K(1, 1) * y + SH_K(2, 1) * z + SH_K(3, 1);
    Z = SH_K(0, 2) * x + SH_K(1, 2) * y + SH_K(2, 2) * z + SH_K(3, 2);
    W = SH_K(0, 3) * x + SH_K(1, 3) * y + SH_K(2, 3) * z + SH_K(3, 3);

    R = SH_I(cx); G = SH_I(cy); B = SH_I(cz); A = SH_I(cw);
    if (light >= SH_LIGHT_SPEC4 && light <= SH_LIGHT_DIFFUSE)
    {
        float d0 = ShMax0(ShDot3(SH_L(0, 0), SH_L(1, 0), SH_L(2, 0), n0, n1, n2));
        float d1 = ShMax0(ShDot3(SH_L(0, 1), SH_L(1, 1), SH_L(2, 1), n0, n1, n2));
        float d2 = ShMax0(ShDot3(SH_L(0, 2), SH_L(1, 2), SH_L(2, 2), n0, n1, n2));
        float d3 = ShMax0(ShDot3(SH_L(0, 3), SH_L(1, 3), SH_L(2, 3), n0, n1, n2));
        if (light != SH_LIGHT_DIFFUSE)
        {
            d2 *= d2; d2 *= d2; d3 *= d3; d3 *= d3;
            if (light >= SH_LIGHT_SPEC8) { d2 *= d2; d3 *= d3; }
            if (light == SH_LIGHT_SPEC16) { d2 *= d2; d3 *= d3; }
        }
        R = ShMin(ShMax0(SH_L(3, 0) + SH_L(4, 0) * d0 + SH_L(5, 0) * d1 + SH_L(6, 0) * d2 + SH_L(7, 0) * d3), SH_L(8, 0));
        G = ShMin(ShMax0(SH_L(3, 1) + SH_L(4, 1) * d0 + SH_L(5, 1) * d1 + SH_L(6, 1) * d2 + SH_L(7, 1) * d3), SH_L(8, 1));
        B = ShMin(ShMax0(SH_L(3, 2) + SH_L(4, 2) * d0 + SH_L(5, 2) * d1 + SH_L(6, 2) * d2 + SH_L(7, 2) * d3), SH_L(8, 2));
        A = ShMin(ShMax0(SH_L(3, 3) + SH_L(4, 3) * d0 + SH_L(5, 3) * d1 + SH_L(6, 3) * d2 + SH_L(7, 3) * d3), SH_L(8, 3));
    }
    else if (light >= SH_LIGHT_FULL4 && light <= SH_LIGHT_FULL16)
    {
        float d0 = ShMax0(ShDot3(SH_L(0, 0), SH_L(1, 0), SH_L(2, 0), n0, n1, n2));
        float d1 = ShMax0(ShDot3(SH_L(0, 1), SH_L(1, 1), SH_L(2, 1), n0, n1, n2));
        float d2 = ShMax0(ShDot3(SH_L(0, 2), SH_L(1, 2), SH_L(2, 2), n0, n1, n2));
        float d3 = ShMax0(ShDot3(SH_L(0, 3), SH_L(1, 3), SH_L(2, 3), n0, n1, n2));
        float s0 = ShMax0(ShDot3(SH_L(8, 0), SH_L(9, 0), SH_L(10, 0), n0, n1, n2));
        float s1 = ShMax0(ShDot3(SH_L(8, 1), SH_L(9, 1), SH_L(10, 1), n0, n1, n2));
        float s2 = ShMax0(ShDot3(SH_L(8, 2), SH_L(9, 2), SH_L(10, 2), n0, n1, n2));
        float s3 = ShMax0(ShDot3(SH_L(8, 3), SH_L(9, 3), SH_L(10, 3), n0, n1, n2));
        s0 *= s0; s0 *= s0; s1 *= s1; s1 *= s1; s2 *= s2; s2 *= s2; s3 *= s3; s3 *= s3;
        if (light >= SH_LIGHT_FULL8) { s0 *= s0; s1 *= s1; s2 *= s2; s3 *= s3; }
        if (light == SH_LIGHT_FULL16) { s0 *= s0; s1 *= s1; s2 *= s2; s3 *= s3; }
        R = SH_L(3, 0) + SH_L(4, 0) * d0 + SH_L(5, 0) * d1 + SH_L(6, 0) * d2 + SH_L(7, 0) * d3;
        G = SH_L(3, 1) + SH_L(4, 1) * d0 + SH_L(5, 1) * d1 + SH_L(6, 1) * d2 + SH_L(7, 1) * d3;
        B = SH_L(3, 2) + SH_L(4, 2) * d0 + SH_L(5, 2) * d1 + SH_L(6, 2) * d2 + SH_L(7, 2) * d3;
        A = SH_L(3, 3) + SH_L(4, 3) * d0 + SH_L(5, 3) * d1 + SH_L(6, 3) * d2 + SH_L(7, 3) * d3;
        R = ShMin(ShMax0(R + SH_L(11, 0) * s0 + SH_L(12, 0) * s1 + SH_L(13, 0) * s2 + SH_L(14, 0) * s3), SH_L(15, 0));
        G = ShMin(ShMax0(G + SH_L(11, 1) * s0 + SH_L(12, 1) * s1 + SH_L(13, 1) * s2 + SH_L(14, 1) * s3), SH_L(15, 1));
        B = ShMin(ShMax0(B + SH_L(11, 2) * s0 + SH_L(12, 2) * s1 + SH_L(13, 2) * s2 + SH_L(14, 2) * s3), SH_L(15, 2));
        A = ShMin(ShMax0(A + SH_L(11, 3) * s0 + SH_L(12, 3) * s1 + SH_L(13, 3) * s2 + SH_L(14, 3) * s3), SH_L(15, 3));
    }
    else if (light == SH_LIGHT_GLINT || light == SH_LIGHT_GLINT8 || light == SH_LIGHT_REFLECT || light == SH_LIGHT_SIDES)
    {
        float vx = x - SH_L(3, 0), vy = y - SH_L(3, 1), vz = z - SH_L(3, 2);
        float dn = ShDot3(vx, vy, vz, n0, n1, n2);
        float il = 1.0f / sqrt(ShDot3(vx, vy, vz, vx, vy, vz));
        float rx = vx - 2.0f * dn * n0, ry = vy - 2.0f * dn * n1, rz = vz - 2.0f * dn * n2;
        float ex = ShDot3(SH_L(0, 0), SH_L(1, 0), SH_L(2, 0), rx, ry, rz) * il;
        if (light == SH_LIGHT_GLINT || light == SH_LIGHT_GLINT8)
        {
            ex = ShMax0(ex);
            ex *= ex; ex *= ex; ex *= ex;
            if (light == SH_LIGHT_GLINT) ex *= ex;
            R = SH_L(4, 0) * ex; G = SH_L(4, 1) * ex; B = SH_L(4, 2) * ex; A = 127.0f;
        }
        else
        {
            float ey = ShDot3(SH_L(0, 1), SH_L(1, 1), SH_L(2, 1), rx, ry, rz) * il;
            float ez = ShDot3(SH_L(0, 2), SH_L(1, 2), SH_L(2, 2), rx, ry, rz) * il + 1.0f;
            float f = ShMin(dn, 0.0f) * il;
            if (light == SH_LIGHT_REFLECT)
            {
                float m = 0.5f / sqrt(ShDot3(ex, ey, ez, ex, ey, ez));
                S = ex * m + 0.5f; T = 0.5f - ey * m;
            }
            else
            {
                float side, u, v;
                ez = ez - 1.0f;
                if (ex - ez >= 0.0f)
                {
                    if (ex + ez >= 0.0f) { side = 0.0f; u = ez; v = ex; }
                    else { side = 6.0f; u = -ex; v = ez; }
                }
                else if (ex + ez >= 0.0f) { side = 2.0f; u = -ex; v = ez; }
                else { side = 4.0f; u = ez; v = ex; }
                S = SH_L(1, 3) + SH_L(0, 3) * (side + u / v);
                T = SH_L(3, 3) + SH_L(2, 3) * (ey * ey * ey + 2.0f * ey);
            }
            R *= SH_L(4, 0) + SH_L(5, 0) * f; G *= SH_L(4, 1) + SH_L(5, 1) * f;
            B *= SH_L(4, 2) + SH_L(5, 2) * f; A *= SH_L(4, 3) + SH_L(5, 3) * f;
        }
    }
    else if (light == SH_LIGHT_TINT)
    {
        R = ShMin(ShMax0(R * SH_L(0, 0) + SH_L(2, 0)), SH_L(1, 0));
        G = ShMin(ShMax0(G * SH_L(0, 1) + SH_L(2, 1)), SH_L(1, 1));
        B = ShMin(ShMax0(B * SH_L(0, 2) + SH_L(2, 2)), SH_L(1, 2));
        A = ShMin(ShMax0(A * SH_L(0, 3) + SH_L(2, 3)), SH_L(1, 3));
    }
    else if (light == SH_LIGHT_PROJECT)
    {
        R = SH_L(4, 0); G = SH_L(4, 1); B = SH_L(4, 2); A = SH_L(4, 3);
        S = SH_L(0, 0) * x + SH_L(1, 0) * y + SH_L(2, 0) * z + SH_L(3, 0);
        T = SH_L(0, 1) * x + SH_L(1, 1) * y + SH_L(2, 1) * z + SH_L(3, 1);
    }
}
