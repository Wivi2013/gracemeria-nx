#pragma once
#include <rex/cvar.h>

REXCVAR_DECLARE(bool, deadpool_fps_overlay_skip_empty);
REXCVAR_DECLARE(bool, banjo_show_fps);
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include "imgui.h"
#include "renut_engine/overlays/app_imgui.h"
#include "game_menu.h"
#include <algorithm>
#include <chrono>
#include <memory>
#include <vector>
#include <string>

inline double cpuMS;
inline double gpuMS;
inline int flock;

class FPSCounter {
public:
    std::string name;
    void Tick();
    int AverageCount = 100;
    std::vector<float> frameTimes;
    float averageFps = 0.0f;
    float averageMs = 0.0f;
    std::chrono::steady_clock::time_point lastTick = std::chrono::steady_clock::now();
};

class FPSManager {
public:
    std::vector<std::unique_ptr<FPSCounter>> counters;
    bool showFPS = true;

    FPSCounter* GetCreateCounter(const std::string& name) {
        for (auto& counter : counters) {
            if (counter->name == name) return counter.get();
        }
        auto newCounter = std::make_unique<FPSCounter>();
        newCounter->name = name;
        FPSCounter* ptr = newCounter.get();
        counters.push_back(std::move(newCounter));
        return ptr;
    }
};

class FpsOverlayDialog : public rex::ui::ImGuiDialog {
public:
    explicit FpsOverlayDialog(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {
        rex::ui::RegisterBind("bind_fps_overlay", "F1", "Toggle FPS overlay", [this] {
            rex::cvar::SetFlagByName("banjo_show_fps", REXCVAR_GET(banjo_show_fps) ? "false" : "true");
            });
    }

    ~FpsOverlayDialog() {
        rex::ui::UnregisterBind("bind_fps_overlay");
    }

    FPSManager* fpsManager = nullptr;

    bool WantsFrame() const override { return fpsManager && REXCVAR_GET(banjo_show_fps); }

    void OnDraw(ImGuiIO& io) override {

        if(flock > 120){ flock = 0;}
        else{ flock++; }

        if (!fpsManager || !REXCVAR_GET(banjo_show_fps)) return;
        if (!AppImGuiReady()) return;

        float hostFps = static_cast<float>(rex::cvar::Query<double>("present_host_fps"));
        float generatedFps = static_cast<float>(rex::cvar::Query<double>("present_fsr3_generated_fps"));
        if (REXCVAR_GET(deadpool_fps_overlay_skip_empty) && fpsManager->counters.empty() && hostFps <= 0.5f &&
            generatedFps <= 0.5f)
            return;

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDecoration;

        const blur::MenuLook look = blur::GameMenuLook(io);
        if (look.font) ImGui::PushFont(look.font, look.size);
        const float u = ImGui::GetFontSize();
        ImVec4 bg = look.bg;
        bg.w = std::min(bg.w, 0.9f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, look.rounding);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, look.border > 0.0f ? look.border : 1.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(u * 0.75f, u * 0.3f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
        ImGui::PushStyleColor(ImGuiCol_Border, look.accent_dim);
        ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
        ImGui::Begin("##FPSOverlay", nullptr, flags);

        for (auto& counter : fpsManager->counters) {
            ImGui::TextColored(look.accent, "%.0f FPS", counter->averageFps);
            if (cpuMS > 0.0) ImGui::TextColored(look.text_dim, "cpu %.1f ms", cpuMS);
            if (gpuMS > 0.0) ImGui::TextColored(look.text_dim, "gpu %.1f ms", gpuMS);
        }
        if (hostFps > 0.5f) ImGui::TextColored(look.text_dim, "%.0f FPS (host)", hostFps);
        if (generatedFps > 0.5f) ImGui::TextColored(look.text, "%.0f FPS (generated)", generatedFps);

        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(wp.x + 2.0f, wp.y + u * 0.3f),
                                                  ImVec2(wp.x + 2.0f + u * 0.18f, wp.y + ws.y - u * 0.3f),
                                                  ImGui::GetColorU32(look.accent));
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        if (look.font) ImGui::PopFont();
    }
};