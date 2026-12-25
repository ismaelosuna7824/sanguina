// The part of a picture that a display shows.
cbuffer Part : register(b0) { float4 part; };
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);
struct Out { float4 at : SV_Position; float2 uv : UV; };
Out part_vs(uint i : SV_VertexID) {
    float2 p = float2((i << 1) & 2, i & 2);
    Out o;
    o.at = float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);
    o.uv = part.xy + p * part.zw;
    return o;
}
float4 part_fs(Out v) : SV_Target0 { return float4(t.Sample(s, v.uv).rgb, 1); }
