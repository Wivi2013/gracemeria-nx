#include <rex/audio/wma_player.h>
#include <rex/cvar.h>
#include <rex/input/input_system.h>

REXCVAR_DEFINE_INT32(window_width, 0, "UI/Window", "Unused by the recompiler");
REXCVAR_DEFINE_INT32(window_height, 0, "UI/Window", "Unused by the recompiler");
REXCVAR_DEFINE_INT32(video_mode_width, 1280, "Display", "Unused by the recompiler");
REXCVAR_DEFINE_INT32(video_mode_height, 720, "Display", "Unused by the recompiler");
REXCVAR_DEFINE_STRING(resolution, "", "Display", "Unused by the recompiler");
REXCVAR_DEFINE_DOUBLE(video_mode_refresh_rate, 60.0, "Display", "Unused by the recompiler");

namespace rex::input {
X_RESULT InputSystem::GetState(uint32_t, X_INPUT_STATE*) {
  return X_ERROR_DEVICE_NOT_CONNECTED;
}
bool InputSystem::IsUserConnected(uint32_t) {
  return false;
}
}  // namespace rex::input

namespace rex::audio {
void WmaPlayer::Play(Reader, std::string, SongEnded) {}
void WmaPlayer::Stop() {}
}  // namespace rex::audio
