#pragma once

#include <cstdint>
#include <vector>

namespace rex::system::xam {

using GamerPictureProvider = bool (*)(uint32_t width, uint32_t height, std::vector<uint32_t>& argb);

void SetGamerPictureProvider(GamerPictureProvider provider);
GamerPictureProvider GetGamerPictureProvider();

}
