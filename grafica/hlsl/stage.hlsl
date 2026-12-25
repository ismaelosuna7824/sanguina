// The wallpaper of the current track.
struct Stage {
    float4 view;        // width, height, seconds, fade of the backdrop
    float4 cover;       // x, y, side, radius
    float4 progress;    // x, y, width, height
    float4 controls;    // center x, center y, radius, spacing
    float4 bars;        // x, y, width, height
    float4 shown;       // backdrop, visualizer, style, cover
    float4 track;       // shows progress, progress, has a cover, had a cover
    float4 change;      // fade of the cover, moves, aspect of the cover, aspect of the one before
    float4 play;        // ease of playing, bass, shows controls, hovered button or -1
    float4 base;        // color, luminance of the cover
    float4 mid;
    float4 accent;      // color, is playing
    float4 highlight;
    float4 left[16];
    float4 right[16];
    float4 peaks[16];
};

cbuffer Block : register(b0) { Stage s; };
Texture2D<float4> back_before : register(t0);
Texture2D<float4> back_now : register(t1);
Texture2D<float4> cover_before : register(t2);
Texture2D<float4> cover_now : register(t3);
Texture2D<float4> grain : register(t4);
SamplerState smooth_one : register(s0);
SamplerState tiled : register(s4);

struct Out { float4 at : SV_Position; float2 uv : UV; };

Out stage_vertex(uint i : SV_VertexID) {
    const float2 corners[3] = {float2(-1, -3), float2(-1, 1), float2(3, 1)};
    Out o;
    o.at = float4(corners[i], 0, 1);
    o.uv = float2(corners[i].x * 0.5 + 0.5, 0.5 - corners[i].y * 0.5);
    return o;
}

float ramp(float from, float to, float x) {
    float t = saturate((x - from) / (to - from));
    return t * t * (3.0 - 2.0 * t);
}

float round_box(float2 p, float2 half_size, float r) {
    float2 q = abs(p) - half_size + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float corners_of(float2 p, float2 a, float2 b, float2 c) {
    float2 e0 = b - a, e1 = c - b, e2 = a - c;
    float2 v0 = p - a, v1 = p - b, v2 = p - c;
    float2 q0 = v0 - e0 * saturate(dot(v0, e0) / max(dot(e0, e0), 1e-5));
    float2 q1 = v1 - e1 * saturate(dot(v1, e1) / max(dot(e1, e1), 1e-5));
    float2 q2 = v2 - e2 * saturate(dot(v2, e2) / max(dot(e2, e2), 1e-5));
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    float2 d = min(min(float2(dot(q0, q0), s * (v0.x * e0.y - v0.y * e0.x)),
                       float2(dot(q1, q1), s * (v1.x * e1.y - v1.y * e1.x))),
                   float2(dot(q2, q2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

// Crops a picture to fill a shape of another aspect.
float2 cropped(float2 uv, float view_aspect, float aspect) {
    float2 p = uv - 0.5;
    if (view_aspect > aspect) p.y *= aspect / max(view_aspect, 0.01);
    else p.x *= view_aspect / max(aspect, 0.01);
    return saturate(p + 0.5);
}

// The lists stay in their block: an array that travels to a function is copied.
#define band(list, i) ((list)[(uint)clamp(i, 0, 63) >> 2][(uint)clamp(i, 0, 63) & 3])
#define band_at(list, t) lerp(band(list, (int)floor(saturate(t) * 54.0)), band(list, (int)floor(saturate(t) * 54.0) + 1), frac(saturate(t) * 54.0))

float3 saturated(float3 c, float amount) {
    return saturate(lerp((float3)dot(c, float3(0.2126, 0.7152, 0.0722)), c, amount));
}

// Four lights that drift over the darkest color.
float3 lights(float2 uv) {
    float t = s.view.z * s.change.y;
    float2 d1 = uv - float2(0.24 + 0.12 * sin(t * 0.13), 0.36 + 0.10 * cos(t * 0.11));
    float2 d2 = uv - float2(0.78 + 0.11 * cos(t * 0.10), 0.64 + 0.12 * sin(t * 0.09));
    float2 d3 = uv - float2(0.50 + 0.16 * sin(t * 0.07 + 1.8), 0.86 + 0.08 * cos(t * 0.12));
    float2 d4 = uv - float2(0.68 + 0.12 * cos(t * 0.08 + 0.9), 0.22 + 0.10 * sin(t * 0.14));
    float g1 = exp(-dot(d1, d1) * 2.5);
    float g2 = exp(-dot(d2, d2) * 2.3);
    float g3 = exp(-dot(d3, d3) * 3.0);
    float g4 = exp(-dot(d4, d4) * 3.4);
    // Dark covers still show two tones.
    float3 mid = s.mid.rgb;
    float3 cool = float3(mid.z, mid.x * 0.55 + mid.y * 0.45, mid.y * 0.7 + mid.x * 0.3) * 0.95;
    float3 c = lerp(s.base.rgb * 0.88, cool, saturate(g2 * 0.72 + g3 * 0.36));
    c += s.accent.rgb * g1 * 0.56 + s.highlight.rgb * g4 * 0.28;
    return saturated(c, 1.18);
}

// A record, for tracks without a cover.
float3 record(float2 uv) {
    float2 p = (uv - 0.5) * 2.0;
    float d = length(p);
    float3 c = lerp(float3(0.07, 0.08, 0.12), s.mid.rgb * 0.65, saturate(1.0 - d * 0.82));
    float angle = atan2(p.y, p.x) + s.view.z * 0.48 * s.play.x;
    float sheen = 0.065 * pow(max(0.0, cos(angle * 2.0)), 6.0);
    float3 vinyl = float3(0.065, 0.07, 0.09) + 0.032 * sin(d * 60.0) + sheen;
    c = lerp(c, vinyl, ramp(0.70, 0.68, d) * 0.94);
    c = lerp(c, lerp(s.accent.rgb, s.highlight.rgb, uv.y) * 0.86, ramp(0.25, 0.23, d));
    return lerp(c, float3(0.06, 0.07, 0.10), ramp(0.055, 0.042, d));
}

float3 backdrop(float2 uv, float2 px, Texture2D<float4> before, Texture2D<float4> now, SamplerState smooth) {
    float aspect = s.view.x / max(s.view.y, 1.0);
    if (s.shown.x >= 1.5) {
        float d = length((uv - float2(0.34, 0.45)) * float2(aspect, 1.0));
        return float3(0.028, 0.032, 0.044) + s.accent.rgb * exp(-d * d * 3.4) * 0.18;
    }
    float3 c = lights(uv);
    if (s.shown.x < 0.5) {
        bool has_now = s.track.z > 0.5, has_before = s.track.w > 0.5;
        float2 at = (uv - 0.5) * (0.88 - 0.02 * sin(s.view.z * 0.14) * s.change.y) + 0.5;
        float3 a = has_before ? before.SampleLevel(smooth, cropped(at, aspect, s.change.w), 0).rgb : c;
        float3 b = has_now ? now.SampleLevel(smooth, cropped(at, aspect, s.change.z), 0).rgb : c;
        c = lerp(c, saturated(lerp(a, b, s.view.w), 1.42), 0.84);
        // The light that each side of the cover throws around it.
        if (s.cover.z > 8.0) {
            float2 center = s.cover.xy + s.cover.z * 0.5;
            float2 near = clamp((px - center) / max(s.cover.z * 1.15, 1.0) * 0.44 + 0.5, 0.05, 0.95);
            a = has_before ? before.SampleLevel(smooth, near, 0).rgb : c;
            b = has_now ? now.SampleLevel(smooth, near, 0).rgb : c;
            float d = length((uv - center / max(s.view.xy, 1.0)) * float2(aspect, 1.0));
            c += saturated(lerp(a, b, s.view.w), 1.50) * exp(-d * d * 2.2) * (0.28 + 0.08 * s.play.y * s.play.x);
        }
    }
    // Darker at the edges, behind the texts, and under light covers.
    float light = max(s.base.w, dot(c, float3(0.2126, 0.7152, 0.0722)));
    float edges = ramp(1.38, 0.16, length((uv - 0.5) * float2(1.06, 0.96)));
    c *= (0.28 + 0.46 * edges) * (1.0 - ramp(0.28, 0.80, light) * 0.44);
    float row = (uv.y - 0.48) / 0.34;
    c *= 1.0 - 0.14 * exp(-row * row);
    return max(c, float3(0.020, 0.022, 0.032));
}

// The cover with its halo, its shadow and a bright rim.
float3 card(float3 c, float2 px, Texture2D<float4> before, Texture2D<float4> now, SamplerState smooth) {
    float ease = s.play.x, bass = s.play.y;
    float size = s.cover.z * (1.0 + (1.0 - s.change.x) * 0.04) * (1.0 + bass * 0.015 * ease);
    float r = s.cover.w * (size / max(s.cover.z, 1.0));
    float2 center = s.cover.xy + s.cover.z * 0.5;
    float d = round_box(px - center, size * 0.5, r);
    c += s.accent.rgb * exp(-max(d, 0.0) / max(size * 0.28, 1.0)) * (0.20 + bass * 0.10 * ease) * (0.65 + 0.35 * ease);
    float shadow = round_box(px - (center + float2(0.0, size * 0.048)), size * 0.5, r);
    c *= 1.0 - ramp(size * 0.11, -2.0, shadow) * 0.58;
    if (d >= 2.0) return c;

    float2 uv = saturate((px - (center - size * 0.5)) / size);
    float3 a = s.track.w > 0.5 ? before.SampleLevel(smooth, cropped(uv, 1.0, s.change.w), 0).rgb : record(uv);
    float3 b = s.track.z > 0.5 ? now.SampleLevel(smooth, cropped(uv, 1.0, s.change.z), 0).rgb : record(uv);
    float3 face = lerp(a, b, s.change.x) * (0.88 + 0.12 * ease);
    float rim = ramp(1.5, 0.0, abs(d + 0.6)) * clamp(1.15 - (uv.x + uv.y) * 0.55, 0.12, 1.0);
    return lerp(c, lerp(face, (float3)1, rim * 0.42), ramp(1.0, -0.7, d));
}

float3 progress(float3 c, float2 px) {
    float w = s.progress.z, h = s.progress.w, part = s.track.y, ease = s.play.x;
    float2 at = px - s.progress.xy;
    c = lerp(c, (float3)1, ramp(0.8, -0.6, round_box(at - float2(w, h) * 0.5, float2(w, h) * 0.5, h * 0.5)) * 0.22);
    float done = max(h, w * part);
    float3 color = lerp(lerp(float3(0.88, 0.90, 0.95), s.accent.rgb, 0.30), float3(0.98, 0.99, 1.0), saturate(at.x / max(done, 1.0)));
    c = lerp(c, color, ramp(0.8, -0.6, round_box(at - float2(done, h) * 0.5, float2(done, h) * 0.5, h * 0.5)) * (0.78 + 0.20 * ease));
    float knob = length(at - float2(clamp(w * part, h * 0.5, w - h * 0.5), h * 0.5));
    c += float3(0.96, 0.97, 1.0) * exp(-knob * 0.22) * 0.30 * ease;
    return lerp(c, (float3)1, ramp(h * 1.1, h * 0.62, knob) * (0.72 + 0.28 * ease));
}

// Color and coverage of a button: 0 previous, 1 play or pause, 2 next.
float4 button(float2 p, float r, int kind) {
    float d = length(p);
    if (d > r + 14.0) return (float4)0;
    float hover = abs(s.play.w - (float)kind) < 0.25 ? 1.0 : 0.0;
    bool is_main = kind == 1;
    float3 c = s.accent.rgb * hover;
    float a = exp(-max(d - r, 0.0) * 0.18) * 0.34 * hover;
    float disc = ramp(r + 0.9, r - 0.7, d) * ((is_main ? 0.24 : 0.11) + hover * 0.16);
    c = lerp(c, (float3)1, disc);
    a = max(a, disc);
    float ring = ramp(1.3, 0.0, abs(d - r)) * ((is_main ? 0.46 : 0.28) + hover * 0.42);
    c = lerp(c, (float3)1, ring);
    a = max(a, ring);

    float k = r * 0.42;
    float glyph;
    if (!is_main) {
        float2 q = kind == 0 ? p : float2(-p.x, p.y);
        float bar = round_box(q - float2(-k * 0.62, 0.0), float2(k * 0.14, k * 0.68), k * 0.06);
        glyph = min(bar, corners_of(q, float2(-k * 0.42, 0.0), float2(k * 0.64, -k * 0.66), float2(k * 0.64, k * 0.66)));
    } else if (s.accent.w > 0.5) {
        glyph = round_box(float2(abs(p.x) - k * 0.36, p.y), float2(k * 0.20, k * 0.72), k * 0.09);
    } else {
        glyph = corners_of(p, float2(k * 0.76, 0.0), float2(-k * 0.46, -k * 0.72), float2(-k * 0.46, k * 0.72));
    }
    float ink = ramp(0.95, -0.55, glyph) * (0.86 + hover * 0.14);
    return float4(lerp(c, (float3)1, ink), saturate(max(a, ink)));
}

struct Colors { float3 cool, warm, tip, glow; };

float3 bars(float3 c, float2 px, float2 rel, Colors k) {
    const float count = 48.0;
    float ease = s.play.x;
    float cell = s.bars.z / count, height = s.bars.w;
    float i = clamp(floor(rel.x * count), 0.0, count - 1.0);
    float x = s.bars.x + (i + 0.5) * cell;
    float t = (i + 0.5) / count;
    // Low sounds in the middle, high ones at both ends.
    float where = pow(abs(t * 2.0 - 1.0), 1.25);
    float level = t >= 0.5 ? band_at(s.right, where) : band_at(s.left, where);
    float breath = 0.025 + 0.015 * sin(s.view.z * 1.4 + t * 5.0);
    float amp = saturate(lerp(breath, max(level, 0.02), ease));
    float peak = clamp(band_at(s.peaks, where) * ease, 0.0, 1.08);
    float width = max(2.2, cell * 0.46);
    float half_w = width * 0.5;
    float3 color = lerp(k.cool, k.warm, saturate(rel.x));

    if (s.shown.z < 0.5) {
        float floor_y = s.bars.y + height * 0.80;
        float h = max(width * 0.65, amp * height * 0.72);
        float d = round_box(px - float2(x, floor_y - h * 0.5), float2(half_w, h * 0.5), half_w);
        c += k.glow * exp(-max(d, 0.0) * 0.22) * amp * 0.16;
        float up = saturate((floor_y - px.y) / max(h, 1.0));
        c = lerp(c, lerp(color * 0.84, k.tip, up), ramp(0.9, -0.6, d) * (0.48 + 0.48 * amp));
        if (peak > amp + 0.06) {
            float dot_d = length(px - float2(x, floor_y - (peak * height * 0.72 + 6.0)));
            c += k.tip * exp(-dot_d * 0.42) * 0.18 * ease;
            c = lerp(c, (float3)1, ramp(2.4, 0.9, dot_d) * 0.92 * ease);
        }
        float mirror_h = h * 0.30;
        float mirror = round_box(px - float2(x, floor_y + 4.0 + mirror_h * 0.5), float2(half_w, mirror_h * 0.5), half_w);
        float fade = saturate(1.0 - (px.y - floor_y - 4.0) / max(mirror_h, 1.0));
        return lerp(c, color, ramp(0.9, -0.6, mirror) * fade * 0.16 * (0.4 + 0.6 * amp));
    }
    float from_middle = abs(px.y - (s.bars.y + height * 0.50));
    float h = max(width * 0.55, amp * height * 0.84);
    float d = round_box(float2(px.x - x, from_middle), float2(half_w, h * 0.5), half_w);
    c += k.glow * exp(-max(d, 0.0) * 0.22) * amp * 0.16;
    c = lerp(c, lerp(color * 0.86, k.tip, saturate(from_middle / max(h * 0.5, 1.0))), ramp(0.9, -0.6, d) * (0.46 + 0.50 * amp));
    if (peak > amp + 0.06) {
        float dot_d = length(float2(px.x - x, from_middle - (peak * height * 0.42 + 6.0)));
        c = lerp(c, (float3)1, ramp(2.3, 0.85, dot_d) * 0.88 * ease);
    }
    return c + ramp(1.0, 0.0, from_middle) * ramp(0.0, 0.05, rel.x) * ramp(1.0, 0.95, rel.x) * 0.16;
}

float3 wave(float3 c, float2 px, float2 rel, Colors k) {
    float ease = s.play.x, time = s.view.z, height = s.bars.w;
    float ends = pow(max(sin(saturate(rel.x) * 3.14159265), 0.0), 0.68);
    float middle = s.bars.y + height * 0.52;
    float where = pow(abs(rel.x * 2.0 - 1.0), 1.2);
    float l = clamp(band_at(s.left, where), 0.0, 1.25);
    float r = clamp(band_at(s.right, where), 0.0, 1.25);
    float breath = 0.055 + 0.02 * sin(time * 1.1 + rel.x * 6.0);
    float a1 = lerp(breath, max(l, 0.10), ease) * ends;
    float a2 = lerp(breath * 0.85, max(r, 0.08), ease) * ends;
    float a3 = lerp(breath * 0.65, max(0.5 * (l + r), 0.06), ease) * ends;
    float y1 = middle - a1 * height * 0.58 * (0.58 + 0.42 * sin(rel.x * 11.5 - time * 2.2));
    float y2 = middle + a2 * height * 0.52 * (0.58 + 0.42 * cos(rel.x * 9.0 + time * 1.75 + 1.2));
    float y3 = middle - a3 * height * 0.36 * (0.52 + 0.48 * sin(rel.x * 14.5 - time * 2.75 + 2.4));

    float above = ramp(-1.0, 2.0, middle - px.y), below = ramp(-1.0, 2.0, px.y - middle);
    float f1 = pow(saturate((px.y - y1) / max(middle - y1, 1.0)), 0.75);
    c = lerp(c, lerp(k.tip, lerp(s.accent.rgb, k.cool, 0.45), f1), ramp(-1.0, 2.0, px.y - y1) * above * (1.0 - f1 * 0.78) * (0.26 + 0.20 * a1));
    float f2 = pow(saturate((y2 - px.y) / max(y2 - middle, 1.0)), 0.75);
    c = lerp(c, lerp(k.warm, lerp(s.mid.rgb, k.cool, 0.65), f2), ramp(-1.0, 2.0, y2 - px.y) * below * (1.0 - f2 * 0.78) * (0.24 + 0.18 * a2));
    c = lerp(c, k.cool, ramp(-1.0, 2.0, px.y - y3) * above * 0.12 * a3);

    float d1 = abs(px.y - y1), d2 = abs(px.y - y2), d3 = abs(px.y - y3);
    c += k.glow * exp(-d1 * 0.18) * (0.14 + 0.26 * a1);
    c += k.cool * exp(-d2 * 0.18) * (0.11 + 0.22 * a2);
    c += k.warm * exp(-d3 * 0.22) * (0.08 + 0.16 * a3);
    c = lerp(c, (float3)1, ramp(2.3, 0.5, d1) * (0.78 + 0.20 * a1));
    c = lerp(c, lerp(k.cool, (float3)1, 0.55), ramp(2.1, 0.5, d2) * 0.84);
    c = lerp(c, lerp(k.warm, (float3)1, 0.35), ramp(1.8, 0.45, d3) * 0.62);
    return c + ramp(1.1, 0.0, abs(px.y - middle)) * ends * (0.18 + 0.12 * s.play.y * ease);
}

float4 stage_fragment(Out v) : SV_Target0 {
    float2 px = v.uv * s.view.xy;
    float3 c = backdrop(v.uv, px, back_before, back_now, smooth_one);
    c += (grain.SampleLevel(tiled, px / 128.0, 0).r - 0.5) * 0.022;
    if (s.shown.w > 0.5 && s.cover.z > 8.0) c = card(c, px, cover_before, cover_now, smooth_one);
    if (s.track.x > 0.5 && s.progress.z > 20.0) c = progress(c, px);
    if (s.play.z > 0.5 && s.controls.z > 4.0) {
        for (int kind = 0; kind < 3; kind++) {
            float2 p = px - (s.controls.xy + float2(s.controls.w * (float)(kind - 1), 0.0));
            float4 b = button(p, s.controls.z * (kind == 1 ? 1.12 : 0.90), kind);
            c = lerp(c, b.rgb, b.a);
        }
    }
    if (s.shown.y > 0.5 && s.bars.z > 32.0 && s.bars.w > 24.0) {
        float2 rel = (px - s.bars.xy) / s.bars.zw;
        if (rel.x >= -0.02 && rel.x <= 1.02 && rel.y >= -0.22 && rel.y <= 1.32) {
            Colors k;
            k.cool = lerp(float3(0.84, 0.90, 0.99), s.accent.rgb, 0.18);
            k.warm = lerp(float3(0.99, 0.95, 0.92), s.highlight.rgb, 0.22);
            k.tip = float3(0.97, 0.98, 1.0);
            k.glow = lerp(s.accent.rgb, k.tip, 0.48);
            c = s.shown.z < 1.5 ? bars(c, px, rel, k) : wave(c, px, rel, k);
        }
    }
    return float4(saturate(c), 1.0);
}
