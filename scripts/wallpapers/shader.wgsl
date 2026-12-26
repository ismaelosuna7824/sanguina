// @shader name("Two flat colors, a second each")
fn shade(uv: vec2f, px: vec2f) -> vec4f {
  return vec4f(mix(vec3f(16.0, 208.0, 16.0), vec3f(208.0, 16.0, 208.0), step(0.5, fract(frame.time / 2.0))) / 255.0, 1.0);
}
