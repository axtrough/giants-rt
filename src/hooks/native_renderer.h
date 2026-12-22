#pragma once

#include <string>

// Starts the native renderer's window (once) when native_renderer is on.
void NativeRendererTick();
// What the last half second was like, for people. From any thread.
std::string NativeRendererNumbers();
