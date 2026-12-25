// Particles without a shader of their own.
cbuffer Uniforms : register(b0) { row_major float4x4 model; row_major float4x4 vp; float4 tint; float4 params; };
Texture2D<float4> t : register(t0);
Texture2D<float4> normals : register(t1);
Texture2D<float4> below : register(t2);
SamplerState s : register(s0);
SamplerState ns : register(s1);
SamplerState bs : register(s2);
struct In {
    float4 pos_rot : ATTRIBUTE0;
    float4 axis_size : ATTRIBUTE1;
    float4 color : ATTRIBUTE2;
    float4 uv : ATTRIBUTE3;
};
struct Out { float4 pos : SV_Position; float2 uv : UV; float4 color : COLOR; float4 clip : CLIP; float4 tangents : TANGENTS; };

static const float2 CORNERS[6] = { float2(-0.5, 0.5), float2(-0.5, -0.5), float2(0.5, -0.5), float2(-0.5, 0.5), float2(0.5, -0.5), float2(0.5, 0.5) };

float2 uv_of(uint i, float4 rect) {
    float2 c = CORNERS[i];
    return float2(lerp(rect.x, rect.z, c.x + 0.5), lerp(rect.y, rect.w, 0.5 - c.y));
}

/// Quad that keeps its width on screen and stretches along the direction of the particle.
float3 trail(In v, float2 c, bool stretches, out float2 right, out float2 dir) {
    float3 center = mul(float4(v.pos_rot.xyz, 1.0), model).xyz;
    float2 raw = model[0].xy * v.axis_size.x + model[1].xy * v.axis_size.y;
    float len = length(raw);
    dir = len > 1e-5 ? raw / max(len, 1e-5) : v.axis_size.xy;
    float z = length(model[2].xyz);
    float scale = z > 1e-5 ? z : 1.0;
    float len_scale = stretches && len > 1e-5 ? len : scale;
    float width = v.axis_size.z;
    // A segment of a rope goes from the width of one particle to that of the next.
    if (v.pos_rot.w >= 1.5) { width *= lerp(1.0, max(v.pos_rot.w - 2.0, 0.0), c.y + 0.5); }
    right = float2(dir.y, -dir.x);
    float2 offset = right * (c.x * width * scale) + dir * (c.y * v.axis_size.w * len_scale);
    return float3(center.xy + offset, center.z);
}

Out placed(uint i, In v, float3 world, float2 right, float2 dir) {
    Out o;
    o.pos = mul(float4(world, 1.0), vp);
    o.uv = uv_of(i, v.uv);
    o.color = v.color * tint;
    o.clip = o.pos;
    o.tangents = float4(right, dir);
    return o;
}

Out particle(uint i : SV_VertexID, In v) {
    float2 c = CORNERS[i];
    float3 world;
    float2 right = 0.0, dir = 0.0;
    if (v.pos_rot.w > 0.5) {
        world = trail(v, c, true, right, dir);
    } else {
        float2 up = v.axis_size.xy;
        float2 offset = float2(up.y, -up.x) * (c.x * v.axis_size.z) + up * (c.y * v.axis_size.w);
        world = mul(float4(v.pos_rot.xy + offset, v.pos_rot.z, 1.0), model).xyz;
    }
    return placed(i, v, world, right, dir);
}

Out particle_refract(uint i : SV_VertexID, In v) {
    float2 right, dir;
    float3 world = trail(v, CORNERS[i], v.pos_rot.w > 0.5, right, dir);
    return placed(i, v, world, right, dir);
}

float4 texel(float4 raw, float channels) {
    if (channels > 1.5) { return float4(raw.rrr, raw.g); }
    if (channels > 0.5) { return float4(1.0, 1.0, 1.0, raw.r); }
    return raw;
}

float4 particle_color(Out v) : SV_Target0 {
    float4 c = texel(t.Sample(s, v.uv), params.x) * v.color;
    return float4(c.rgb * params.w, c.a);
}

float4 particle_refraction(Out v) : SV_Target0 {
    float4 color = texel(t.Sample(s, v.uv), params.x) * v.color;
    float2 offset = 0.0;
    float4 n = normals.Sample(ns, v.uv);
    if (params.y > 0.5) {
        // Compressed normal maps keep X in the alpha and a mask in the red.
        bool swizzled = params.y > 1.5;
        float2 xy = (swizzled ? n.ag : n.rg) * 2.0 - 1.0;
        float2 d = v.tangents.xy * xy.x + v.tangents.zw * xy.y;
        offset = float2(d.x, -d.y) * (params.z * (swizzled ? n.r : 1.0) * color.a);
    }
    float2 ndc = v.clip.xy / max(abs(v.clip.w), 1e-4);
    float2 uv = clamp(float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) + offset, 0.001, 0.999);
    return float4(color.rgb * below.SampleLevel(bs, uv, 0).rgb * params.w, color.a);
}
