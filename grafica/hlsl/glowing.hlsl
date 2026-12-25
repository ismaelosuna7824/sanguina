// `blit.hlsl` with that glow over it.
cbuffer Glowing : register(b0) { float4 bcsh; float4 gp; float2 pace; float threshold; float strength; float4 tint; };
Texture2D<float4> t : register(t0);
Texture2D<float4> glow : register(t1);
SamplerState s : register(s0);
SamplerState gs : register(s1);
float3 graded(float3 rgb) {
    if (gp.y < 0.5) { return rgb; }
    rgb = pow(max(rgb, 0.0), 1.0 / max(gp.x, 0.05));
    rgb *= bcsh.x;
    rgb = (rgb - 0.5) * bcsh.y + 0.5;
    rgb = lerp((float3)dot(rgb, float3(0.2126, 0.7152, 0.0722)), rgb, bcsh.z);
    float angle = bcsh.w;
    if (abs(angle) > 1e-4) {
        float3 k = (float3)0.57735027;
        float c = cos(angle);
        rgb = rgb * c + cross(k, rgb) * sin(angle) + k * dot(k, rgb) * (1.0 - c);
    }
    return clamp(rgb, 0.0, 1.0);
}

float4 glowing(Out v) : SV_Target0 {
    float2 uv = float2(gp.z > 0.5 ? 1.0 - v.uv.x : v.uv.x, gp.w > 0.5 ? 1.0 - v.uv.y : v.uv.y);
    float2 a = pace * 1.384615, b = pace * 3.230769;
    float3 sum = glow.Sample(gs, v.uv).rgb * 0.227027;
    sum += (glow.Sample(gs, v.uv + a).rgb + glow.Sample(gs, v.uv - a).rgb) * 0.316216;
    sum += (glow.Sample(gs, v.uv + b).rgb + glow.Sample(gs, v.uv - b).rgb) * 0.070270;
    return float4(graded(t.Sample(s, uv).rgb) + sum * tint.rgb * strength, 1.0);
}
