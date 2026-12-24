# Upscaled textures

For players: `hd_textures.bat` does all of this by itself (`whole_game.py`), the quick way: `--fast`, PBRify V3 alone, without the
interface's pictures. Below is how the slow, best pack is made. On Level 214 (886 textures, RX 9070 XT): 232 s quick, 814 s best.

`make_pack.py <pack folder> <extracted folders...>` takes the textures `../material_maps/extract.cpp` got out of a copy of
the game's archives, makes them four times as
large in each direction with PBRify (with `--interface` only what the interface shows, with HDcube and Upscayl) and writes them as `textures/<name>.dds` (what the game loads, compressed by
`to_dds`) and `pictures/` (to look at). It skips what is there already, so it can be stopped and started again.

No network is best at everything, so they are mixed, each limit chosen by eye:

- Paint: PBRify V4 where the game's has grain (stone, wood, dirt), V3 where it is smooth. On skies and soft shine V4 makes up
  a weave and cracks. See `grain()`.
- Smoke and clouds: no network. All of them turn the squares of the texture compression into scratches.
- Normal and specular maps and see-through parts: V3, the truest.
- Interface: HDcube; Upscayl's standard model where its edges are clearly steeper, which are pictures that are soft in the
  game; UltraSharp V2 for the see-through parts.

HDcube 4 (github.com/Venomalia/HDcube) as `models/hdcube4.onnx` and UltraSharp V2 (Kim2091, huggingface.co/Kim2091/UltraSharpV2,
not for commercial use) as `models/ultrasharp2.onnx`.

PBRify (Kim2091, CC0): `4x-PBRify_UpscalerV4.safetensors` and `4x-PBRify_RPLKSRd_V3.pth` from the releases of
github.com/Kim2091/Kim2091-Models. `export.py <file> <models/pbrify_v4.onnx or models/pbrify_v3.onnx>` makes them ready, and
`1x-PBRify_NormalV3.pth` from github.com/Kim2091/PBRify_Remix as `models/pbrify_normal.onnx`, with 256 as third argument; it
needs `torch torchvision spandrel onnx`, `make_pack.py` needs `onnxruntime-directml numpy pillow`. V4 gives bad numbers in
half precision. About five hours for the whole game on an RX 9070 XT.

Build `to_dds.cpp` once, with clang-cl or MSVC. The renderer looks for packs in `texture_packs/` beside the program;
`native_renderer_upscaled` switches it on and off.
