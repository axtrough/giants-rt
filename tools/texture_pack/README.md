# Upscaled textures

`make_pack.py <pack folder> <extracted folders...>` takes the textures `../material_maps/extract.cpp` got out of a copy of
the game's archives, makes them four times as
large in each direction with Upscayl's model and writes them as `textures/<name>.dds` (what the game loads, compressed by
`to_dds`) and `pictures/` (to look at). It skips what is there already, so it can be stopped and started again.

Build `to_dds.cpp` once, with clang-cl or MSVC. The renderer looks for the pack in `texture_packs/upscaled` beside the program;
`native_renderer_upscaled` switches it on and off.
