#pragma once
// For the replay: there is no game window to show the picture in, it is kept.
#include <d3d12.h>
namespace rex::ui::d3d12 {
inline ID3D12Resource *other_picture = nullptr, *other_between = nullptr;
inline void SetOtherPicture(ID3D12Resource* picture, ID3D12Resource* between = nullptr) {
  other_picture = picture;
  other_between = between;
}
template <typename F>
void BeforeOtherPictureShown(F&&) {}
}  // namespace rex::ui::d3d12
