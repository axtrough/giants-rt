# Material maps

Height, roughness and metal maps for the native renderer, made from the textures on the disc. The
game's files are only read.

1. Build the extractor (clang++, C++20), in this folder:
   `clang++ -std=c++20 -O2 -D_CRT_SECURE_NO_WARNINGS -I. -Ialchemy extract.cpp alchemy/iga_archive.cpp alchemy/igz_scene.cpp alchemy/lzma_decoder.cpp -o extract.exe`
2. `extract.exe <game>/level/Level_213_Tutotial.bld <work>/Level_213_Tutotial`
3. `python make_maps.py <work>/Level_213_Tutotial <build folder>/material_maps` (needs numpy, Pillow)

The renderer looks in `material_maps` in its working folder (`native_renderer_maps`). The maps are
derived from the game's textures: don't publish them.

What is measured and what is chosen:
- Height comes from the game's normal maps. Their relief is inside out on most level textures; that
  is detected from the painted colour and turned over.
- Roughness comes from the materials' specular exponents and specular maps. The exponent of
  materials that store none is taken as 1 (inferred, see make_maps.py).
- Metal is not in the game's data: the list METAL in make_maps.py is judged by eye.
