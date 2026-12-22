#pragma once

#include <cstddef>
#include <string>

namespace rex::ui {
class Window;
}

namespace renut::mnk {

void AttachWindow(rex::ui::Window* window);
void DetachWindow();

bool Active();

void SetOverlayOpen(bool open);

void BeginCapture();
void CancelCapture();
bool IsCapturing();
bool TakeCaptured(std::string& out_key_name);

struct BindInfo {
  const char* cvar;
  const char* label;
  const char* section;
};

const BindInfo* BindList(std::size_t& out_count);

}