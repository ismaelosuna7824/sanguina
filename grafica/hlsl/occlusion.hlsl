// Ambient occlusion in half the size of the scene.
cbuffer Ssao : register(b0) { float2 texel; float strength; float radius; float bias; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);

float4 occlusion(Out v) : SV_Target0 {
    float center = t.SampleLevel(s, v.uv, 0.0).r;
    if (center <= 0.0001 || center >= 99990.0) { return float4(1.0, 0.0, 0.0, 1.0); }
    const float2 dirs[8] = {
        float2(1.0, 0.0), float2(-1.0, 0.0), float2(0.0, 1.0), float2(0.0, -1.0),
        float2(0.7071, 0.7071), float2(-0.7071, 0.7071), float2(0.7071, -0.7071), float2(-0.7071, -0.7071),
    };
    float range = max(center * 0.12, 0.5);
    float hidden = 0.0;
    for (uint i = 0; i < 8; ++i) {
        float2 uv = clamp(v.uv + dirs[i] * texel * radius * ((i & 1) == 1 ? 0.5 : 1.0), 0.0, 1.0);
        float w = t.SampleLevel(s, uv, 0.0).r;
        if (w > 0.0001 && w < 99990.0 && center - w > bias) { hidden += clamp(1.0 - (center - w) / range, 0.0, 1.0); }
    }
    return float4(clamp(1.0 - hidden / 8.0 * strength, 0.0, 1.0), sqrt(center), 0.0, 1.0);
}
