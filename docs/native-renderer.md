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
- **The glow mask:** after the scene the game draws 46 objects again with one small pixel shader (120
  bytes), opaque, without depth writes, writing alpha: the mask its bloom starts from. The native
  renderer leaves these draws out; drawn, they covered the picture with grey and black, and both runs
  that drew them ended in a GPU hang. The next run, without them, did not hang; why they hang is not
  known.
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
    level gets only the shadows of moving things, down to the share of the other lights there, and only
    where the level itself lets the sun through: in run 143 Tree Rex on the bridge darkened the cliff
    under it a second time. Gaps thinner than about 0.25 units (between two planks) do not count as sun
    there, because the colours of vertices do not hold them. In `native_renderer_view=4` such a gap is a
    bright stripe, and that is right.
  - The scene has the meshes that write depth and colour and have normals. Rigid ones keep their
    structure from frame to frame; skinned ones are placed by the game's own vertex shader, run as a
    compute shader. Leaves are cut out by their texture's alpha.
  - Off screen: the level's meshes stay in the scene after they were seen once, while their vertices are
    still in the game's memory. Moving things come from the game's shadow map draws.
  - `native_renderer_view=4` shows the shadows, `5` where rays meet the surfaces drawn (yellow: right).
    In three saved frames 99.7 to 99.97% of the picture is right.
  - Cost at 2560x1440, two times two rays a pixel: a replayed frame takes 13.7 ms instead of 5.2 ms.
- **The game's last colour pass is missing.** In run 142 the game's picture has 0.4 to 0.8 times our
  brightness in the intro, and less blue. On the intro's statue the best fit is a power of about 1.8 and
  highlights 1.2 times as strong as ours: they are right, and the statue looks shiny because the dark
  parts are too bright. The pass is not drawn through igGeometryAttr::draw, so the captures lack it.
- The glowing arrow over the level's goal gets a little darker in the shade. Leaving out everything with
  vertex colours but no lights is no cure: Tree Rex's footprints are such, and would glow in shadows.
- Known gaps: no bloom or HUD. Compiling the 58 shaders of that frame takes about 5 s in
  the first frame.
