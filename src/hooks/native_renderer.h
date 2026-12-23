#pragma once

#include <string>

// Starts the native renderer's window (once) when native_renderer is on.
void NativeRendererTick();
// Right before the game reads the controllers for a frame: AMD Anti-Lag 2 holds the game back here. False: it is off.
bool NativeRendererBeforeInput();
// Whose graphics card draws the game: the PCI number, 0x1002 for AMD.
unsigned NativeRendererVendor();
// What the last half second was like, for people. From any thread.
std::string NativeRendererNumbers();
