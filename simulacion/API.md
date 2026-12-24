# `simulacion`

The CPU side of moving scenes: timelines, puppet skeletons and particles. Nothing here `needs` a
service or fails: malformed input gives `.None` or leaves that part out. All matrices are
column-major. All numbers written to buffers are little-endian. Seconds are the time of the scene.

`package.blood`: `Dep { name: "simulacion", caps: [.Fs, .Env] }` (the capabilities are only what
its dependency `biblioteca` declares).

```blood
pub const IDENTITY: [f32; 16]
pub fn multiply(a: [f32; 16], b: [f32; 16]) -> [f32; 16]
pub fn invert(m: [f32; 16]) -> [f32; 16]            // IDENTITY if it has no inverse
@derive(Copy, Eq, Show) pub struct BoneTrs { pub pos, pub rot /* radians */, pub scale: [f32; 3] }  // T * Rz * Ry * Rx * S
pub fn BoneTrs.to_matrix(t: BoneTrs) -> [f32; 16]
pub fn BoneTrs.from_matrix(m: [f32; 16]) -> BoneTrs
```

## Timelines

```blood
pub struct Track {                  // one "animation" object of scene.json
    pub name: str, pub fps: f32, pub length: f32 /* frames */, pub mode: TrackMode,
    pub wrap_loop: bool, pub relative: bool, pub starts_paused: bool,
    pub linked_to: Option<str>,     // property of the same object that it follows
    pub events: Vec<TrackEvent>, ..
}
@derive(Copy, Eq, Show) pub enum TrackMode { Loop, Mirror, Single }
@derive(Eq, Show) pub struct TrackEvent { pub frame: f32, pub name: str }

pub fn Track.from_json(animation: std.json.Value) -> Option<Track>   // .None without keyframes
pub fn Track.frame_at(t: Track, seconds: f32) -> f32
// `frame` is a frame, not seconds. A channel without keyframes keeps `base`.
pub fn Track.eval_f32(t: Track, frame: f32, base: f32) -> f32
pub fn Track.eval_vec2(t: Track, frame: f32, base: [f32; 2]) -> [f32; 2]
pub fn Track.eval_vec3(t: Track, frame: f32, base: [f32; 3]) -> [f32; 3]
pub fn Track.eval_vec4(t: Track, frame: f32, base: [f32; 4]) -> [f32; 4]
pub fn Track.resting_f32(t: Track, base: f32) -> Option<f32>
pub fn Track.largest_f32(t: Track, base: f32) -> f32

// The reference's `BoundTimeline`: a track of a layer property or shader constant.
pub struct BoundTrack { pub track: Track, pub scripted: Option<u64>, pub starts_paused: bool, .. }
// `leader` is the track that `track.linked_to` names; `scripted` its number in `guion`.
pub fn BoundTrack.new(move track: Track, leader: Option<Track>, scripted: Option<u64>) -> BoundTrack
pub fn BoundTrack.opening_sec(b: BoundTrack) -> f32
pub fn BoundTrack.frame(b: BoundTrack, seconds: f32, script_frames: [f32]) -> f32
pub fn BoundTrack.frame_due(mut b: BoundTrack, seconds: f32, script_frames: Option<[f32]>) -> Option<f32>
```

## Puppets

```blood
// Takes the skeleton, clips, attachments and morph targets out of `mdl`; the meshes stay.
pub fn Rig.take_from(mut mdl: formatos.MdlFile, animationlayers: [std.json.Value], user_props: std.BTreeMap<str, std.json.Value>) -> Option<Rig>
pub fn Rig.bone_count(r: Rig) -> u64
pub fn Rig.layer_sources(r: Rig) -> [u64]          // entry of `animationlayers` of each rig layer
pub fn Rig.clamp_bones(r: Rig, mut mesh: formatos.MdlSubmesh)   // Metal does not check indices: call it once per skinned mesh

pub fn Rig.set_layer_time(mut r: Rig, layer: u64, seconds: f32)       // scripted `rate`
pub fn Rig.set_animations(mut r: Rig, move animations: Vec<Animation>) // scripted layers
pub struct Animation { .. }                        // same fields as `guion.Animation`
pub fn Rig.describe(r: Rig) -> Puppet              // `guion.Puppet` without the layer name; modes are `formatos.MdlAnimationMode`
pub fn Rig.active_clips(r: Rig, seconds: f32) -> Vec<ActiveClip>       // { name: str, frame: f32, weight: f32 }

// `blends`: scripted `blend` by rig layer; `[]` for none. Evaluating the same time twice is free.
pub fn Rig.write_bones(mut r: Rig, seconds: f32, blends: [Option<f32>], mut out: [u8]) -> u64
pub fn Rig.bone_transforms(mut r: Rig, seconds: f32, blends: [Option<f32>]) -> [[f32; 16]]
pub fn Rig.has_attachments(r: Rig) -> bool
pub fn Rig.attachment(mut r: Rig, name: str, seconds: f32, blends: [Option<f32>]) -> Option<[f32; 16]>
pub fn Rig.has_bone_alpha(r: Rig) -> bool
pub fn Rig.bone_alphas(r: Rig, seconds: f32, blends: [Option<f32>], mut out: Vec<f32>)     // one per bone
pub fn Rig.blend_weights(r: Rig, seconds: f32, blends: [Option<f32>], mut out: Vec<f32>)   // g_BlendMap, padded to vec4
pub fn Rig.morph_weights(r: Rig, seconds: f32, blends: [Option<f32>], mut out: Vec<f32>)   // one per target
pub fn Rig.morph_offset(r: Rig, weights: [f32], slot: u32) -> [f32; 3]  // to add to the rest position
```

`write_bones` writes `uniform mat4x3 g_Bones[BONECOUNT]` in std140: `BONE_BYTES` (64) per bone, four
columns of three `f32` and a zero. It returns the bytes written: whole bones only, as many as fit.
`clamp_bones` covers bone indices only: nobody checks yet that the triangle indices of a mesh are
below its number of vertices.

## Particles

A `particles/*.json` and its children are one flat list of systems, parents first, in drawing order.

```blood
let loader = simulacion.ParticleLoader.new(path, options, object.instanceoverride, user_props)
while loader.next() is .Some(path) {
    // Read `path`, its material and its texture. Cannot be read? `continue`.
    if loader.add(move preset, user_props) is .Some(index) { /* GPU resources of systems[index] */ }
}
let .Some(particles) = loader.finish() else { /* leave the object out */ }
```

```blood
pub struct ParticleOptions {
    pub color: [f32; 3] = 1, pub brightness: f32 = 1, pub alpha: f32 = 1,   // of the scene object
    pub ortho_height: f32 = 1080, pub fov: f32 = 50 /* degrees */,
    pub density: f32 = 1 /* quality, 0.25..1 */,
    pub seed: u64 = 1               // reference: `object.id`, or its index + 1
    pub refraction: bool = true     // whether there is a copy of the canvas to refract
}
pub struct Preset {
    pub definition: biblioteca.ParticleDefinition,
    pub pass: biblioteca.MaterialPass = {},           // first pass of `definition.material`
    pub texture: ParticleTexture = {},
    pub normals: NormalMap = .None,                   // texture slot 1, only if `refracts(pass)`
}
pub struct ParticleTexture {
    pub width: u32 = 1, pub height: u32 = 1,          // of the image, without padding
    pub uv_scale: [f32; 2] = [1, 1],                  // image size / texture size
    pub channels: Channels = .Rgba,                   // .R8 and .Rg8 as uploaded
    pub frames: Vec<[f32; 4]> = [], pub frame_aspect: Option<f32> = .None, // see `set_sheet`
    pub missing: bool = false,                        // drawn with the fallback glow
}
pub fn ParticleTexture.set_sheet(mut t: ParticleTexture, file: formatos.TexFile)
@derive(Copy, Eq, Show) pub enum Channels { Rgba, R8, Rg8 }
@derive(Copy, Eq, Show) pub enum NormalMap { None, Rg, Rgba }   // Rgba: X in alpha, Y in green
pub fn refracts(pass: biblioteca.MaterialPass) -> bool

pub fn ParticleLoader.new(path: str, options: ParticleOptions, instance_override: Option<std.json.Value>, user_props: std.BTreeMap<str, std.json.Value>) -> ParticleLoader
pub fn ParticleLoader.next(mut l: ParticleLoader) -> Option<str>
pub fn ParticleLoader.add(mut l: ParticleLoader, move preset: Preset, user_props: std.BTreeMap<str, std.json.Value>) -> Option<u64>
pub fn ParticleLoader.finish(move l: ParticleLoader) -> Option<Particles>

pub struct Particles { pub systems: Vec<ParticleSystem> }       // [0] is the root
// Once per frame. `model` is the world matrix of the object; `cursor` is in world space.
pub fn Particles.update(mut p: Particles, seconds: f32, model: [f32; 16], cursor: Option<[f32; 3]>)
pub fn Particles.uses_cursor(p: Particles) -> bool
pub fn Particles.needs_scene_capture(p: Particles) -> bool
pub fn Particles.spawn(p: Particles, seconds: f32, seed: u64) -> Particles   // thisScene.createLayer

pub struct ParticleSystem {
    pub parent: Option<u64>,        // index in `systems`
    pub color: [f32; 3], pub brightness: f32, pub alpha: f32,   // scripts may change them
    pub custom_shader: bool,        // set it when the material has its own shader
    pub model: [f32; 16],           // set by `update`
    pub max_count: u64,             // 0..=4096: size the buffers with max(1, max_count)
    pub refracts: bool, ..
}
pub fn ParticleSystem.live(s: ParticleSystem) -> u64
pub fn ParticleSystem.has_sheet(s: ParticleSystem) -> bool      // combo SPRITESHEET
pub fn ParticleSystem.is_trail(s: ParticleSystem) -> bool       // combos THICKFORMAT, TRAILRENDERER
pub fn ParticleSystem.write_uniforms(s: ParticleSystem, vp: [f32; 16], mut out: [u8]) -> u64
pub fn ParticleSystem.write_instances(s: ParticleSystem, mut out: [u8]) -> u32   // instances to draw
pub fn ParticleSystem.write_vertices(s: ParticleSystem, mut out: [u8]) -> u32    // vertices to draw
pub fn ParticleSystem.render_var0(s: ParticleSystem) -> [f32; 4]     // g_RenderVar0
pub fn ParticleSystem.render_var1(s: ParticleSystem) -> [f32; 4]     // g_RenderVar1
```

### Stock shaders (`PARTICLE_WGSL`, `PARTICLE_REFRACT_WGSL`)

Draw 6 vertices per instance, triangle list, no culling. The write functions drop what does not fit
in `out`.

Instance, `INSTANCE_BYTES` = 64, step per instance:

| Attribute | Offset | Type | Content |
|---|---|---|---|
| 0 `pos_rot` | 0 | `f32x4` | local position; `w` is 0 for a sprite, 1 for a trail, `2 + taper` for a rope segment |
| 1 `axis_size` | 16 | `f32x4` | unit up axis `x y`, width, height |
| 2 `color_rgba` | 32 | `f32x4` | |
| 3 `uv_rect` | 48 | `f32x4` | `u0 v0 u1 v1` |

Uniforms, `UNIFORM_BYTES` = 160: `model: mat4` at 0, `vp: mat4` at 64, `tint: vec4` at 128,
`params: vec4` at 144 (channel mode 0 RGBA, 1 R8, 2 RG8; normal mode 0 none, 1 RG, 2 RGBA;
refraction amount; overbright).

### Materials with their own shader

Draw what `write_vertices` returns, triangle list, no instancing. `VERTEX_BYTES` = 68, six per
particle, so `6 * 68 * max(1, max_count)` bytes:

| Attribute | Offset | Type | Content |
|---|---|---|---|
| 0 `a_Position` | 0 | `f32x3` | centre of the particle, local |
| 5 `a_TexCoordVec4` | 12 | `f32x4` | corner `u v`, rotation Z, half size |
| 7 `a_Color` | 28 | `f32x4` | already tinted |
| 8 `a_TexCoordC2` | 44 | `f32x2` | rotation X and Y (0) |
| 9 `a_TexCoordVec4C1` | 52 | `f32x4` | velocity, age from 0 to 1 |

### Blending (`pass.blending`)

`additive`: colour `SrcAlpha, One`, alpha `Zero, One`. `screen`: colour `One, OneMinusSrc`, alpha
`One, OneMinusSrcAlpha`. Anything else: colour `SrcAlpha, OneMinusSrcAlpha`, alpha
`One, OneMinusSrcAlpha`.
