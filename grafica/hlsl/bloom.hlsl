// Glow of the bright parts of the scene, in a quarter of its size.
cbuffer Bloom : register(b0) { float2 pace; float threshold; float strength; float4 tint; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);

float3 bright(float2 uv) {
    float3 c = t.Sample(s, uv).rgb;
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    const float knee = 0.25;
    float soft = clamp((lum - threshold + knee) / (2.0 * knee), 0.0, 1.0);
    return c * (max(lum - threshold, soft * soft * knee) / max(lum, 1e-4));
}

float4 extract(Out v) : SV_Target0 {
    float2 a = pace * 1.384615, b = pace * 3.230769;
    float3 sum = bright(v.uv) * 0.227027;
    sum += (bright(v.uv + a) + bright(v.uv - a)) * 0.316216;
    sum += (bright(v.uv + b) + bright(v.uv - b)) * 0.070270;
    return float4(sum, 1.0);
}
