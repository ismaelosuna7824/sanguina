// Writes the depth of meshes. A matrix that Blood writes by columns is `row_major`: its rows are the columns, so a vector goes on its left.
cbuffer Place : register(b0) { row_major float4x4 mvp; };
struct Out { float4 pos : SV_Position; float w : W; };

Out mesh(float3 pos : ATTRIBUTE0) {
    Out o;
    o.pos = mul(float4(pos, 1.0), mvp);
    o.w = max(o.pos.w, 0.0001);
    return o;
}
float4 shadow_depth(Out v) : SV_Target0 { return float4(v.pos.z, 0.0, 0.0, 1.0); }
float4 scene_depth(Out v) : SV_Target0 { return float4(v.w, 0.0, 0.0, 1.0); }
