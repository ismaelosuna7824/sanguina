// The meshes of a Live2D model, and the masks that they make.
#ifdef STAGE_VERTEX
// Scale and offset from the model to the target, and to the texture of the masks.
cbuffer Place : register(b0) { float4 target; float4 mask; };
#else
// The alpha of `multiply` is the opacity.
cbuffer Paint : register(b0) { float4 multiply; float4 screen; float4 channel; float4 bounds; float4 inner; float4 inverted; };
#endif
Texture2D<float4> t : register(t0);
Texture2D<float4> masks : register(t1);
SamplerState s : register(s0);
SamplerState ms : register(s1);
struct In { float2 position : ATTRIBUTE0; float2 uv : ATTRIBUTE1; };
struct Out { float4 position : SV_Position; float2 uv : UV; float2 at : AT; };

#ifdef STAGE_VERTEX
Out mesh_vertex(In v) {
    Out o;
    o.position = float4(v.position * target.xy + target.zw, 0, 1);
    o.uv = v.uv;
    o.at = v.position * mask.xy + mask.zw;
    return o;
}
#else
float4 painted(float4 c) {
    float3 rgb = c.rgb * multiply.rgb;
    rgb = rgb + screen.rgb * c.a - rgb * screen.rgb;
    return float4(rgb, c.a) * multiply.a;
}
float inside(float2 p, float4 b) { return step(b.x, p.x) * step(b.y, p.y) * step(p.x, b.z) * step(p.y, b.w); }

float4 mesh_fragment(Out v) : SV_Target0 { return painted(t.Sample(s, v.uv)); }
float4 masked_fragment(Out v) : SV_Target0 {
    float4 color = painted(t.Sample(s, v.uv));
    float4 mask = masks.Sample(ms, clamp(v.at, inner.xy, inner.zw));
    float seen = clamp(dot(mask, channel), 0.0, 1.0) * inside(v.at, bounds);
    return color * (inverted.x > 0.5 ? 1 - seen : seen);
}
// `at` is the position in the target here, so that a mask stays in its tile.
float4 mask_fragment(Out v) : SV_Target0 { return channel * (t.Sample(s, v.uv).a * inside(v.at, bounds)); }
#endif
