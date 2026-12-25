// A texture with premultiplied colors in a rectangle.
cbuffer Place : register(b0) { float4 rect; float4 view; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);
struct Out { float4 at : SV_Position; float2 uv : UV; };
Out text_vertex(uint i : SV_VertexID) {
    const float2 corners[6] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1)};
    float2 at = (rect.xy + corners[i] * rect.zw) / view.xy;
    Out o;
    o.at = float4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0, 1);
    o.uv = corners[i];
    return o;
}
float4 text_fragment(Out v) : SV_Target0 { return t.Sample(s, v.uv); }
