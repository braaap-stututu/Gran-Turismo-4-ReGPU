// Ray-traced sun shadows (src/host/sslight.h): one ray a pixel from the race world's depth towards the sun,
// against the cars' triangles of the picture (built each picture into an acceleration structure from what
// GT4 drew). Inline ray queries (DXR tier 1.1, shader model 6.5): compiled ahead with the Windows SDK's
// dxc into sslight_rt.h, by tools/build_sslight_rt.cmd. The constants are sslight.cpp's AoPS ones.
cbuffer C : register(b0)
{
    float2 texSize;
    float2 scl;
    float2 gsSize;
    float fx, ox;
    float fy, oy;
    float depthK;
    float radius;
    float strength;
    float maxPx;
    float farW;
    float debug;
    float shadows;
    float2 occScl;
    float pad4;
    float3 sun;
    float sunOn;
};
Texture2D<float> dep : register(t0);
RaytracingAccelerationStructure scene : register(t1);

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float WOf(float d) { return depthK / max(d, 1e-9); }
float3 PosAt(int2 tc)
{
    tc = clamp(tc, int2(0, 0), int2(texSize) - 1);
    const float2 gs = (float2(tc) + 0.5) / scl;
    const float2 ndc = float2(gs.x / gsSize.x * 2 - 1, 1 - gs.y / gsSize.y * 2);
    const float w = WOf(dep.Load(int3(tc, 0)));
    return float3((ndc.x - ox) / fx * w, (ndc.y - oy) / fy * w, w);
}
float Pattern(uint2 p, uint k)
{
    static const float b[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    return (b[((p.y + k) & 3) * 4 + ((p.x + k * 3) & 3)] + 0.5) / 16.0;
}

// written into the occlusion's green channel: 1 lit, 0 in a car's shadow
float4 RtPS(float4 sv : SV_Position) : SV_Target
{
    const int2 tc = int2(floor(sv.xy * scl / occScl));
    const float d = dep.Load(int3(tc, 0));
    if (d <= 0 || sunOn < 0.5)
        return 1;
    const float3 P = PosAt(tc);
    if (P.z > farW)
        return 1;
    const float3 l = PosAt(tc - int2(1, 0)), r = PosAt(tc + int2(1, 0)), u = PosAt(tc - int2(0, 1)), b = PosAt(tc + int2(0, 1));
    const float3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
    const float3 dy = abs(b.z - P.z) < abs(P.z - u.z) ? b - P : P - u;
    float3 N = normalize(cross(dx, dy));
    if (dot(N, -P) < 0)
        N = -N;
    // what faces away from the sun GT4 shades itself
    if (dot(N, sun) <= 0.02)
        return 1;
    // the sun's disc and a little more (a soft edge once blurred): the direction jittered in a 4x4 pattern
    const float a = Pattern(uint2(sv.xy), 0) * 6.2831853, rr = sqrt(Pattern(uint2(sv.xy), 2)) * 0.035;
    const float3 t1 = normalize(abs(sun.y) < 0.9 ? cross(sun, float3(0, 1, 0)) : cross(sun, float3(1, 0, 0)));
    const float3 t2 = cross(sun, t1);
    const float3 L = normalize(sun + (t1 * cos(a) + t2 * sin(a)) * rr);
    RayDesc ray;
    ray.Origin = P + N * (0.004 * P.z + 0.01);
    ray.TMin = 0.03;
    ray.Direction = L;
    ray.TMax = 300;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(scene, 0, 0xFF, ray);
    q.Proceed();
    const float lit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0 : 1;
    return float4(lit, lit, lit, 1);
}
