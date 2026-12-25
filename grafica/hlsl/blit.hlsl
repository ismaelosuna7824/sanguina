// Copies the finished scene to the display, with its color adjustments.
// x brightness, y contrast, z saturation, w hue in radians; then x gamma, y whether colors change,
// z and w whether it is mirrored.
cbuffer Blit : register(b0) { float4 bcsh; float4 gp; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);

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

float4 blit(Out v) : SV_Target0 {
    float2 uv = float2(gp.z > 0.5 ? 1.0 - v.uv.x : v.uv.x, gp.w > 0.5 ? 1.0 - v.uv.y : v.uv.y);
    return float4(graded(t.Sample(s, uv).rgb), 1.0);
}
