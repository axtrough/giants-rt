# Native renderer: the engine's own draw path

The plan: draw the game from the Alchemy engine's own meshes, materials and matrices with a native
D3D12 renderer (real G-buffer, PBR, ray traced lighting), instead of from the emulated Xenos GPU
commands. This file records what is mapped so far. Everything here was found on 2026-12-21 in the
image dumped with `--dump_xex_image=<file>` (rexglue-sdk-dxr), the generated code's PowerPC
comments and runtime logs of `src/hooks/native_draw_probe.cpp` (`--native_draw_log=true`, in a
level).

## Finding things without Ghidra

- `--dump_xex_image=giants_image.bin` writes the decrypted, unpacked image (7,667,712 bytes, base
  0x82000000). Class names are plain strings in it (`igGeometryAttr` at 0x82113C7C, ...).
- The generated C++ keeps every PowerPC instruction as a comment. A short script that follows
  `lis` + `addi`/`ori`/load offsets per function gives each function's absolute references and its
  `bl` calls: a string's users, then the meta-object registration, then the class's vtable.
- Alchemy registers each class with sub_82274688 (r3 the meta object's storage, r5 the parent's
  registration, r7 the name, r8 the instance size). The same function builds a stack instance
  first, whose first word is the class's vtable.

## The draw path

| What | Address | Notes |
|---|---|---|
| igGeometryAttr meta registration | sub_8232AF90 | instance size 44, parent igDrawableAttr (sub_82326160) |
| igGeometryAttr vtable | 0x82114550 | 25 slots |
| igGeometryAttr::draw(ctx) | sub_8232E5E0 (slot 16) | binds the arrays, calls igVisualContext::draw |
| igGeometryAttr: create GPU arrays | sub_8232E328 (slot 19) | ctx->createVertexArray sub_822F6730 |
| igGeometryAttr: release | sub_8232E6C8 (slot 18) | sub_822F6868 / sub_822F7408 |
| primitive count | sub_8232E860 | +28, or from the array's count and type (sub_8231E598) |
| igVisualContext::draw(type, count, first) | sub_822FC560 | r4 primitive type, r5 primitive count, r6 first index |
| igVisualContext: set vertex array | sub_822FC970 | the index array handle goes to ctx+676 |
| XDK D3DDevice_DrawIndexedVertices | sub_823E07F8 | device = *(ctx+2596)+12 |
| XDK D3DDevice_DrawVertices | sub_823E03E0 | |
| global visual context pointer | 0x826F42A0 | |

Measured in a level: about 545 igVisualContext::draw calls a frame, 176,000 primitives; primitive
type 3 (triangle lists, 87 %) and 4 (strips).

## Objects

**igGeometryAttr** (44 bytes): +0 vtable, +16 igVertexArray*, +20 igIndexArray* (0: not
indexed), +24 first index, +28 primitive count (0: from the arrays), +32 vertex array handle,
+36 index array handle (both made on first draw).

**igVertexArray** (vtable 0x82110050): +8 vertex count, +12 flags (0x80000004), +20 pointer to the
data block, +24 igVertexFormat*, +28 primitive type (3 triangle list).

**igIndexArray** (vtable 0x821104D0): +8 index count, +20 pointer to the data block, +24 a shared
platform object, +28 primitive type, +44 the count again. Indices are 16-bit big-endian.

**Data block** (both arrays): `{0x10000000 | byte size, guest address of the data, 1}`. Checked:
0x1890 vertices x 36 bytes = 0x37440, the block's size.

**igVertexFormat** (vtable 0x8210FCF8): +8 stride, +16 its elements, 12 bytes each, ended by type
0x2C: word 0 type << 24, word 1 usage << 24 | usage index << 16, word 2 offset << 16.

| Type | Meaning (from the data) |
|---|---|
| 0x02 | float3 |
| 0x03 | float4 |
| 0x05 | 4 bytes, D3DCOLOR (FF7F7F7F seen) |
| 0x28 | 4 bytes, DEC3N normal: x bits 0-9, y 10-19, z 20-29, signed, / 511 (unit length on every sample) |
| 0x2A | half2 |

| Usage | Meaning |
|---|---|
| 0 | position |
| 1 | normal |
| 2 | tangent (float4, w = 1) |
| 4 | colour |
| 5 | texture coordinate (index 1: the lightmap's) |

The level's meshes use two formats:
- 36 bytes: uv0 half2 @0, position float3 @4, normal @16, tangent float4 @20.
- 44 bytes: uv0 half2 @0, uv1 half2 @4, position float3 @8, colour @20, normal @24, tangent
  float4 @28.

**Matrices**: igVisualContext::setMatrix(ctx, type, m) is sub_822F5CE0. It stores 64-byte
row-major matrices (row vectors, as D3D) at ctx + 736 + 64 * type: type 0 the projection (1.333,
2.370 for 16:9, near 0.1), type 1 the view, type 2 the model. Checked in a level walk: up to 207
different type-2 translations every 5 s (one per object; the identity for world meshes), and the
type-1 translation follows the camera (the identity during 2D passes). igModelViewMatrixAttr (vtable 0x82114770, size 80, matrix at +16)
applies with type 1.

## Next

1. Find the texture bind (igTextureBindAttr2, 0x82113060) and the shader parameters
   (igShaderParametersAttr2), so each draw's material is known by name, not by the Xenos fetch
   constant slot.
2. Capture each frame's draws (arrays, matrices, textures) and build the ray tracing scene from
   them instead of from stream output.
3. Draw that scene natively into a G-buffer next to the emulated frame, compare, then replace it.

## Checked in the running game, 2026-12-22

- The frame ends at the game's only VdSwap call (0x823DAA1C, hook NativeFrameEndHook).
- igTextureBindAttr2::apply was never called in the tutorial level. The textures of a draw are in the
  D3D device's fetch constants: device = *(*(ctx + 2596) + 12), 24 bytes per sampler from +1152
  (xe_gpu_texture_fetch_t). Every captured draw had one in sampler 0 (BC1 or BC3).
- Matrix type 1 is the world-view matrix of the object being drawn, not the camera's view: a scene
  frame has about 40 of them under one projection.
- src/hooks/native_renderer.cpp (`--native_renderer=true`) draws the world meshes in a window of its
  own. Position, diffuse texture and vertex colour match the emulated picture in Level_213.
- The D3D device (r3 of 0x823E07F8, hook NativeDeviceDrawHook) holds the state of a draw: fetch
  constants +1152, vertex shader constants +1920, pixel shader constants +6016, registers 0x2000
  +10368, 0x2100 +10444, 0x2200 +10548, pixel shader object +13068, vertex shader object +13072.
  With its depth, blend and alpha test state the sky, props, plants and blended ground of Level_213
  look right.
- Skinned meshes (usage 6 weights, 8 bone indices) are two arrays: 40 bytes per vertex, then, from
  the next multiple of 16, texture coordinate and colour. The bones are 3x4 matrices, a register per
  row, in the vertex shader's constants from c4, c8, c12 or c17: the register the shader reads
  through its address register. Checked offline on a saved frame: Tree Rex, the sheep and the
  turtles get the poses of the emulated picture. Tree Rex and the sheep also seen in the native
  window.
- Lit pixel shaders, from their microcode: three light directions in view space (the first is the
  sun), three diffuse colours in c0-c2. Directions in c9-c11: c3-c5 are ambient, c6-c8
  specular colours. Directions in c6-c8 in a shader with logarithms (the specular power): c3-c5 are
  specular colours and the light is baked into the vertex colours, the normal map only adds the
  difference it makes. Directions in c6-c8 without logarithms: c3-c5 are ambient, no specular.
- The camera's own view matrix is the type 1 matrix most scene draws share (level meshes are in world
  space).
- `native_renderer_shot` also saves the frame's draws, shaders and textures as a .frame file.
- Normal maps: every shader that reads one computes N = -(2 alpha - 1) T + (2 green - 1) B + z N, with T along +u and
  B along +v on 98-99 % of 102103 triangles. Read so, 75 of 78 of Level_213's own normal maps are
  inside out compared with the painted colour; most character ones are not.
- tools/material_maps makes height, roughness and metal maps from the disc's textures. The renderer
  finds them by a hash of the diffuse texture and uses them for parallax and highlights. Seen in the
  native window: 89 of 134 textures had maps. The metal map is loaded but only shown by
  `native_renderer_view=3`; it waits for reflections.
- Parallax only where a texture repeats (its coordinates span at least 1.5) and at most 0.25 units
  deep. On the intro's statue, whose texture is a sheet of patches that each belong to one place, the
  shift moved whole brows about, which looked like a shine sliding over the stone.

## The game's shaders, translated

- Many level materials blend two layers (samplers 0 and 1, normals 4 and 8, specular 6 and 10). The
  first hand-written shader drew only sampler 0, which made a boulder green and gave the cliff the
  wrong stone. src/hooks/shader_translator.cpp now turns the game's vertex and pixel microcode into
  HLSL, so layers, skinning, vertex colours and lights are the game's own.
- **Boolean constants** (they switch parts of a shader on) are 8 words at device +10112.
- **Literal constants** (such as c252-c255) are 0 in the device's copy. `sub_823EEAB8(device, header,
  data)` uploads them: header = pixel shader object + 40 with data at *(object + 24), or vertex shader
  object + 872 with data at *(object + 32). The table is at header + *(header + 20): entries from
  table + 20 to table + 20 + *(table + 16), each a u16 register (pixel shaders from 256), a u16 word
  count and a u32 offset into the data.
- **Sampler 12** is a screen-space shadow texture the GPU draws. The shaders that read it double it,
  so 0.5 leaves the light unchanged. The native renderer binds 0.5 everywhere: this is where
  ray-traced shadows go. With 1.0 the lit parts came out about twice as bright as the game's.
- **Vertex shader copies:** the device patches a vertex shader's fetch instructions for the vertex
  layout, in the shader object for its first layout, for others in a copy in the command buffer
  (sub_823EE958; r26 the copy, r27 its size at 0x823EEA94). Reading only the object gave 43 scene
  draws of the saved frame another mesh's layout, with vertex addresses up to 118 MB past the data.
  The copy must be read before the draw returns (hook at 0x823E0A58): read at the next captured draw, it
  could have been dropped by a draw in between that has no indices and so was not captured. One or two
  meshes a frame then kept another layout, and sometimes one stretched into a dark fan over the picture.
- **The glow mask:** after the scene the game draws 46 objects again with one small pixel shader (120
  bytes), opaque, without depth writes, writing alpha: the mask its bloom starts from. It gets a target
  of its own. An early version drew it over the picture, grey and black, and both runs of that version
  ended in a GPU hang; its vertex layouts could be another mesh's at the time. Run 147 draws the mask
  and did not hang.
- **Depth range:** the sky's meshes are nearer than the farthest rocks. The viewport's depth scale and
  offset (registers 0x2113 and 0x2114, device +10520 and +10524) are read for each draw, to put the sky
  behind them as the game does. Checked offline only, with the sky forced to the far end; the
  registers' values are not yet seen.
- **GPU hangs:** the renderer has the GPU note each draw. After 0.5 s without an answer it logs the
  draw and saves the frame as native_renderer_hang.frame, for tools/frame_replay.
- Highlights keep the game's power; the roughness map only makes rougher spots wider and dimmer and
  smoother ones narrower. A first version with a GGX lobe made stone and bark glint. The normal maps
  are used as the game uses them, also the inside-out ones: that is closer to its picture.
- **tools/frame_replay** draws a saved .frame file with the same renderer code, without the game.
- Checked offline on a frame of Level_213, next to the emulated picture: boulder, cliff, waterfall,
  leaves, sky and arrow match. That frame was saved before the literals were captured, so they were
  read from the disc instead (the few not found stay 0), and all booleans
  were taken as set. The capture of both, and of the vertex shader copies, has since worked in
  the game: the live picture matches there too.
- **Ray traced sun shadows** (`src/hooks/native_shadows.cpp`, `src/hooks/shaders/native_shadow.hlsl`).
  Run 142 in the game: no crash, but wrong shadows, because the rays did not know the game's depth
  range (the scene gets 0 to 0.99, the sky 1). Fixed, and seen in the game in run 143: 98.99% of the
  rays right, the rest at the edges of leaves.
  - The sun is light 0 of the pixel shaders: colours in c0-c2, directions (view space, away from the
    light) in c3, c6 or c9, whichever the shader reads as `dp3 normal, -c`. In Level_213 it stands low,
    at (-0.83, 0.5, -0.25) in world space. The game's own shadow map is drawn from almost straight above,
    and holds moving things only.
  - Shaders with their directions in c9, or that use each light once, do all the light themselves (they
    draw characters and objects, never the level). Their sun terms (c0, and c6 when the directions are in
    c9) are multiplied by what the rays see.
  - All others add only the normal map's part to light baked into the vertex colours. That light has the
    level's own shadows in it: in the saved frame, vertices facing the sun that the level hides from it
    have 0.70 of the red, 0.71 of the green and 1.17 of the blue of the others (2500 vertices). So the
    level gets only the shadows of moving things.
  - How much sun there is to take away, the baked light tells itself (`WithoutSun` in
    native_renderer.cpp): the vertex colour is split into the sun's colour and that of the shade,
    ambient plus the first fill light (red 0.69 times blue; the shade of two levels has 0.72). Rays
    cannot tell it: vertices are too coarse to hold the shadow of a low ring of pebbles, which left a lit
    strip between a boulder and its shadow. Where sun and shade have about the same colour the older
    guess from rays serves, which does not count gaps thinner than about 0.25 units as sun. In
    `native_renderer_view=4` a gap between planks is a bright stripe, and that is right.
  - The scene has the meshes that write depth and colour and have normals. Rigid ones keep their
    structure from frame to frame; skinned ones are placed by the game's own vertex shader, run as a
    compute shader. Leaves are cut out by their texture's alpha.
  - Off screen: the level's meshes stay in the scene after they were seen once, while their vertices are
    still in the game's memory. Moving things come from the game's shadow map draws. A rigid thing that
    stood still for three frames stays too: the game draws a barrel beside the picture only in some
    frames, and its long shadow blinked. What is remembered goes once a corner of its box is in the
    picture and the game does not draw it, like a gate that opened: of 1905 level meshes drawn in 17
    saved frames none had its box outside.
  - The shadow picture has four parts: x the sun past the level, y past moving things, z how much of the
    baked sun the moving things hide, w how much of the sky's light the moving things nearby leave. w is
    the shade right under a thing: 4 rays a pixel, up to 16 units long, against moving things only.
  - A moving thing casts its shadow only where it is the first thing the sun meets, so none through a
    wall or a floor. The ray goes from the sun to the surface for that and takes its nearest hit. An
    earlier version took any hit of a moving thing and asked whether the sun reached that one. With
    several things in a row the answer hung on which was found.
  - Surfaces turned away from the sun take no shadow of moving things.
  - A see-through surface takes the shadows only near the solid surface behind it (`Behind`). Sheets of
    mist in front of rocks took the rocks' shadows before.
  - The shade goes in before the shader's own fog (`ShadeBeforeFog`): the game ends its shaders with up to
    two mixes toward the fog's colour, and shading the result darkened the fog too.
  - `native_renderer_view=4` shows the shadows, `5` where rays meet the surfaces drawn (yellow: right).
    In three saved frames 99.7 to 99.97% of the picture is right.
  - Cost at 2560x1440, two times two rays a pixel: a replayed frame takes 13.7 ms instead of 5.2 ms.
- **What follows the scene** is drawn without indices, by D3DDevice_DrawVertices (sub_823E03E0: device,
  type, first vertex, count), which igVisualContext::draw (0x822FC560) calls; never through
  igGeometryAttr::draw. Hooks at 0x823E03E0 and, once the state is sent, 0x823E0640 capture it as
  `CapturedFrame::passes`. The native renderer draws them in their place among the meshes with the
  game's own shaders. In a frame of Level_213, by the size of the pixel shader in words:
  - 39: particles over the scene, blended or added.
  - 18: the scene with the glow mask as its alpha. A few more meshes follow on top of it.
  - 15: colour times alpha at half size (the bloom's source); 141, twice: a blur of 15 samples, across
    and down; 24: the scene plus twice that.
  - 21: that picture at half size; blurred the same way; 105: the picture mixed with the blurred one
    by distance, from the depth.
  - 21: into the surface the game shows (1280x720); 39: the interface, texts included.
  - Their targets are told by the surface register (`place_of`), the pictures they read by size and
    format, not address: the game swaps two full-size textures from frame to frame.
- **The display's gamma ramp** makes the picture darker and richer after all that: the game's sets 64
  to 48 and 128 to 115. The SDK holds it (`gamma_ramp_256_entry_table`) and applies it as it shows the
  picture. It is captured with each frame. In run 147 the medians of red, green and blue of a cliff in
  three pictures are within 1 of 255 of the game's; the means of the whole pictures are up to 5 lower,
  with our shadows in them.
- **Grass:** `FillGrass` adds layers between the game's few, so that it does not look like separate sheets.
- **Footprints and leaves on the ground:** the prints are pressed in, with their shade from a relief, and keep
  the game's brown (`Stamp`). Leaves are cut out solid, with a small shade of their own.
- **Which target a pass belongs to:** a texture slot a pass does not use keeps what an earlier pass put
  there, so a pass can seem to read a picture it does not. Unblended passes right before the first one that
  reads the scene and the glow go to the glow (the cannon's blast was a black blob in the scene). The
  search for that pass must start at the first one and stop at its first match; when it did not, the title
  screen went white.
- **Menus and movies:** the finished picture is 1920x1080 there and a menu draws its figure over its own
  background. Between them the window was black for a moment.
  For their glow they paint everything once more in black over a mask, with the same vertices and another
  shader; the portal's scene uses two shaders for that.
- The glowing arrow over the level's goal gets a little darker in the shade. Leaving out everything with
  vertex colours but no lights is no cure: Tree Rex's footprints are such, and would glow in shadows.
- Known gaps: rectangle lists and 3D textures are not drawn (none seen in the level); textures have only
  their base level.
- Shaders are compiled on all cores at once and kept in `native_shaders` (`native_renderer_shaders`),
  named by a hash of their source. A cold first frame offline takes 1.6 s instead of 9.1 s, 0.6 s with
  the shaders on disk.
