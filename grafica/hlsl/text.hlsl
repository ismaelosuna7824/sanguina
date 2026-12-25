// The texts of a scene.
cbuffer Uniforms : register(b0) { row_major float4x4 mvp; float4 tint; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);
struct In { float3 at : ATTRIBUTE0; float2 uv : ATTRIBUTE1; };
struct Out { float4 at : SV_Position; float2 uv : UV; };
Out text_vertex(In v) {
    Out o;
    o.at = mul(float4(v.at, 1), mvp);
    o.uv = v.uv;
    return o;
}
float4 text_fragment(Out v) : SV_Target0 { return t.Sample(s, v.uv) * tint; }
