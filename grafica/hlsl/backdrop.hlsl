// What is behind a Live2D model.
cbuffer Backdrop : register(b0) { float4 center; float4 edge; float4 crop; float4 flags; };
Texture2D<float4> picture : register(t0);
SamplerState s : register(s0);
struct Out { float4 position : SV_Position; float2 uv : UV; };
Out backdrop_vertex(uint i : SV_VertexID) {
    const float2 corners[3] = { float2(-1, -3), float2(-1, 1), float2(3, 1) };
    Out o;
    o.position = float4(corners[i], 0, 1);
    o.uv = float2((corners[i].x + 1) * 0.5, (1 - corners[i].y) * 0.5);
    return o;
}
float4 backdrop_fragment(Out v) : SV_Target0 {
    if (flags.x > 0.5) return float4(picture.Sample(s, v.uv * crop.xy + crop.zw).rgb, 1);
    float t = clamp(length((v.uv - float2(0.5, 0.48)) * float2(1.25, 1.1)), 0.0, 1.0);
    return float4(lerp(center.rgb, edge.rgb, t * t), 1);
}
