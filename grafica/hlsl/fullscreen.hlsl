// What covers a target, for the ones that have only a fragment stage.
struct Out { float4 pos : SV_Position; float2 uv : UV; };

Out fullscreen(uint i : SV_VertexID) {
    const float2 corners[3] = { float2(-1.0, -3.0), float2(-1.0, 1.0), float2(3.0, 1.0) };
    Out o;
    o.pos = float4(corners[i], 0.0, 1.0);
    o.uv = float2(corners[i].x * 0.5 + 0.5, 0.5 - corners[i].y * 0.5);
    return o;
}
