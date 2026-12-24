// @shader name("Cielo") tags(night, animated)
// @about("Un cielo nocturno: cada agente es una luz, y los tests en rojo traen tormenta.")
struct Params {
  // @range(0, 1) step(0.01) default(0.0) label("Tormenta")
  tormenta: f32,
  // @range(0, 8) step(1) default(4) label("Agentes")
  agentes: f32,
  // @range(0, 8) step(1) default(1) label("Esperan respuesta")
  esperan: f32,
  // @range(0, 3) step(0.01) default(1.0) label("Velocidad")
  velocidad: f32,
}

fn colina(x: f32, base: f32, alto: f32, semilla: f32) -> f32 {
  return base + alto * gnoise(vec2f(x * 1.6, semilla)) + alto * 0.3 * gnoise(vec2f(x * 5.0, semilla + 4.0));
}

fn shade(uv: vec2f, px: vec2f) -> vec4f {
  let t = frame.time * params.velocidad;
  let p = aspect_uv(px);
  let aspecto = frame.resolution.x / frame.resolution.y;
  let up = clamp(p.y + 0.5, 0.0, 1.0);
  let s = params.tormenta;

  let alto = mix(vec3f(0.004, 0.007, 0.028), vec3f(0.008, 0.010, 0.016), s);
  let bajo = mix(vec3f(0.075, 0.055, 0.190), vec3f(0.040, 0.048, 0.062), s);
  var col = mix(bajo, alto, pow(up, 0.55));

  let nube = fbm(vec2f(p.x * 1.4 + t * 0.02, p.y * 3.2 - t * 0.006), 4);
  let manto = smoothstep(0.10 - s * 0.45, 0.65 - s * 0.35, nube) * (0.35 + 0.65 * s);

  let celda = floor(px / (1.6 * max(frame.dpr, 1.0)));
  let h = hash12(celda);
  if (h > 0.9972) {
    let brillo = 0.55 + 0.45 * sin(t * 1.7 + h * 9000.0);
    col += vec3f(0.75, 0.85, 1.0) * brillo * up * (1.0 - manto) * (1.0 - s);
  }

  // Aurora when calm.
  let onda = 0.16 + 0.07 * gnoise(vec2f(p.x * 1.5 + t * 0.05, t * 0.03));
  let dy = p.y - onda;
  let rayos = 0.55 + 0.6 * gnoise(vec2f(p.x * 9.0, t * 0.12));
  col += mix(vec3f(0.03, 0.42, 0.26), vec3f(0.26, 0.08, 0.42), clamp(dy * 3.5, 0.0, 1.0))
    * smoothstep(-0.03, 0.03, dy) * exp(-max(dy, 0.0) * 6.0) * rayos * (1.0 - s);

  // Lightning: about one flash every few seconds at full storm.
  let turno = floor(t * 0.7);
  let cae = step(0.55, hash11(turno)) * s;
  let destello = cae * exp(-fract(t * 0.7) * 9.0);
  col = mix(col, mix(vec3f(0.030, 0.028, 0.060), vec3f(0.050, 0.056, 0.070), s), manto * 0.85);
  col += vec3f(0.55, 0.62, 0.85) * destello * (0.12 + manto * 0.5);

  let lejos = colina(p.x, -0.27, 0.10, 3.0);
  let cerca = colina(p.x + 5.0, -0.38, 0.09, 11.0);
  let borde = 1.5 / frame.resolution.y;
  col = mix(col, bajo * 0.35, 1.0 - smoothstep(lejos - borde, lejos + borde, p.y));

  // One light per agent; the first `esperan` pulse in amber.
  let n = i32(params.agentes);
  for (var i = 0; i < 8; i++) {
    if (i >= n) { break; }
    let fi = f32(i);
    let x = ((fi + 0.5) / params.agentes - 0.5) * aspecto * 0.82 + 0.025 * sin(t * 0.31 + fi * 1.9);
    let y = -0.10 + 0.075 * sin(t * 0.43 + fi * 2.3) + 0.03 * sin(fi * 5.1);
    let d = p - vec2f(x, y);
    var luz = vec3f(0.20, 0.75, 1.0);
    var fuerza = 0.85;
    if (fi < params.esperan) {
      luz = vec3f(1.0, 0.46, 0.08);
      fuerza = 1.1 + 0.7 * sin(t * 2.6);
    }
    let r2 = dot(d, d);
    col += luz * fuerza * (0.00016 / (r2 + 0.00006) + 0.0016 / (r2 + 0.02));
  }

  col = mix(col, vec3f(0.003, 0.004, 0.009), 1.0 - smoothstep(cerca - borde, cerca + borde, p.y));

  if (s > 0.0) {
    let carril = floor((p.x + p.y * 0.12) * 260.0);
    let gota = fract(p.y * 1.3 + t * 2.4 + hash11(carril) * 7.0);
    col += vec3f(0.20, 0.24, 0.30) * smoothstep(0.93, 1.0, gota) * s * 0.35;
  }
  let fin = linear_to_srgb(col / (1.0 + col * 0.30));
  return vec4f(fin + vec3f(grain(px, 0.012)), 1.0);
}
