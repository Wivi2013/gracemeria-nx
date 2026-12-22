#pragma once
#include "imgui.h"

inline bool AppImGuiReady() {
  return ImGui::GetCurrentContext() != nullptr && ImGui::GetFrameCount() > 0;
}
