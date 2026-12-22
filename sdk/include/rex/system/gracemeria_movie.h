#pragma once
#include <cstdint>
#include <string_view>

namespace gracemeria::movie {

bool IsMoviePack(std::string_view path);
void NoteOpen(int delta);
void NoteRead();
bool Playing(int64_t window_ms);

}
