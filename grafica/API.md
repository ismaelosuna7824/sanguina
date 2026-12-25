# grafica API

Everything lives in `namespace grafica`. Dependents need `Dep { name: "grafica", allow_ffi: true }`.
The bridge is `pub extern service Metal`: functions that reach the GPU say `needs { grafica.Metal }`, and the
root does `provide { grafica.Metal } { ... }`. Use a `Gpu` from one thread only.

Handles (`Texture`, `Sampler`, `Buffer`, `Pipeline`, `Font`, `Video`) are `@derive(Copy, Eq)` ids with a
generation: a freed handle is refused, never reused by mistake. `X.NONE` is "no handle"; `h.is_none()`.

## Gpu

```blood
pub linear struct Gpu
pub fn Gpu.open() -> Gpu needs { Metal } fails { Error }
/// Waits for the GPU and frees everything.
pub fn Gpu.close(move g: Gpu) needs { Metal }
/// Waits until the GPU is idle (when pausing, or to free memory at once).
pub fn Gpu.wait_idle(mut g: Gpu) needs { Metal }
pub fn Gpu.stats(mut g: Gpu) -> Stats needs { Metal }
/// Text of the last GPU fault (a shader that never ended...), once.
pub fn Gpu.take_fault(mut g: Gpu) -> Option<str> needs { Metal }

@derive(Copy) pub struct Stats {
    pub frames: u64          // finished by the GPU
    pub gpu_ms: f64          // GPU time of the last finished frame
    pub gpu_seconds: f64     // of all of them
    pub texture_bytes: u64   // allocated by Metal for live textures
    pub buffer_bytes: u64
    pub faults: u64
}

pub enum Error {
    NoDevice
    Texture { why: str }     // same cases as RenderError::TextureUpload
    BadHandle { what: str }
    BadCommand { index: u64, why: str }   // `index` counts the frame's commands
    Video { why: str }
    Font { why: str }
    Layer { why: str }
}
```

## Textures

```blood
@derive(Copy, Eq, Show) pub enum Format { Rgba8, Bgra8, R8, Rg8, Rgba16f, Depth32f, Bc1, Bc2, Bc3 }

/// `GpuTexture` without the pixels. Sizes are (width, height).
@derive(Copy) pub struct TextureInfo {
    pub texture_size: (u32, u32)
    pub depth: u32           // slices of a 3D texture; 1 for the others
    pub image_size: (u32, u32)
    pub natural_size: (u32, u32)
    pub shader_size: Option<(u32, u32)>
    pub flags: u32
    pub uv_scale: [f32; 2]
    pub format: Format
    pub is_bc: bool
    pub we_format_id: u32
    pub levels: u32
    pub sampler: Sampler     // the texture's own
}
pub fn TextureInfo.resolution(i: TextureInfo) -> [f32; 4]   // g_TextureNResolution
pub fn TextureInfo.texel(i: TextureInfo) -> [f32; 4]        // g_TextureNTexel

/// `None` for a freed handle.
pub fn Gpu.info(g: Gpu, t: Texture) -> Option<TextureInfo>
pub fn Gpu.set_shader_size(mut g: Gpu, t: Texture, size: Option<(u32, u32)>)
pub fn Gpu.set_natural_size(mut g: Gpu, t: Texture, size: (u32, u32))
/// The memory goes when the frames in flight that use it end. Freeing twice does nothing.
pub fn Gpu.free_texture(mut g: Gpu, t: Texture) needs { Metal }

/// `from_tex_image_capped`. An `image` out of range is the first one, as in the reference.
/// A file whose mipmaps have depth > 1 (flag 0x40, colour tables) becomes a 3D texture: never reduced, clamped and
/// linear on the three axes whatever its flags, with the mipmaps of the file only. Blocks are decoded to `Rgba8`.
/// At most MAX_VOLUME_SIDE (2048) per side and MAX_VOLUME_BYTES (256 MiB) as RGBA8.
pub fn Gpu.load_tex(mut g: Gpu, tex: formatos.TexFile, image: u64, max_dim: Option<u32>) -> Texture needs { Metal } fails { Error }
/// `flags` are `.tex` flags; they choose the sampler. Fails if `rgba` is too short.
pub fn Gpu.load_rgba(mut g: Gpu, width: u32, height: u32, rgba: [u8], flags: u32) -> Texture needs { Metal } fails { Error }
pub fn Gpu.load_rgba_mipmapped(mut g: Gpu, width: u32, height: u32, rgba: [u8], flags: u32) -> Texture needs { Metal } fails { Error }
pub fn Gpu.solid(mut g: Gpu, rgba: [u8; 4]) -> Texture needs { Metal } fails { Error }
pub fn Gpu.soft_glow(mut g: Gpu, size: u32) -> Texture needs { Metal } fails { Error }
/// Replaces level 0 of an `Rgba8` texture, in order with the frames.
pub fn Gpu.write_rgba(mut g: Gpu, t: Texture, rgba: [u8]) needs { Metal } fails { Error }

/// Colour or depth target; sides of 0 become 1. Contents start as zeros. Sampler: clamp + linear.
pub struct TargetDesc {
    pub width: u32
    pub height: u32
    pub format: Format = .Rgba8
    pub shader_size: Option<(u32, u32)> = .None
    pub sampler: SamplerDesc = SamplerDesc.CLAMP
    pub mipmaps: bool = false     // whole chain, filled with Frame.generate_mipmaps
    // Lossy compression in half the memory (GPU family Apple8, M2 or later). Ignored for depth, with mipmaps and under
    // 250 000 pixels. Everything else works the same: passes, copies to exact targets, read_rgba.
    pub compact: bool = false
}
pub fn Gpu.target(mut g: Gpu, d: TargetDesc) -> Texture needs { Metal } fails { Error }

/// Waits for the GPU and returns RGBA8 rows, the slices of a 3D texture one after the other. Any 8-bit colour format.
pub fn Gpu.read_rgba(mut g: Gpu, t: Texture) -> Vec<u8> needs { Metal } fails { Error }
/// The `id<MTLTexture>` as a number, for code that reads it from its own queue on the system's default device. Waits for
/// every submitted frame. Borrowed: valid until `free_texture`; finish reading before you submit a frame that draws to
/// `t`. 0 for a layer, a video texture or a dead handle.
pub fn Gpu.native_texture(mut g: Gpu, t: Texture) -> u64 needs { Metal }

@derive(Copy, Eq) pub struct SamplerDesc { pub linear: bool = true, pub mip_linear: bool = true, pub repeat: bool = false }
SamplerDesc.CLAMP, .REPEAT, .NEAREST_CLAMP, .TEXT (linear, nearest mip, clamp)
pub fn SamplerDesc.from_tex_flags(flags: u32) -> SamplerDesc
/// Cached for the life of the `Gpu`: nothing to free.
pub fn Gpu.sampler(mut g: Gpu, d: SamplerDesc) -> Sampler needs { Metal }

pub fn reduced_size(width: u32, height: u32, max_dim: Option<u32>) -> (u32, u32)
pub fn texture_cache_key(path: str) -> str
```

## Buffers

For geometry that rarely changes. What changes every frame is cheaper as frame data (below).

```blood
pub fn Gpu.vertex_buffer(mut g: Gpu, bytes: [u8]) -> Buffer needs { Metal } fails { Error }
pub fn Gpu.index_buffer(mut g: Gpu, indices: [u16]) -> Buffer needs { Metal } fails { Error }
/// In order with the frames; `offset + bytes.len()` must fit.
pub fn Gpu.write_buffer(mut g: Gpu, b: Buffer, offset: u64, bytes: [u8]) needs { Metal } fails { Error }
pub fn Gpu.free_buffer(mut g: Gpu, b: Buffer) needs { Metal }
```

## Pipelines

```blood
@derive(Copy, Eq) pub enum Factor { Zero, One, Src, OneMinusSrc, SrcAlpha, OneMinusSrcAlpha, Dst, OneMinusDst, DstAlpha, OneMinusDstAlpha }
@derive(Copy, Eq) pub enum BlendOp { Add, Subtract, ReverseSubtract, Min, Max }
@derive(Copy, Eq) pub struct BlendPart { pub src: Factor, pub dst: Factor, pub op: BlendOp = .Add }
@derive(Copy, Eq) pub struct Blend { pub color: BlendPart, pub alpha: BlendPart }
Blend.REPLACE, Blend.ALPHA (wgpu ALPHA_BLENDING), Blend.PREMULTIPLIED (live2d normal), Blend.OPAQUE_KEEP_ALPHA (3D
models), Blend.ADD_KEEP_ALPHA (bloom, live2d additive), Blend.MULTIPLY_KEEP_ALPHA (live2d multiplicative)
pub fn Blend.from_we(name: str) -> Blend           // blend_state_from_we; pass "translucent" for None
pub fn Blend.from_particle(name: str) -> Blend     // particle_blend_state

@derive(Copy, Eq) pub enum Compare { Always, LessEqual, Less, Never }
@derive(Copy, Eq) pub struct Depth { pub compare: Compare = .LessEqual, pub write: bool = false, pub bias: f32 = 0.0, pub bias_slope: f32 = 0.0 }

@derive(Copy, Eq) pub enum VertexFormat { Float, Float2, Float3, Float4, UInt4 }
/// Which stream an attribute comes from: per vertex (MSL buffer 30) or per instance (buffer 29).
@derive(Copy, Eq) pub enum Stream { Vertex, Instance }
@derive(Copy, Eq) pub struct Attribute { pub location: u32, pub format: VertexFormat, pub offset: u32, pub stream: Stream = .Vertex }
pub struct VertexLayout { pub attributes: Vec<Attribute> = [], pub stride: u32 = 0, pub instance_stride: u32 = 0 }

pub struct PipelineDesc {
    pub source: str                       // MSL, or HLSL on Windows
    pub vertex: str                       // entry points, such as traductor.VERTEX_ENTRY
    pub fragment: str
    pub layout: VertexLayout = VertexLayout {}      // empty: no vertex data, use [[vertex_id]]
    pub format: Format = .Rgba8           // of the colour target; Gpu.LAYER_FORMAT for a layer
    pub blend: Blend = Blend.REPLACE
    pub write_mask: u8 = 15               // RED 1, GREEN 2, BLUE 4, ALPHA 8
    pub depth: Option<Depth> = .None      // .Some exactly when the pass has a depth target
    pub cull_back: bool = false           // front faces are counter-clockwise
}
/// Starts compiling in the background and returns at once. The same source is compiled once, and the same
/// description returns the same handle: call `release_pipeline` once per `pipeline` call.
pub fn Gpu.pipeline(mut g: Gpu, d: PipelineDesc) -> Pipeline needs { Metal }
pub enum PipelineState { Compiling, Ready, Failed { log: str } }
pub fn Gpu.pipeline_state(mut g: Gpu, p: Pipeline) -> PipelineState needs { Metal }
/// Waits for every pipeline that is still compiling. Call it at the end of a load.
pub fn Gpu.wait_pipelines(mut g: Gpu) needs { Metal }
pub fn Gpu.release_pipeline(mut g: Gpu, p: Pipeline) needs { Metal }
```

A slot is 2D, cube or 3D by what the MSL declares, and `PipelineDesc` has no field for it: `texture2d<float>`,
`texturecube<float>` or `texture3d<float> t [[texture(N)]]`, always with `sampler s [[sampler(N)]]`.

MSL conventions: uniforms at buffer 0 of each stage, vertex data at buffer 30 (`[[stage_in]]`), per-instance data
at buffer 29, texture N with sampler N. The primitive is always a triangle list.

## Frames

A `Frame` only holds bytes: recording needs no service and never fails. Keep one and reuse it, so that a frame
allocates nothing. Mistakes show in `submit`, which checks everything before it touches Metal and then
submits nothing.

```blood
pub struct Frame
pub fn Frame.new() -> Frame
/// Empties it, keeping its memory. `submit` does it too.
pub fn Frame.clear(mut f: Frame)

@derive(Copy) pub enum Load { Keep, Clear { r: f32, g: f32, b: f32, a: f32 }, DontCare }
@derive(Copy) pub enum DepthLoad { Keep, Clear { depth: f32 }, DontCare }
@derive(Copy) pub struct Pass {
    pub color: Texture                    // a target, or a layer
    pub load: Load = .Keep
    pub depth: Texture = Texture.NONE     // a Depth32f target of the same size
    pub depth_load: DepthLoad = .Keep
    pub keep_depth: bool = true           // false: discard it at the end
}
pub fn Frame.begin_pass(mut f: Frame, p: Pass)
pub fn Frame.end_pass(mut f: Frame)
pub fn Frame.set_viewport(mut f: Frame, x: u32, y: u32, width: u32, height: u32)   // whole target by default
pub fn Frame.set_scissor(mut f: Frame, x: u32, y: u32, width: u32, height: u32)    // must lie in the target

pub fn Frame.set_pipeline(mut f: Frame, p: Pipeline)
@derive(Copy, Eq) pub enum Stage { Vertex, Fragment, Both }
/// Binds a texture with its own sampler.
pub fn Frame.set_texture(mut f: Frame, stage: Stage, index: u32, t: Texture)
/// After `set_texture`, to use another sampler.
pub fn Frame.set_sampler(mut f: Frame, stage: Stage, index: u32, s: Sampler)
/// The bytes are copied into the frame; short blocks are padded to 16.
pub fn Frame.set_uniforms(mut f: Frame, stage: Stage, bytes: [u8])
pub fn Frame.set_vertices(mut f: Frame, bytes: [u8])                      // stream Vertex, frame data
pub fn Frame.set_vertex_buffer(mut f: Frame, b: Buffer, offset: u64)
pub fn Frame.set_instances(mut f: Frame, bytes: [u8])                     // stream Instance, frame data
pub fn Frame.set_instance_buffer(mut f: Frame, b: Buffer, offset: u64)
pub fn Frame.set_indices(mut f: Frame, indices: [u16])                    // frame data
pub fn Frame.set_index_buffer(mut f: Frame, b: Buffer)

pub fn Frame.draw(mut f: Frame, vertices: u32, instances: u32)
pub fn Frame.draw_range(mut f: Frame, first_vertex: u32, vertices: u32, first_instance: u32, instances: u32)
pub fn Frame.draw_indexed(mut f: Frame, first_index: u32, indices: u32, base_vertex: u32, instances: u32)

/// Between passes. Copies the top left area both have, level 0; the formats must be equal, and neither is 3D.
pub fn Frame.copy_texture(mut f: Frame, from: Texture, to: Texture)
pub fn Frame.generate_mipmaps(mut f: Frame, t: Texture)

pub fn Gpu.submit(mut g: Gpu, mut f: Frame) -> Submitted needs { Metal } fails { Error }
/// `skipped_draws`: their pipeline is still compiling or failed. `presented`: false when a layer had no
/// drawable, whose passes are then skipped.
@derive(Copy, Eq, Show) pub struct Submitted { pub draws: u32, pub skipped_draws: u32, pub presented: bool }
```

- Every pass starts without pipeline, bindings, scissor or viewport of the one before. Within a pass they stay
  until replaced, also over `set_pipeline`.
- A 2D or cube slot that the shader reads and nobody set, and any texture in a cube slot, reads opaque white (the
  reference's `fallback_white`).
- A 3D slot that nobody set answers the colour it is asked with (within 4 of 255 near the ends of the range), so a
  missing colour table changes nothing.
- A 2D texture in a 3D slot, or a 3D one in a 2D slot, refuses the frame. Compare `TextureInfo.depth` when you choose
  the textures of a material, and leave the slot unset if they do not agree.
- `submit` refuses: dead handles, a target read by its own pass, 2D and 3D textures in each other's slots, formats or depth that do not match the pipeline,
  uniforms shorter than the shader's block, vertex, instance or index data that end before the draw does, any index
  past the vertices, a scissor outside of the target.
- Two frames can be in flight; `submit` waits for the oldest one.

## Layers

```blood
pub const Gpu.LAYER_FORMAT: Format = .Bgra8
/// `layer` is a `CAMetalLayer *` that outlives the handle. It is configured here (device, format, opaque, two
/// drawables, size). The handle works as the `color` of a pass; `submit` presents it.
pub fn Gpu.attach_layer(mut g: Gpu, layer: u64, width: u32, height: u32) -> Texture needs { Metal } fails { Error }
pub fn Gpu.resize_layer(mut g: Gpu, t: Texture, width: u32, height: u32) needs { Metal } fails { Error }
```
`free_texture` detaches it.

## Sprite sheets

```blood
@derive(Copy) pub struct ShownSize { pub scale: f32, pub size: Option<[f32; 2]> = .None }
pub struct SpriteSheet {
    pub frames: Vec<formatos.TexSpriteFrame>
    pub frame_size: [f32; 2]
    pub total_duration: f32
    pub pages: Vec<Texture>
    pub page_sizes: Vec<(u32, u32)>
}
/// `None` for 3D textures too.
pub fn SpriteSheet.load(mut g: Gpu, tex: formatos.TexFile, shown: [ShownSize]) -> Option<SpriteSheet> needs { Metal }
pub fn SpriteSheet.free(s: SpriteSheet, mut g: Gpu) needs { Metal }
pub fn frame_duration(f: formatos.TexSpriteFrame) -> f32
```

## Video textures

```blood
/// `mp4` is `TexFile.video_mp4_bytes()`. No sound. Reduced to `max_dim`.
pub fn Gpu.open_video(mut g: Gpu, mp4: [u8], flags: u32, max_dim: Option<u32>) -> Video needs { Metal } fails { Error }
pub fn Gpu.video_texture(g: Gpu, v: Video) -> Texture     // same handle for the life of the video
pub fn Gpu.video_seconds(g: Gpu, v: Video) -> f64
/// Asks for the frame at `seconds` of scene time, which loops. A video nobody asks does no work, so a
/// paused scene pauses it.
pub fn Gpu.request_video(mut g: Gpu, v: Video, seconds: f64) needs { Metal }
pub fn Gpu.video_has_started(mut g: Gpu, v: Video) -> bool needs { Metal }
/// Waits (2 s at most) for the frames asked for: offscreen rendering and tests.
pub fn Gpu.wait_videos(mut g: Gpu) needs { Metal }
pub fn Gpu.free_video(mut g: Gpu, v: Video) needs { Metal }   // and its texture
```
`submit` shows the newest decoded frame by itself. Until the first one the texture is transparent.

## Text

```blood
pub fn Gpu.font(mut g: Gpu, bytes: [u8]) -> Font needs { Metal } fails { Error }
/// The file name of `path` in the system's font folders, or else Arial or Geneva.
pub fn Gpu.system_font(mut g: Gpu, path: str) -> Font needs { Metal } fails { Error }
pub fn Gpu.free_font(mut g: Gpu, f: Font) needs { Metal }

@derive(Copy, Eq) pub enum AlignH { Left, Center, Right }
@derive(Copy, Eq) pub enum AlignV { Top, Center, Bottom }
pub fn AlignH.parse(name: str) -> AlignH     // "center" and unknown names: Center
pub fn AlignV.parse(name: str) -> AlignV
pub struct TextConfig {
    pub text: str = ""                       // initial
    pub box_size: [f32; 2] = [256.0, 64.0]
    pub padding: f32 = 0.0
    pub point_size: f32 = 24.0
    pub align_h: AlignH = .Center
    pub align_v: AlignV = .Center
    pub background: Option<[f32; 3]> = .None // colour * brightness, when opaque
    pub max_width: Option<f32> = .None       // maxwidth, when limitwidth
    pub max_rows: Option<u32> = .None        // maxrows, when limitrows
    pub ellipsis: bool = false
}
@derive(Copy) pub enum TextRoom {
    Grows                                    // TextQuadRenderer::new
    /// new_for_effects: the texture handle never changes. `local_effects` is `effects_ignore_text_size`.
    Fixed { local_effects: bool, scripted: bool }
}
pub struct Text
pub fn Text.new(mut g: Gpu, font: Font, move config: TextConfig, room: TextRoom) -> Text needs { Metal } fails { Error }
pub fn Text.free(move t: Text, mut g: Gpu) needs { Metal }
/// Rasterizes only when the text or the tint changed. True if there is something to draw.
pub fn Text.sync(mut t: Text, mut g: Gpu, text: str) -> bool needs { Metal } fails { Error }
pub fn Text.sync_tinted(mut t: Text, mut g: Gpu, text: str, rgb: [f32; 3]) -> bool needs { Metal } fails { Error }
pub fn Text.texture(t: Text) -> Texture      // `Grows` replaces it when the text needs more room
pub fn Text.text_size(t: Text) -> [f32; 2]
/// (x0, x1, y0, y1) in the layer's space.
pub fn Text.quad_bounds(t: Text) -> [f32; 4]
pub fn Text.text_bounds(t: Text) -> [f32; 4]
/// The pipeline of the text quad for a target. Release it like any other.
pub fn Gpu.text_pipeline(mut g: Gpu, format: Format, depth: Option<Depth>) -> Pipeline needs { Metal }
/// Records the quad in the current pass. `mvp` is column major.
pub fn Text.draw(t: Text, mut f: Frame, p: Pipeline, mvp: [f32; 16], color: [f32; 3], brightness: f32, alpha: f32)
```

### Glyphs for other layouts

`Text` advances by whole pixels. For tracked or tabular text, measure and place the glyphs yourself.

```blood
/// A character's glyph, in pixels from its origin, y up. `font` is the fallback one when the font lacks it.
@derive(Copy, Show) pub struct Glyph { pub font: Font, pub id: u32, pub advance: f32, pub x: f32, pub y: f32, pub width: f32, pub height: f32 }
/// One per character, without kerning. `px` is limited to 1..1024 in the three functions.
pub fn Gpu.glyphs(mut g: Gpu, f: Font, px: f32, chars: [u32]) -> Vec<Glyph> needs { Metal }
/// Above the baseline (positive), below it (negative), and a whole line. Zeros for a dead font.
@derive(Copy, Show) pub struct LineMetrics { pub ascent: f32, pub descent: f32, pub height: f32 }
pub fn Gpu.line_metrics(g: Gpu, f: Font, px: f32) -> LineMetrics
/// A glyph's origin, in pixels from the top left corner, y down; fractions count.
@derive(Copy) pub struct GlyphAt { pub font: Font, pub id: u32, pub x: f32, pub y: f32 }
/// Coverage, a byte per pixel, without the boost of `Text` (coverage^0.72). Cuts what falls outside; fails for a
/// dead font, a side of 0 or one over MAX_SIDE.
pub fn Gpu.draw_glyphs(mut g: Gpu, px: f32, glyphs: [GlyphAt], width: u32, height: u32) -> Vec<u8> needs { Metal } fails { Error }
```

## Comparison

```blood
@derive(Copy, Show) pub struct Comparison { pub width: u32, pub height: u32, pub mae: f64, pub rmse: f64, pub psnr_db: f64, pub ssim: f64, pub p99: u8, pub max: u8 }
pub fn compare_rgba(width: u32, height: u32, reference: [u8], candidate: [u8]) -> Comparison fails { Error }
/// The differences of the colour channels, four times stronger.
pub fn difference_rgba(reference: [u8], candidate: [u8]) -> Vec<u8>
```
