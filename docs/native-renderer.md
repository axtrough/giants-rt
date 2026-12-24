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
- The camera's own view matrix is the type 1 matrix most scene draws share, the sky's counting only where there is no other: in a
  small room its 32 pieces outnumbered the level's, and all rays missed the level, a black room (level meshes are in world
  space).
- `native_renderer_shot` also saves the frame's draws, shaders and textures as a .frame file.
- Normal maps: every shader that reads one computes N = -(2 alpha - 1) T + (2 green - 1) B + z N, with T along +u and
  B along +v on 98-99 % of 102103 triangles. Read so, 75 of 78 of Level_213's own normal maps are
  inside out compared with the painted colour; most character ones are not.
- tools/material_maps makes height, roughness and metal maps from the disc's textures, now for all 596
  archives of the game: 2401 files. The renderer finds them by a hash of the
  diffuse texture and reads them in the background, eight files at a time, so a frame does not wait for them;
  until a file is read, its mesh has no map. Height and roughness serve parallax and highlights, the metal map
  serves reflections (see What mirrors). Seen in the native window: 89 of 134 textures had maps.
- Parallax only where a texture repeats (its coordinates span at least 1.5) and at most 0.25 units
  deep. On the intro's statue, whose texture is a sheet of patches that each belong to one place, the
  shift moved whole brows about, which looked like a shine sliding over the stone.
- Where the line of sight meets the relief, `PastRelief` goes on toward the sun: what stands in the way casts a shadow into the
  grooves. Surfaces without tangents and normal maps (the big rocks) have both now too, with the directions in which their paint
  runs. shortcut: where two layers mix, their shadows count in equal parts.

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
- **Ray traced light** (`src/hooks/native_shadows.cpp`, `src/hooks/shaders/native_light.hlsl`). All light on
  solid surfaces is traced: two rays a pixel to the sun's disc, one path for the sky and what other surfaces
  throw back. The game's lamps and the light baked into its vertex colours are out.
  - Order: sky box into an atlas of six sides, then depth and normals (relief included), then the rays,
    then the game's own draws with `shade = (light + sun * facing * seen)^(1/2.2)` in place of the game's.
  - A path has up to 12 bounces. From the third on only one in eight blocks of 16x16 pixels goes on, with
    eight times the weight: all paths going on cost 5 ms more. No deep cave has been looked at yet.
  - A ray that meets something the picture showed in the frame before takes the light found for it then (`Known`),
    which stands for all further bounces. Only what is out of the picture is followed further.
  - **World cells** (`CellOf`, `AddToCell`, `KeepCell`, mode 16): a table of 262,144 cells of about 25 pixels, by place and
    facing, keeps the light that all paths brought and the way most of it came from. A path that meets a cell with 32 samples or
    more takes its light and ends, before the picture's own; one in eight goes on, for the cell to learn. 60 % of the rays aim
    where the cell's light comes from (`Guide`), and a pixel new in the picture starts with its cell's light. Light from
    figures and sparks stays out, it would trail. The start counts as one sample and a cell remembers some 12 frames: with 6
    and 48 the ground a figure had just left kept its shade. Off with Radiance Caching.
  - Two lookups in the table for one hit hung the card (887A0005 in the third frame, cause not found), with every address kept
    inside the buffer too. `Arriving` has one a bounce.
  - Remembered light is checked for broken numbers, NaN or infinity (`Broken`): `Sound` turns one into 0 before it is kept,
    in the traced pixels, the cache's answers, the cells, the mirrors' memory, the air volume and the pixel memory. One such
    number would otherwise be mixed into all that follows and spread until the picture was black.
  - Each frame traces one of each 2x2 pixels in turn; the others keep what they remember. The noise is
    averaged over up to 16 samples (6 on moving things), one every four frames, and five passes over the
    surroundings. A new sample counts for at most four times what the pixel remembers: on thin leaves and
    outlines, which have few neighbours, single bright rays showed. That takes 0.8 of 255 off the mean light.
    Three replayed still frames change by more than 4 of 255 in 0.004 to 0.005% of their pixels.
  - Mist, particles, leaves in the air and other see-through things take their light from the air: a volume of
    64x36x32 cells in front of the camera with the light from all around and the sun seen, over 32 frames.
  - The sun is light 0 of the pixel shaders: colours in c0-c2, directions (view space, away from the
    light) in c3, c6 or c9, whichever the shader reads as `dp3 normal, -c`. In Level_213 it stands low,
    at (-0.83, 0.5, -0.25) in world space. The brightest of the three lamps is taken as the sun: a lamp must be
    over 1.2 times brighter than the current one to take its place, which is why Flynn's ship uses the second.
    The other two follow it in order. `kSunStrength` and `kSkyStrength` are matched by eye and by the
    mean light on the same surfaces in saved frames; they are not values of the game.
  - The sky's light has the brightness pattern of the painted sky and the colour of the level's shade. The
    paint's own orange made every shade orange, where the game's is violet.
  - Level vertex colours are baked light and become white. Those of things are paint around a grey of 0.5:
    grey is taken out, colour stays.
  - A triangle carries its UVs, normal and corner alphas in 16 bytes, so rays pass where a sheet fades out.
    Without the alphas the grass fringe and track decals threw hard dark shapes.
  - The scene has the meshes that write depth and colour and have normals. Rigid ones keep their
    structure from frame to frame; skinned ones are placed by the game's own vertex shader, run as a
    compute shader. Leaves are cut out by their texture's alpha.
  - Off screen: the level's meshes stay in the scene after they were seen once, while their vertices are
    still in the game's memory. Moving things come from the game's shadow map draws. A rigid thing that
    stood still for three frames stays too. What is remembered goes once the middle of its box is
    in the picture and the game does not draw it, like a gate that opened. A level mesh goes only when its memory
    changed or a whole frame did not draw it: dropping them all made the cave stand still for 0.4 s every other second.
  - The shade goes in before the shader's own fog, or the fog darkens too.
  - `native_renderer_view=4` shows the light on white, `5` where rays meet the surfaces drawn (yellow: right).
  - Back sides are left out where the game asks for it (`DepthState`), which is most meshes. Not for the sky, which is also painted
    mirrored on the box the rays read, nor for what has no indices, whose triangles are ours.
  - Where nothing of the level is in the picture (`LevelView::Found::sure`) the camera's place is guessed from what is there most,
    and its turn taken from the sky, if that was turned as the level when both were last seen.
  - Skinned meshes have an identity model matrix; they count as moving things by their bone weights.
    Their matrix is therefore the level's: they had the ground's motion until `level` asked for `!skinned` as well.
    tools/frame_replay moves figures by their matrix (`walk=`), which hid that.
  - What never was in the picture: every 900 frames (`native_renderer_whole`), and when asked
    (`AskWhole`: a new level, a sun that changed), the game draws one frame without
    leaving out what is out of sight, see `NativeCullingHook` in config/default.toml. In Level_213 that is some 870
    draws in place of 450. It cost the game 1 to 9 ms and the native renderer 2 to 13 ms, once. Figures only
    that frame shows are left out of the ray scene, their shadows would flash.
  - GPU time at 2560x1440 in three replayed frames: 18 to 20.5 ms (25 to 35 before 2026-12-22's speed work), of
    which light 2.4 to 3.8, sun 2.4 to 2.8, depth and normals 2 to 3, drawing 5.5 to 7.5. The CPU's part is 2 to 3.5.
  - Speed, what counted: no arrays in `Toward` (they take the GPU's registers, so it works on fewer pixels at a time:
    a quarter off the light); `Known`; the solid things' depth kept from the first pass, so that nothing hidden is
    shaded (the leaves' depth would cut their soft edges, `solid_depth_`).
  - Known differences: sunlit cliffs and rocks are paler than the game's, which paints them darker. The game
    has no shadow of the level on figures, so a turtle behind rocks is darker here.
- **Smooth edges.** `Smooth` in native_renderer.cpp works as FXAA does, on the scene right before the first pass
  takes it for the bloom, so the interface stays sharp. 0.2 ms at 2560x1440. `native_renderer_smooth=false` turns it off.
- **Smaller versions of textures** (src/hooks/mip_levels.h, checked by tools/frame_replay/mip_levels_test.cpp) are made
  from the block-compressed textures of meshes, at most four at a time on other threads; the full size is shown until
  they are done. Rays for scattered light read level 3, those for mirrors and shadows the full size. The height,
  roughness and metal maps have none.
- **What mirrors.** The game lights metals, gems, coins and eyes by a small picture of a shiny ball in sampler
  3, looked up by the view normal. The pixel shader constant before the scale of its coordinates says how:
  z = 1 multiplied in, y = 1 added; the one before that has its strength in w. Multiplied ones with contrast
  (darkest over brightest sample up to 0.47) are metals and gems: `Mirror` puts what rays find around in
  place of the ball, tinted with its average. Soft ones (the wood of Tree Rex has 0.59) and added ones stay.
  - Four fixed rays a pixel in mode 7 of `native_light.hlsl`; the normals of 2x2 pixels, or small reliefs speckle.
  - Water is known by its texture: `waterd` gets header value 2 in `tools/material_maps/make_maps.py`. It keeps
    its own colour and mirrors by its angle.
  - **Worn metal** (`water == 3`): decks, rails and other metal with a metal map and no shiny ball reflect through
    the map's metal channel, blurred: their rays spread wider than a sharp mirror's. Where the picture before is known,
    only one block of 8 x 8 pixels in four traces each frame and the others keep that memory (1.7 ms on Flynn's ship at
    1440p, 2.2 with single pixels in place of blocks, 0.3 without worn metal). On a surface that stands still new rays count
    for less than on a moving one. A ray's light is capped at 2, or a rare one that meets a small bright light stays as a
    white dot. The sky in it has the colour of the level's shade: straight above, the ship's evening sky is a flat blue.
  - **Pools on the ground** (`water == 4`): solid, rigid, traced surfaces with the same texture in both layers and a
    given blend state are taken as pools. They mirror what is around them, with a faint reflection head on that grows at
    a slant and fades out at their rim, and the sky in them has the colour of the level's shade, as for worn metal.
- **What glows gives light.** The shader that paints the bloom's mask (30 words) has a value from 0 to 1 per
  mesh in c1.z, set by the game's artists: eyes and gems 0.4, coins 0.2, lamps 1. Its square times the texture
  is the light the mesh gives. Sprites that are added to the scene (39 words, blend 1060106 in the captures) are
  put into the ray scene under a mask of their own: rays add them up on their way and are never stopped.
  `kGlowStrength` and `kSpriteStrength` are chosen by eye.
  - Hot Dog's whole body has 0.3, Tree Rex's eyes 0.4. What glows keeps its colour in the shade.
  - **Glow maps:** what the game leaves out of the mask, or gives as a whole mesh, is painted per texel. `glow.py` in
    `tools/material_maps` lists the parts of some 60 character textures (eyes, gems, lava, flames) as boxes, a colour
    condition and a strength; the alpha channel of the .gmat file holds them, 255 for none. Skinned meshes get a
    lamp for each of up to four groups of glowing triangles.
  - The boulders' cracks in Level_213 are a second texture, `greenplasma`, seen through holes: header value 3.
  - Lava and the elemental crystals have header value 10 (`LIT` in make_maps.py): no light falls on them, they look as the
    game draws them, and rays find them as lamps. The light is the texture's colour times that of the vertices, times three
    strengths in the file's only texel, in eighths. The mask's own number can't tell them: 0.1 to 0.25, as for effects.
    Lava is a blended sheet; where its vertices fade out (alpha under 0.5) rays pass.
- **Clear coats.** Header values 4 and 5 mark the pictures of shiny balls that stand for a clear coat (eyes, glass,
  gems) and for metal. A coat mirrors 0.1 of what rays find head on, more at a slant, 0.5 at most. Crystals count as
  solid, in depth and for rays.
  - At the first surface up to half the rays are aimed at the 16 brightest of them, as balls (`Toward`); weights
    keep the mean the same as without. Later bounces meet them by chance.
- **In the game's window.** The finished picture goes to the SDK (`rex/ui/d3d12/d3d12_other_picture.h`), whose
  command processor copies it over the emulated one at the swap, in its own size of 2560x1440 (the emulated one
  is 1920x1080). Both use the same Direct3D 12 device, so the texture is handed over as it is. Overlays of the
  SDK come after. `native_renderer_replace=false` shows the emulated picture again, and ours in its own window.
  While ours is shown the emulated GPU leaves out its draws and resolves; draws that write memory stay. A frame
  without meshes shows the emulated picture, from the next frame on. shortcut: what the game draws into a texture
  only once while ours is shown is missing in the emulated picture after; none seen so far.
- **Looking around in a saved scene:** a whole frame (`native_renderer_whole`, F7 after one) holds the level around it.
  `camera=x,y,z,around,up` puts the camera anywhere, `pan=` and `walk=` slide the camera or the figures with each frame,
  `again=first-last` hides draws, `rays=`, `softness=` and `glow=` are the settings.
- **Measuring with tools/frame_replay:** `frames=N` draws the frame N times, each from a fresh copy.
  `FillGrass` adds layers to the frame it is given; drawing one copy again and again showed 37 ms of grass
  that the game does not have.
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
- The glowing arrows over goals have vertex colours from half grey (none) upward and no lights: such meshes keep
  their own light (`BrightColors`). Leaving out everything with vertex colours but no lights is no cure: Tree
  Rex's footprints are such, and would glow in shadows.
- Known gaps: rectangle lists and 3D textures are not drawn (none seen in the level); textures have only
  their base level.
- Shaders are compiled on all cores at once and kept in `native_shaders` (`native_renderer_shaders`),
  named by a hash of their source. A cold first frame offline takes 1.6 s instead of 9.1 s, 0.6 s with
  the shaders on disk.

## What makes it fast

Measured with `tools/frame_replay` on saved frames (GPU time stamps per part, logged every 5 s as "ms of a picture on average")
and in the game. From 17 to 18 ms of GPU time at 2560x1440 to about 6:

- **The card must never run dry.** The CPU puts a frame together while the GPU draws the one before, and hands it over before
  that one is done. ExecuteCommandLists takes about 2 ms; when it only came after the last frame, the card was idle that long
  and halved its clock (3050 to 1500 MHz), which made every part 1.6 times slower: 80 pictures a second instead of 150.
  What the CPU writes exists twice (`turn_`); the queue waits on its own fence, so that nothing only the GPU uses has to.
- **The level in one ray tracing structure** (`merged_` in native_shadows): its hundreds of meshes overlap, and a ray had to look
  into each. Built once no new mesh has come for 60 frames. Halves the time of the rays.
- **One shader for each step of the light** (`build_native_light.py`): one with all of them took the registers of the largest.
- **The second sun ray only at the edges of shadows**, where neighbours see different things.
- **No guards on multiplications** in the translated shaders: the translator bounds what divisions, roots, logarithms and
  powers give, and the constants are cleaned, so zero times anything is zero by itself.
- **Depth first**, then normals and colours only for what is seen. **Bloom swaps pictures** instead of copying them.
  **Parallax** takes no steps finer than half a pixel.
- The game waits until the renderer has taken its last frame (`FrameCapture::EndFrame`): each one is shown, evenly spaced.

## Shaders beside the game

A new shader or pipeline is made on other threads (`Start`, `Precompile`). A mesh whose new shaders are not ready yet keeps
the shaders and pipeline it was last drawn with (`drawn_looks_`), so it does not vanish while it waits. Only the first
frames of a level wait. Before, 14 new ones at once (Hot Dog's fire attack in the cave) held the picture for 3 s.
`native_shaders/known.bin` beside the program lists the shaders met so far, and `pipelines.bin` beside it lists the
pipelines made; at the start, the renderer makes those pipelines right away. A damaged list is deleted and begins anew.

## Settings

F4 > "Graphics": "Quality" sets the ones below together, from Low to Extreme (`Qualities()` in settings_pages.cpp);
`native_renderer_fsr`, `native_renderer_sharpness` (FSR's own sharpening of the scene, 0 to 1, in place of the SDK's, which takes
in the texts), `native_renderer_upscaled`, `native_renderer_parallax`. "Ray tracing": `native_renderer_rays` (paths of light for
each traced pixel, 1 to 16), `native_renderer_mirrors` (rays for each pixel that mirrors, 0 to 16),
`native_renderer_shadow_softness` (the sun's size, 0 to 4), `native_renderer_glow` (light from glowing things, 0 to 2),
"Developer":
`native_renderer_view` (one part of what it works with in place of the picture; Page Down and Page Up step through them, 11 is the
bounced light alone, four times as bright), `native_renderer_only_generated` (only the pictures Frame Generation makes) and
`native_renderer_numbers` (frame rate and costs at the right edge). All of them apply at once, `native_renderer` and `hdr` too: capture starts and stops between two frames,
HDR changes the pipelines and pictures between two (`SwitchSize`). Rows
that do nothing under the new renderer are left out (`LeaveOutUnused` in settings_pages.cpp). F7 (`bind_save_scene`) saves the
picture and its scene as `scene_<seconds>.bmp` and `.frame` beside the program, for tools/frame_replay. The next whole frame follows as
`.whole.frame`, with what is out of the picture. Achievements, on F7 in the other games, are on F11 here.

Two log lines explain slow pictures and jitter. A picture that takes over 250 ms logs its time and the four slowest
parts of its CPU work (`a picture took ... ms, of it in ms until the end of`), then how long it waited for shaders and pipelines and how
long new textures took. When the camera moves, but one picture in
between does not, the log counts that picture as the camera standing still (`the camera stood still for N single pictures
while it moved`), which looks like a jitter on screen.
A third one, `nothing at all has moved since the last report`, tells a frozen game from a frozen picture: two reports, 5 s
apart, whose draws have the very same shader constants.

Light of glowing things that move is remembered for a shorter time (`MovingLight`): the lamps' picture has a second row with where
each was about eight frames ago, so the place a glowing fist has left forgets its light as well.

The level's ambient light is that of the character with the least of it, and rises only slowly while the lamps stay the same
(`FindLights`): one that flashes, as when it comes in, had made the whole level flicker.

Near water the game first draws the level mirrored in it (52 meshes at Flynn's ship), into the scene's surface, for the water's
picture. `in_scene` leaves these out: Chop Chop hung upside down under the deck, and they took part in the search for the lights.

What mirrors show is mixed with what the same surface showed in the last frames (`Mirror` in native_light.hlsl): on a figure in
motion its few rays meet other things each time, and its metal glittered.

`native_renderer_generation`: FSR Frame Generation makes a picture between the last two (`NativeGenerator`). It goes to the SDK with
the finished one (`SetOtherPicture`); the command processor shows it at the swap and the finished one halfway to the next
(`ShowLaterPicture`). AMD's own swap chain is not used. Texts are in both pictures, so they can wobble over a moving scene.
Ray Regeneration and frame generation load on a thread of their own (`Load` in native_upscaler.h): the first time that held the
picture for 3.8 s.

The puddles Thumpback leaves are the game's footprints with a water map (kind 2): `Puddle` darkens the ground and mirrors.
A shiny ball whose picture is skin or fur has kind 7 (`SKIN` in make_maps.py): by contrast alone it counts as metal. Known metal
mirrors at least half of what comes, however dark its paint.

What glows may get brighter only over 3 s, and a flash counts a third: collecting something lit up the whole surroundings.

Sun rays pass thin sheets that lie on a surface (`kSheet`, back faces within 2 units and nearly parallel): dirt and grass
patches over the ground shaded it with a hard edge.

The game hides things that are yet to come but keeps them in its shadow map: as solids in the ray scene they were black spots
on the cave's ground. `AddUnseenMoving` takes from the shadow map only what the game has drawn before (`looks_`), and with the
textures it had then; a leaf out of the picture threw the shadow of its whole square. A whole frame (`AskWhole`) settles
whether something new is hidden or only out of sight.

## Texture packs

`texture_packs/upscaled/` beside the program holds the textures four times as large in each direction, `textures/<name>.dds`
for the game and `pictures/` to look at; `texture_packs/hd/` is the newer one, with the normal and specular maps too, made by
a mix of networks chosen by eye and by numbers (see `tools/texture_pack/README.md`). `native_renderer_upscaled` (F1, or the F4 menu) switches between the game's own (0), the HD pack (1,
the default) and the first pack (2) while it runs. The name is a hash of 64 samples of 16 bytes of the texture (`Content()` in native_renderer.cpp, the same in
`tools/material_maps/extract.cpp`). `tools/texture_pack` makes the pack from a copy of the game.

## FSR

`native_renderer_fsr`: 0 off (the default), 1 smooths the edges at the full size, 2 to 4 draw fewer pixels. It needs AMD's
`amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` beside the program. Seen in the game (FSR 4.1.2, modes 1 and 2, Tree Rex walking): sharp, no ghosts.

## FSR Ray Regeneration

`native_renderer_regeneration` gives the smoothing of the traced light to AMD's network (`NativeDenoiser` in
`native_upscaler.cpp`). At 2560x1440 it would take about 6 ms (AMD's guide, same card), so it runs at 1280x720: the light
is traced for a quarter of the pixels anyway. Mode 13 of `native_light.hlsl` lays those side by side with their depth,
normals and motion, mode 14 enlarges the result along the surfaces and remembers 12 frames, without which thin edges
flicker. After it the five passes of our own smoothing (mode 4) run where the light is dim beside the sky's (`kDim`): the
network leaves blotches in caves, where few rays find the light, and gets no calmer after some 30 frames. The network's
stability bias is 0: its default of 1 is darker and further from the reference. Known limit: one paint for everything.

Both ways follow what moves by itself: `kMotionSlot` holds each figure's own motion, drawn with FSR off too. Where lamps a
figure carries give much of its light (`glowing[i].w < 0`), the memory is short, or Tree Rex's glove trails green.

Measured in replays of the cave (error of the light against 3000 frames, before and after): camera sliding with Ray
Regeneration 5.09 to 3.62, figure walking 6.09 to 3.79, with our own smoothing 5.67 to 5.02. Outdoors slightly worse, 3.39 to
3.64. The ground just in front of a walking figure still lags: one ray in four frames. More `native_renderer_rays` help:
error 3.6, 3.0 and 2.4 with 1, 2 and 4, the light takes 2.5, 4.7 and 6.3 ms.

With the world cells, camera sliding through the cave for 60 frames: 3.38 to 2.22 with Ray Regeneration, 5.47 to 2.25 with our own
smoothing, and the mean light, too dark before, is that of the reference. A figure walking: 3.79 to 2.80 and 5.02 to 3.06; the
ground just behind it is the one place that got worse with our own smoothing, 3.67 to 4.75. Remembering 32 or 48 samples in
place of 16 changes nothing. The light takes 1.54 ms and the cells 0.09, before 1.62 (measured with a cell memory of 48
frames). Flicker of a still picture has not been measured with the final values.

The libraries lie in `thirdparty/fidelityfx/bin` (not in git) and are copied beside the program by the build.

## Radiance Caching

`native_renderer_caching` (off by default, no menu row) lets AMD's preview network (0.9.0) answer for all bounces after the
first (`NativeCache` in `native_upscaler.cpp`, mode 15 of `native_light.hlsl`). Measured in replays of two frames: error of the
light against the reference 3.30 and 3.64 without it, 3.18 and 3.32 with it, but more pixels that are far off, the light
moves two to four times as much from frame to frame, and it takes 1.2 ms (126 to 114 pictures a second). Ray Regeneration
alone gives 2.68 and 2.86, both together no less. So it is not worth it. Not run in the live game.

For its library: AMD's helper `ffxApiGetResourceDX12` gives buffers a stride of 1, with which it learns one grey; set the real
one. It wants the counts of questions and lessons in that order, and normals as (acos(z)/pi, atan2(y, x)/2pi + 0.5).

## HDR

`hdr` (menu, restart) shows light above white: fire, foam, sunlit stone, glowing cracks. All pictures are then floats with the
colours as shown, 1 being white; the SDK's last pass (`d3d12_hdr.cpp`) makes scRGB of them. On a screen without HDR light
stops at white, and the picture is that without the setting.

F4 > Ray tracing > "Calibrate HDR" (`src/hdr_calibration.cpp`) goes through three steps, each kept on the screen until one goes
on, and saves at the end: `hdr_peak`, the brightest light in nits (0: what the screen reports), with a mark that vanishes in a
square of a tenth of the picture; `hdr_white`, white in nits (0: as Windows shows other programs), with a sheet of paper over
the game; `hdr_gamma` (220 is 2.2) for dark parts. Its three dark test shades are now 20, 6 and 1 of 255 (they were 26, 13 and 3);
the code's comment gives about 0.7, 0.05 and 0.001 nits at 200 nits and a gamma of 2.2. With HDR on, the brightest
parts of the sky are drawn up to 1.7 times as bright (`far_sky`), only in the picture, not in the light the sky gives.

Seen: on a screen without HDR the window matches the game's picture. With a throwaway build that took the screen for one of 1000
nits, read back from the window: white 201 nits, brightest 989, 4.5 % of the picture above white. Not seen: a real HDR screen,
and the calibration in the game. shortcut: programs that take the frame through the SDK's share get a float picture.

## Normal maps

The light takes the game's normal maps. Boulders with cracks have two layers, each with its own light; the normal that counts is
the second's. Whatever is solid and has none (most parts of characters, grass, big rocks, the cave wall) takes the one the HD
pack has for its paint (`ReliefOf`), else a relief from the brightness of the paint, worked out per pixel (`PaintedNormal`).
No measurable cost.

- **Bush leaves** write no depth in the game but have normal maps. They count as solid here; else they show the light of what
  is behind them. Clouds of dust have a normal map too, but no hard edge in their alpha: as solid they ended in a line
  where they met the ground. They are kind 8 in the pixel shader, lit as the air they hang in.
- **Layers of grass** use their own normal. With that of the solid surface under them the stones bulge through.

## Light on characters

The game bakes the level's light and lights its figures with three lamps and an ambient light, which their shaders double. One
of the lamps comes from above. The traced light is tuned for the level, so it is too dark on figures, and one factor for all does
not fit: how much more a figure gets depends on where its surface faces. `Lifted` works out for each normal what the lamps
would give over what the open sky and the sun give there, and multiplies the traced light by it. Shadows, bounces and glow
stay traced.

The colours of the vertices are light on the level but paint on figures. Leaving them out made Tree Rex twice as bright.
Tracing switched off in a replay gives the game's own light: the quickest way to tell a wrong shader from wrong light.

Loose things (barrels, jars, gates, fruit) have the lamps too and are lit the same way. They still get dark in a traced
shadow, which the game does not have there.

What glows all over, as Hot Dog, is never darker than its paint under the game's lamps. With the bare paint as the limit its
face was one flat red. A whole body with a glow below 1 (Sunburn, 0.44) shows 0.6 of it, or its paint is all yellow.

Metal takes the hue of its paint for the ball the game adds to it, too: gold was pale. Paint without any metal under a ball of
metal, as Sunburn's feathers, is listed in `FEATHERS` (kind 9), else the whole figure mirrors. Mist is never brighter than its
paint: Eye Brawl's violet was a pale pink.

Of a figure's metal 0.7 of what it throws back is the game's own ball, 0.3 what one ray meets, and dark metal is lifted by 2.5
at most. With half and 4 Bouncer was pale and flat and Chill's navy was teal.

Things that move, have a shiny ball, no lamps, no normal map and bright vertex colours (`PaintedColors`: 98 to 247 of 255, baked
shade has at most 82) shine by themselves and stay as the game paints them: the crystals of the caves, the orb of Double
Trouble's staff, Swarm's sting. Taken for baked surfaces the crystals were washed out and the sting flashed white. The tyres
and the propeller of Flynn's ship have the same shader, but dark colours: those are baked.

## Replays on another card

With another index in `EnumAdapterByGpuPreference` a replay runs on the graphics unit of a Ryzen 7000 processor, ray tracing
included. It is slow, and the log's
messages about GPU hangs only mean that a frame took longer than 500 ms. Good for checking pictures while the graphics card
is busy, not for measuring speed.

## Two textures for the scene

Things that read the scene so far (soft particles, glass, the glow mask's particles) cannot read the texture they are drawn
into. In place of a copy the two textures change places (`Swap`): the full one is read, and the other one, which holds a
picture of some frames ago, is marked `old`. The next draw into the scene first copies the full one back (`Restore`).

Whoever changes this keeps two rules:

- Swap only what was `changed` since the last time. A newer depth alone needs only the depth copied. Swapped twice in a row,
  the picture of an earlier frame is taken for the newest and restored over the scene; that was the still picture of
  2026-12-22.
- Restore an `old` scene before it is smoothed into the finished picture.

A replay of such a scene is black but for the interface, because there is no earlier picture that could stand still.

## Light inside

A level without a sky (`closed_`: a whole frame has no draw behind `kSkyDepth`) is a cavern: no sun, whatever the game's main light
says, and no search for hidden lamps, as the lamps are there to see. What lights Arkus are its glass domes (`dome`: glowing meshes of
the level without baked light, `kDomePower`) and small discs in the walls (`kCavernPower`).

The game's glow mask is not a list of lamps. Rock with two layers and relief is in it for a shimmer (`rock`), and so is coral that
is painted almost black; both lit whole places when they counted as lamps. Pools show a lamp's paint, not its power (`Mirror`).

Rooms and caves have no roof for the camera, so a sun ray reaches everything in them. The game knows: its main light is about
0.31 to 0.37 inside against 0.5 and more outside. Below 0.5 the renderer turns the sun and the sky down (`inside`), and what glows does
the rest. The windows of house lamps have no glow in the game; they are known by their pair of textures (`kLampPaint`,
`kLampGloss`) and give more light than they look, because they are small.

Lamps of the level that glow by themselves, as the red ones in Flynn's cabin, have white paint and no colour in the game's data.
Their colour is the mean of the light the artists baked into the vertices within 1 unit of them (`BakedAround`), and they give
`kLampPower` times what they look: they are small for their room. That colour also tells such a lamp from a `dome`: around the
lamps it is strongly red (0.58, 0.13, 0.18), around domes nearly grey. They need not be the level's: in the
opening film the ship flies, and all of it has a matrix of its own. They do not light themselves (`least_glow` 1) and are no metal
(`shiny` 0), though their texture is that of the metal around them: the sun's glint made one of the three white. Their middle is
nearly white, only the rim has the colour (`glow_tint.w`). A figure is never darker than half of what the game shows
(`Lamps`), or Flynn would be a shadow in his own cabin.

Rays are aimed at a ball around each lamp. The three bulbs of the cabin are one mesh, and a ball around all of them held the
whole ceiling, so they were met by chance only: `Remember` cuts such rare bright samples, and the red light sank within a
second. A glowing mesh now has a ball for each of its parts that don't touch, up to eight (`Pieces`).

Many rooms and the crystal cave were lit with lamps that are in none of the game's data: only their light is, baked into the
vertices. `FindBakedLamps` (src/hooks/baked_lamps.h, checked by tools/frame_replay/baked_lamps_test.cpp) finds them again from a
whole frame: near the brightest vertices it looks for the place whose light, by distance and angle, explains the baked light best,
takes that away and looks again. The lamps shine down, less and less to the side: such a lamp explains 0.91, 0.68 and 0.89 of the
light in two rooms and the cave, a bulb that shines all around 0.76, 0.60 and 0.84. A lamp that explains less than half is a guess
and is dropped, and its place is put aside, or the search would find nothing but that place again. The lamps come out at the same
place to about a unit, whatever is in the picture.

The fairy's room on Flynn's ship has fires in bowls on chains, which light curtains and chains above them: no lamp that shines
down explained more than 0.34 there, and the room was black. Where the lamps from above explain less than half of the differences
in the light of all points (`Explained`), the search runs again for lamps that shine to all sides, fitted to 8 units around them
instead of 20, and those are taken if they explain more than half. In that room it is 0.00 against 0.63 to 0.65 and the search
finds the six bowls; in the approved rooms and the cave lamps from above explain 0.63 to 0.83 and nothing changed. They become
small balls instead of panels (`bulb_`).

The game hands the meshes over in another order at each visit, and among hundreds of vertices that are equally white the search took the
first: none, some or all of the bowls were found. For lamps to all sides the points are sorted now and all of the brightest count.
What lies nearest to such a lamp is its own bowl, painted white-hot, which made the lamps white and four times too weak: strength and
colour are fitted once more to all points 3 to 12 units away, for all lamps together. And the bowl would keep all light off what is
below it, where the artists painted it: a ray that meets the bowl on its way to its fire still gets half of the light (`ThroughBowl`).

A vertex holds no more light than 1, so under a lamp the light is cut off, and white. How strong a lamp is comes from vertices
that are near but not cut off. Its colour comes from all that are near, white ones too: over the planks beside the fireplace hangs
a blue lamp, but the artists saw a white floor under it, and with the blue of the uncut light the planks turned grey.

Each lamp becomes a small glowing panel with a dark lid for the rays only (`AddHiddenLamps`); where one is known the sun is off
and the sky at 0.3. They are looked for again when the camera is 15 units away, off the render thread, and only inside.

`Remember` cuts samples brighter than four times what is remembered. Where a lamp's rays seldom arrive that cut honest light too: the
light sank for seconds, and the bound with it (a floor in the cave from 57 to 40 within 900 frames). The bound is now never below
2.5 times what the lamps give there unblocked.

`Lifted` makes up for the difference between the game's light on figures and the sky here. A lamp close by is no such difference:
what it gives above the usual light adds to a figure, and at most doubles the game's own. The same goes for what its metal
mirrors. Without it, coins beside a cave's lamp were white.

Small coloured lamps on a wall (the red, green and yellow ones around the lock game) are glowing meshes too small for the rays to find
often enough: their light was lost and the room was grey. `BulbsOf` splits such a mesh into its bulbs and fits how strong each is to the
light the artists painted within 6 units of it. Each becomes a small glowing ball one unit in front of the wall (`small_lamps_`), at
0.7 of that power because the room throws light back as well. 26 other saved scenes stayed as they were.
The fit is made again from the first whole frame: from what is in the picture alone the room came out red or grey, by the way one
walked in. Hidden lamps are looked for as soon as the camera rests in a new place, not up to 900 frames later, and come up over 0.7 s.
Still missing there: the small blue and red dots on the wooden panels, which are bright in the original.

A jump pad has two paints, and the second one shines by itself: its maps are of kind 8 (SHINES), the shader gets `cracks = -1`,
and the light it gives is the average colour of that paint.

## The sun in the relief, close up

`PastRelief` lets the height maps throw shadows on themselves. Close to the camera one of their texels covers several pixels, and its
edges threw a comb of short shadows over beams and barrels. Smoother heights between the texels did not help. The shadow now fades
while a texel grows from 1 to 2.5 pixels, measured between the texture's own rows and columns: by the pixel's smaller step alone, a
paint that is stretched along a beam was missed.

## The colour of a level's light

Sun and sky take their light from the lamps the game has for its characters (`FindLights`). In some levels those are green or blue
where the level is not. `MoodOf` reads the colours of the level's vertices from a whole frame: the mean of the dark ones is the
shade, that of the bright ones what is lit. The sky's light has half of the shade's hue, and the sun all of the lit part's where
the lamp is not warm. Only the hue counts, brightness and shadows are traced. Rooms and caverns keep their own lamps.

## The portal

Where a Skylander appears the game draws clouds, a disc and the figure right onto the finished picture. `portal` in `Render` finds
that by a lit, skinned mesh there; an empty portal is drawn as the menus are. It is 150 times as big as a level (`kPortalScale`),
its camera's y axis points down while its normals and lamps have y up, and it uses all of the depth, whose last hundredth means
sky in a level. The first flat sheet of the disc is a lamp in the element's colour (`tint_of`) and glass (`water == 5`); the other
sheets stay out of the rays' scene, or they would hide the figure from the first. The clouds are drawn into the sky's box too.
Everything is painted a second time for the glow mask: the same mesh again, with a shader that then counts as one of `glow_shaders_`.
Only a shader that paints nothing else, and at least half of the meshes, is that one: figures paint some parts twice with their own
shader, and once that counted as glow, everything with it was gone from the portal and the menus until the next start.
The mask begins with a black sheet right after the last of the scene. It belongs to the mask: painted into the scene at half its depth,
it hid the background and whatever part of the figure lay behind it, in the first portal after a start.

## Memory for textures

The driver takes about 0.5 ms to make one texture with memory of its own, and as long for its upload buffer; the first portal brings 100
to 179 new ones in a picture. They share pieces of 16 MB (`Place`, `PlaceUpload`); what is over 4 MB still gets its own. A placed
texture does not keep its heap alive, so the heap hangs on it as private data.

`constants.baked_offset` is -1 for skinning: with 0 the shader took positions for a colour and gave broken vertices.

## The blur of bloom and menus

Its steps are two pixels of the game's half-size picture (632 wide). Ours has twice as many, so a fine grid stayed between them: where
that blur reads its own picture, `Fetch` takes the average of one of the game's pixels.

The light in the air is kept in cells of 40 pixels, which showed as squares in smoke. What sprites read is smoothed over 5 by 5 cells
(`SmoothAir`), what is remembered from picture to picture is not.

## The picture without the interface

Frame Generation wants the scene without health bar and texts. Everything drawn after the scene goes into the finished picture
only, but for the game's four dark corners (`Corner`: strips of four vertices that end at two sides of the picture), which belong
to both. Without them the corners pulsed between made and drawn pictures.

`REX_HAS_FIDELITYFX_SDK` is defined for `rexui` alone, so members of the SDK's `Presenter` must not be read inline from the game:
they lie elsewhere there. Ask through a function that is compiled in the SDK (`guest_outputs_presented`).

## NVIDIA's networks

`native_ngx.cpp` has DLSS, its Frame Generation, Ray Reconstruction and Reflex. It is built in only if `thirdparty/ngx` is there; `setup.bat` offers it
on a PC with an NVIDIA card, or by hand:
`include`, `lib/nvsdk_ngx_d.lib` and `bin/*.dll` of [NVIDIA's DLSS SDK](https://github.com/NVIDIA/DLSS) 310.9.16, and `nvapi` with the headers
of [NVAPI](https://github.com/NVIDIA/nvapi). It has never run on an NVIDIA card.

## The settings menu's look

`src/menu` replaces two files of skylanders-portal with this game's own (settings_menu.cpp, menu_draw.cpp) and adds look.cpp and
pad_picture.cpp. `tools/menu_picture` draws a page into a file without the game; `tools/logo/make_logo.py` makes the logo.
