#pragma once
// For the replay: there is no game window to show the picture in.
#include <d3d12.h>
namespace rex::ui::d3d12 {
inline void SetOtherPicture(ID3D12Resource*) {}
}  // namespace rex::ui::d3d12
