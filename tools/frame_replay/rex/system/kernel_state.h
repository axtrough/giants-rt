#pragma once
// Stand-in for the console's memory, which the replay fills with the frame's textures.
#include <cstdint>
#include <cstdlib>
namespace rex::system {
struct Memory {
  uint8_t* physical_membase() {
    static uint8_t* const base = static_cast<uint8_t*>(std::calloc(0x20000000, 1));
    return base;
  }
};
struct KernelState {
  Memory* memory() {
    static Memory memory;
    return &memory;
  }
};
inline KernelState* kernel_state() {
  static KernelState state;
  return &state;
}
}  // namespace rex::system
