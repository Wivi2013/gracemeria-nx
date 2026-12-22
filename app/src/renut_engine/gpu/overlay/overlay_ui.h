#pragma once

#include <cstdint>
#include <functional>

#include <plume_render_interface.h>

namespace renut::gpu::overlay {

class Dialog {
public:
  virtual ~Dialog() = default;
  virtual void Draw() = 0;
};

void AddDialog(Dialog *dialog);
void RemoveDialog(Dialog *dialog);

using UIThreadRunner = std::function<void(std::function<void()>)>;

bool Start(UIThreadRunner run_on_ui_thread);
void Stop();

void DrawLocked(plume::RenderCommandList *cmd, uint32_t width, uint32_t height);

}
