# Upscaled textures

`make_pack.py <pack folder> <extracted folders...>` takes the textures `../material_maps/extract.cpp` got out of a copy of
the game's archives, makes them four times as
large in each direction with PBRify (with `--interface` only what the interface shows, with Upscayl's standard model) and writes them as `textures/<name>.dds` (what the game loads, compressed by
`to_dds`) and `pictures/` (to look at). It skips what is there already, so it can be stopped and started again.

PBRify (Kim2091, CC0): `4x-PBRify_UpscalerV4.safetensors` and `4x-PBRify_RPLKSRd_V3.pth` from the releases of
github.com/Kim2091/Kim2091-Models. `export.py <file> <models/pbrify_v4.onnx or models/pbrify_v3.onnx>` makes them ready, and
`1x-PBRify_NormalV3.pth` from github.com/Kim2091/PBRify_Remix as `models/pbrify_normal.onnx`, with 256 as third argument; it
needs `torch torchvision spandrel onnx`, `make_pack.py` needs `onnxruntime-directml numpy pillow`. V4 gives bad numbers in
half precision. About five hours for the whole game on an RX 9070 XT.

Build `to_dds.cpp` once, with clang-cl or MSVC. The renderer looks for packs in `texture_packs/` beside the program;
`native_renderer_upscaled` switches it on and off.
