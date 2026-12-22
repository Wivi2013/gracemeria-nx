#include "shader_prep_screen.h"

#if defined(__SWITCH__)
#include <algorithm>
#include <cstdio>

#include <imgui.h>

#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>

#include "renut_engine/gpu/banjo_renut_deko3d.h"

namespace {

class ShaderPrepDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit ShaderPrepDialog(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

  bool WantsFrame() const override {
    return banjo::renut_gpu::deko3d::ShaderPrep().active.load(std::memory_order_relaxed);
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    auto& p = banjo::renut_gpu::deko3d::ShaderPrep();
    if (!p.active.load(std::memory_order_relaxed)) return;
    const unsigned done = p.done.load(), total = std::max(1u, p.total.load()), compiled = p.compiled.load();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 2.0f);
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (ImGui::Begin("##shaderprep", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoInputs)) {
      ImGui::SetCursorPos(ImVec2(io.DisplaySize.x * 0.1f, io.DisplaySize.y * 0.4f));
      ImGui::BeginGroup();
      ImGui::Text("Preparing shaders: %u of %u", done, total);
      char label[64];
      std::snprintf(label, sizeof(label), "%u%%", done * 100 / total);
      ImGui::ProgressBar(float(done) / float(total), ImVec2(io.DisplaySize.x * 0.8f, 0), label);
      ImGui::TextDisabled("Compiled on this console so far: %u. Later starts skip this.", compiled);
      ImGui::EndGroup();
    }
    ImGui::End();
    ImGui::PopFont();
  }
};

}

void RegisterShaderPrepScreen(rex::ui::ImGuiDrawer* drawer) {
  drawer->AddDialog(new ShaderPrepDialog(drawer));
}
#else
void RegisterShaderPrepScreen(rex::ui::ImGuiDrawer*) {}
#endif
