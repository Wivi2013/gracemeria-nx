#pragma once

#include <functional>
#include <memory>

namespace rex {
struct RuntimeConfig;
namespace ui {
class ImGuiDrawer;
class ImmediateDrawer;
class WindowedAppContext;
}
}

namespace renut::gpu {

void ConfigureRuntime(rex::RuntimeConfig &config);

std::unique_ptr<rex::ui::ImmediateDrawer> CreateOverlayDrawer();

bool StartRenderer(rex::ui::WindowedAppContext &app_context,
                   std::function<rex::ui::ImGuiDrawer *()> imgui_drawer);

void OnWindowResized();

void ShutdownRenderer();

}
