// Extracts the textures and material bindings of one of the game's archives (.bld, only read) for
// make_maps.py. The readers in alchemy/ are copied from the Giants Reverse project.
//
// Usage: extract <archive.bld> <output folder>
// Writes <key>.dds for every image, images.tsv (key, name, width, height) and materials.tsv (key of
// the diffuse, normal and specular texture and the specular exponent, one line per use).

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <utility>

#include "alchemy/xbox360_texture.h"
#include "giants/iga_archive.h"
#include "giants/igz_scene.h"

using namespace giants;

// The same samples and hash as TextureInfo::Content in src/hooks/native_renderer.cpp: the renderer
// finds the maps of a texture by it.
static uint64_t Key(const uint8_t* data, size_t size) {
  uint64_t hash = 14695981039346656037ull;
  for (size_t i = 0; i < 64; ++i) {
    uint64_t words[2];
    std::memcpy(words, data + (size / 64 * i & ~size_t(15)), 16);
    for (const uint64_t word : words) hash = (hash ^ word) * 1099511628211ull;
  }
  return hash;
}

int main(int argc, char** argv) {
  if (argc != 3) return std::fprintf(stderr, "usage: extract <archive.bld> <output folder>\n"), 2;
  const std::filesystem::path out = argv[2];
  std::filesystem::create_directories(out);
  auto archive = IgaArchive::Open(argv[1]);
  if (!archive) return std::fprintf(stderr, "cannot read %s\n", argv[1]), 1;
  FILE* images = std::fopen((out / "images.tsv").string().c_str(), "w");
  FILE* materials = std::fopen((out / "materials.tsv").string().c_str(), "w");
  if (!images || !materials) return std::fprintf(stderr, "cannot write to %s\n", argv[2]), 1;

  for (size_t file : archive->FindByExtension(".bld")) {
    auto data = archive->ReadFile(file);
    auto scene = data ? IgzScene::Parse(data->data(), data->size()) : nullptr;
    if (!scene) continue;
    const IgzScene& z = *scene;

    std::map<uint64_t, std::string> keys;  // of an igImage2
    for (const auto& image : z.Images()) {
      auto stored = z.MemoryHandleData(z.Be32(image.object + 0x48));
      if (!stored || !image.width || !image.height) continue;
      const uint32_t mips = z.Be32(image.object + 0x34) & 0xFFFF;
      const uint32_t block = BlockSizeFromStorage(image.width, image.height, mips, stored->size());
      if (!block) continue;  // not BC1 or BC3
      const uint32_t columns = (image.width + 3) / 4, rows = (image.height + 3) / 4;
      const size_t base = size_t((columns + 31) & ~31u) * ((rows + 31) & ~31u) * block;
      char key[17];
      std::snprintf(key, sizeof(key), "%016llx", (unsigned long long)Key(stored->data(), base));
      keys[image.object] = key;
      std::fprintf(images, "%s\t%s\t%d\t%d\n", key, image.name.c_str(), image.width, image.height);
      const auto path = out / (std::string(key) + ".dds");
      // Textures of 16 texels or less lie inside the packed mip tail; too small for these maps.
      if (std::min(image.width, image.height) <= 16 || std::filesystem::exists(path)) continue;
      auto linear = UntileTexture(stored->data(), stored->size(), columns, rows, block);
      SwapEndian16(linear.data(), linear.size());
      uint32_t header[32] = {0x20534444, 124, 0x1007, uint32_t(image.height), uint32_t(image.width)};
      header[19] = 32;
      header[20] = 4;
      header[21] = block == 8 ? 0x31545844 : 0x35545844;  // DXT1, DXT5
      header[27] = 0x1000;
      if (FILE* f = std::fopen(path.string().c_str(), "wb")) {
        std::fwrite(header, 1, 128, f);
        std::fwrite(linear.data(), 1, linear.size(), f);
        std::fclose(f);
      }
    }

    std::map<uint64_t, std::string> types;
    for (const auto& type : z.type_names()) {
      for (uint64_t object : z.Objects(type)) types[object] = type;
    }
    auto key_at = [&](uint64_t texture_attr) -> std::string {
      auto image = z.Deserialize(z.Be32(texture_attr + 0x30));  // igTextureAttr2's igImage2
      return image && keys.count(*image) ? keys[*image] : "";
    };
    for (uint64_t technique : z.Objects("tfbRuntimeTechniqueInstance")) {
      auto list = z.Deserialize(z.Be32(technique + 0x30));
      if (!list) continue;
      const uint32_t count = z.Be32(*list + 8);
      auto attrs = z.Deserialize(z.Be32(*list + 20));
      if (!attrs || count > 64) continue;
      std::map<uint32_t, std::string> units;
      float exponent[2] = {-1, -1};  // of layers 1 and 2; -1: not stored
      for (uint32_t i = 0; i < count; ++i) {
        auto attr = z.Deserialize(z.Be32(*attrs + 4 * i));
        if (!attr || !types.count(*attr)) continue;
        const std::string& type = types[*attr];
        if (type == "tfbAlphaTextureUnitIDAttr") {
          for (uint32_t field = 8; field < 32; field += 4) {
            auto texture = z.Deserialize(z.Be32(*attr + field));
            if (!texture || !types.count(*texture) || types[*texture] != "igTextureAttr2") continue;
            units[z.Be32(*attr + 8) >> 16] = key_at(*texture);
            break;
          }
        }
        for (int layer = 0; layer < 2; ++layer) {
          if (type != "tfbMulti2Layer" + std::to_string(layer + 1) + "ExtraValuesAttr") continue;
          const uint32_t bits = z.Be32(*attr + 24);  // the third of its four values
          std::memcpy(&exponent[layer], &bits, 4);
        }
      }
      // Units: diffuse, normal, specular of both layers.
      const uint32_t layers[2][3] = {{0, 4, 6}, {1, 8, 10}};
      for (int layer = 0; layer < 2; ++layer) {
        const auto& unit = layers[layer];
        if (units[unit[0]].empty()) continue;
        std::fprintf(materials, "%s\t%s\t%s\t%g\n", units[unit[0]].c_str(), units[unit[1]].c_str(),
                     units[unit[2]].c_str(), exponent[layer]);
      }
    }
  }
  std::fclose(images);
  std::fclose(materials);
}
