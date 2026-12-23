#pragma once

// Translates the game's shaders (Xenos microcode) to HLSL functions for the native renderer.

#include <cstdint>
#include <string>
#include <vector>

struct TranslatedShader {
  // void Shader(float4 input[16], out float4 o[16], out float4 position), or an empty string with the
  // reason in error. A pixel shader that sets the depth leaves it in position.x. The code around it provides: C[256] (the float constants), Fetch(sampler,
  // uv), Vertex(stream, byte offset) (a word, bytes in order), Highlight(layer, exponent, cosine).
  std::string code, error;
  uint32_t textures = 0;         // a bit per sampler
  bool writes_depth = false;
  // The constant with the first of the level's three light directions, -1: none. Their colours are in
  // 0-2. lit: the shader does all the light itself; else it only adds the normal map's part to light
  // baked into the vertex colours.
  int lights = -1;
  bool lit = false;
  // The constant with the first of the three colours of its highlights, -1: none. 0: it has no normal map either and all
  // its light is baked, 0-2 are no lamps.
  int shines = -1;
  std::vector<uint32_t> streams;  // the vertex fetch constants, numbered as Vertex() gets them
};

// The boolean constants a shader reads, as indices into their 256 bits.
std::vector<uint32_t> ShaderBooleans(const std::vector<uint32_t>& microcode);

// microcode is big-endian, booleans (8 words) host-endian; their values are compiled in.
TranslatedShader TranslateShader(const std::vector<uint32_t>& microcode, bool pixel,
                                 const uint32_t booleans[8]);
