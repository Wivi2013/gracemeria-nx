#pragma once
#include "profiler/banjo_pc_profiler.h"
#include "banjo_pgo.h"
#include "renut_bolt.h"
#include <rex/filesystem.h>
#include <rex/platform.h>
#include <rex/rex_app.h>
#include "renut_engine/overlays/fps_overlay_dialog.h"
#include "renut_engine/renut_logging.h"
#include "renut_engine/overlays/renut_logging_overlay.h"
#if !REX_PLATFORM_SWITCH
#include "renut_engine/overlays/path_setup_wizard.h"
#include "renut_engine/overlays/mnk_controls_dialog.h"
#endif
#include "renut_engine/mnk_controls.h"
#include "renut_engine/Timer.h"
#include "renut_engine/Fps.h"
#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/hooks.h"
#include "renut_engine/dlc_install.h"
#include "profiler/profiler.h"
#include "profiler/profiler_overlay.h"
#include "game_menu.h"
#include "shader_prep_screen.h"
#include "me/me_native_system.h"
#if BANJO_RENUT_RENDERER
#include "renut_engine/gpu/banjo_renut_select.h"
#include "renut_engine/gpu/overlay/app_integration.h"
#include "renut_engine/gpu/banjo_renut_capture.h"
#include "renut_engine/gpu/guest/guest_records.h"
#endif
#include "cpu/banjo_enhancements.h"
#if defined(KATAMARI_BUILTIN_CONFIG)
#include "katamari_builtin_config.h"
#endif
namespace blur::small_alloc {
void Enable();
}
#include "native/nfsmw_nativo_captura.h"
#if !REX_PLATFORM_SWITCH
#include "profiler/nfsmw_perfil_pc.h"
#endif
#include <rex/ui/window.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

REXCVAR_DECLARE(bool, banjo_show_fps);
REXCVAR_DECLARE(bool, switch_apm_on_thread);
REXCVAR_DECLARE(int32_t, ac6_switch_gpu_mhz);
REXCVAR_DECLARE(int32_t, ac6_switch_cpu_mhz);
REXCVAR_DECLARE(bool, ac6_switch_clocks_reverse);
REXCVAR_DECLARE(bool, banjo_diag_runtime_census);
namespace renut::gpu {
void S4CaptureRequest(int delay_ms, const char *why);
}
#if REX_PLATFORM_SWITCH
extern void (*rex_switch_capture_combo)();
#endif

namespace ac6_paths {
inline void MergeInto(const std::filesystem::path& from, const std::filesystem::path& to, int& moved, int& failed) {
    std::error_code ec;
    std::filesystem::create_directories(to, ec);
    std::vector<std::filesystem::path> entries;
    for (auto it = std::filesystem::directory_iterator(from, ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec))
        entries.push_back(it->path());
    if (ec) {
        std::fprintf(stderr, "[paths]   could not list %s: %s\n", from.string().c_str(), ec.message().c_str());
        ++failed;
        return;
    }
    for (const auto& src : entries) {
        const auto dst = to / src.filename();
        std::error_code e;
        if (std::filesystem::is_directory(src, e) && std::filesystem::is_directory(dst, e)) {
            MergeInto(src, dst, moved, failed);
            std::filesystem::remove(src, e);
            continue;
        }
        if (std::filesystem::exists(dst, e)) std::filesystem::remove_all(dst, e);
        e.clear();
        std::filesystem::rename(src, dst, e);
        if (e) {
            std::fprintf(stderr, "[paths]   could not move %s: %s\n", src.string().c_str(), e.message().c_str());
            ++failed;
        } else {
            ++moved;
        }
    }
}
}

inline bool Ac6MoveUserData(const std::filesystem::path& old_user, const std::filesystem::path& new_user) {
    std::error_code ec;
    if (!std::filesystem::is_directory(old_user, ec)) return true;
    if (!std::filesystem::exists(new_user, ec)) {
        std::filesystem::rename(old_user, new_user, ec);
        std::fprintf(stderr, "[paths] renut/ -> userdata/: %s\n", ec ? ec.message().c_str() : "moved");
        if (!ec) return true;
    } else {
        std::fprintf(stderr, "[paths] renut/ and userdata/ both exist: moving renut/'s entries into userdata/\n");
    }
    int moved = 0, failed = 0;
    ac6_paths::MergeInto(old_user, new_user, moved, failed);
    std::fprintf(stderr, "[paths] renut/ -> userdata/: %d entries moved, %d failed\n", moved, failed);
    std::filesystem::remove(old_user, ec);
    const bool old_left = std::filesystem::is_directory(old_user, ec) &&
                          std::filesystem::directory_iterator(old_user, ec) != std::filesystem::directory_iterator();
    if (old_left) std::fprintf(stderr, "[paths] renut/ still holds entries: it stays the user data folder\n");
    return !old_left;
}

REXCVAR_DECLARE(bool, banjo_mesa_disk_cache_off);
REXCVAR_DECLARE(bool, masseffect_nvk_cache_per_stage);
REXCVAR_DECLARE(bool, banjo_gpu_boost);
#if BANJO_RENUT_RENDERER
REXCVAR_DECLARE(bool, banjo_renut_linked_stages);
#endif
REXCVAR_DECLARE(bool, banjo_gpu_zcull_greater);
#if REX_PLATFORM_SWITCH
extern "C" {
void RexSwitchApmRequestGpuMhz(int mhz);
void RexSwitchApmRequestCpuMhz(int mhz);
void RexSwitchApmApply(void);
void RexSwitchClocksReverseEnable(int enabled);
}
#endif

namespace renut { void RegisterBranchThunks(); }

extern "C" const char* RexAppBuildStamp(void);

class RenutApp : public rex::ReXApp {
public:
    RenutApp(rex::ui::WindowedAppContext& ctx, std::string_view name, rex::PPCImageInfo info)
        : rex::ReXApp(ctx, name, info), app_name_(name) {}

    static std::unique_ptr<rex::ui::WindowedApp> Create(
        rex::ui::WindowedAppContext& ctx) {
        return std::unique_ptr<RenutApp>(new RenutApp(ctx, "renut", PPCImageConfig));
    }

    std::string ValidateXexEntryPoint(uint32_t entry_point) const override {
        constexpr uint32_t kTitleUpdate2EntryPoint = 0x821F69B0;
        if (entry_point == kTitleUpdate2EntryPoint) {
            return {};
        }
        return fmt::format("Ace Combat 6 requires Title Update 2. Loaded entry point {:08X}, expected {:08X}. "
                           "Place the matching default.xexp beside default.xex in game_root, "
                           "or in the update folder beside the executable.", entry_point, kTitleUpdate2EntryPoint);
    }

    std::string_view BuiltInConfig() const override {
#if defined(KATAMARI_BUILTIN_CONFIG)
        return kKatamariBuiltInConfig;
#else
        return {};
#endif
    }
    std::string_view DefaultConfigFile() const override {
#if defined(KATAMARI_BUILTIN_CONFIG)
        return kKatamariPlayerConfig;
#else
        return {};
#endif
    }


    void OnConfigureFonts(ImFontAtlas* atlas) override { blur::AddGameMenuFonts(atlas); }

    void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
#if BANJO_RENUT_RENDERER
        if (!banjo::renut_gpu::Active()) return;
#endif
        SetGuestFrameStats([] {
            const renut::frame_stats::Snapshot snap = renut::frame_stats::Get();
            rex::ui::FrameStats f;
            f.fps = snap.fps;
            f.frame_time_ms = snap.frame_ms;
            f.frame_count = snap.fps > 0.0 ? 1 : 0;
            return f;
        });
        fps_dialog_ = std::make_unique<FpsOverlayDialog>(drawer);
        fps_dialog_->fpsManager = &fpsManager;
        fpsManager.showFPS = REXCVAR_GET(banjo_show_fps);
        fpsManager.GetCreateCounter("Shown");
        drawer->AddDialog(fps_dialog_.get());
        drawer->AddDialog(new RenuLogOverlayDialog(drawer));
#if REX_PLATFORM_SWITCH
        if (REXCVAR_QUERY(bool, s4ep2_capture_combo) && REXCVAR_QUERY(bool, s4ep2_frame_capture))
          rex_switch_capture_combo = [] { renut::gpu::S4CaptureRequest(0, "button (L3 + R3)"); };
#endif
        profiler_dialog_ = std::make_unique<ProfilerOverlayDialog>(drawer);
        drawer->AddDialog(profiler_dialog_.get());
        RegisterShaderPrepScreen(drawer);
        game_menu_ = std::make_unique<blur::GameMenuDialog>(drawer, config_path(), [this] { return runtime(); },
                                                            [this] { return immediate_drawer(); });
#if !REX_PLATFORM_SWITCH
        path_wizard_ = new PathSetupWizard(drawer);
        drawer->AddDialog(path_wizard_);

        mnk_dialog_ = std::make_unique<MnkControlsDialog>(drawer);
        drawer->AddDialog(mnk_dialog_.get());
        renut::mnk::AttachWindow(window());
#endif
    }

    void OnPreSetup(rex::RuntimeConfig& config) override {
        banjo::ApplyMasterSwitches();
#if REX_PLATFORM_SWITCH
        if (banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_mesa_disk_cache_off))) {
            setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
        }
        if (banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_zcull_greater))) {
            setenv("NVK_ZCULL", "greater", 1);
        }
        bool per_stage_cache = banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu,
                                                        REXCVAR_GET(masseffect_nvk_cache_per_stage));
#if BANJO_RENUT_RENDERER
        if (per_stage_cache && banjo::renut_gpu::Active() &&
            banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_renut_linked_stages))) {
            per_stage_cache = false;
        }
#endif
        if (per_stage_cache) {
            setenv("NVK_SWITCH_STAGE_CACHE", "1", 1);
        }
        RexSwitchClocksReverseEnable(REXCVAR_GET(ac6_switch_clocks_reverse) ? 1 : 0);
        {
            const int gpu_mhz =
                banjo::EnhancementActive(banjo::EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_boost))
                    ? int(REXCVAR_GET(ac6_switch_gpu_mhz))
                    : 0;
            const int cpu_mhz = int(REXCVAR_GET(ac6_switch_cpu_mhz));
            RexSwitchApmRequestGpuMhz(gpu_mhz);
            RexSwitchApmRequestCpuMhz(cpu_mhz);
            REXLOG_INFO("[clocks] handheld: initial GPU request {} MHz, initial CPU request {} MHz; details in rex_stderr.log",
                        gpu_mhz, cpu_mhz);
            if (gpu_mhz > 0 || cpu_mhz > 0) {
                if (REXCVAR_GET(switch_apm_on_thread))
                    apm_thread_ = std::thread([] { RexSwitchApmApply(); });
                else
                    RexSwitchApmApply();
            }
        }
#endif
#if BANJO_RENUT_RENDERER
        if (banjo::renut_gpu::Active()) {
            renut::gpu::ConfigureRuntime(config);
            banjo::profiler::SetRendererInfo("Renut native (Direct3D level, plume)", "");
            return;
        }
#endif
        if (me::native::Enabled()) {
            config.graphics = me::native::CreateGraphicsSystem();
            banjo::profiler::SetRendererInfo("Native Vulkan (PM4 ring)", "");
        }
    }

#if BANJO_RENUT_RENDERER
    std::unique_ptr<rex::ui::ImmediateDrawer> OnCreateImmediateDrawer() override {
        if (banjo::renut_gpu::Active()) return renut::gpu::CreateOverlayDrawer();
        return rex::ReXApp::OnCreateImmediateDrawer();
    }
    void OnWindowPixelSizeChanged(uint32_t pixel_width, uint32_t pixel_height) override {
        rex::ReXApp::OnWindowPixelSizeChanged(pixel_width, pixel_height);
        if (banjo::renut_gpu::Active()) renut::gpu::OnWindowResized();
    }
    void StartRenutRenderer() {
        if (banjo::renut_gpu::Active())
            renut::gpu::StartRenderer(app_context(), [this] { return imgui_drawer(); });
    }
#else
    void StartRenutRenderer() {}
#endif

    void OnPreLaunchModule() override {
        renut::RegisterBranchThunks();
#if BANJO_RENUT_RENDERER
        if (banjo::renut_gpu::Active())
            renut::gpu::records::PrepareBeforeGame();
#endif
    }

    void OnPostSetup() override {
        REXLOG_INFO("[build] {}", RexAppBuildStamp());
        blur::small_alloc::Enable();
        renut::dlc::InstallPackages(runtime());
        banjo::LogEnhancements();
        banjo::pc_profiler::Start();
        banjo::profiler::Start();
#if BANJO_RENUT_RENDERER
        if (banjo::renut_gpu::Active()) {
            nfsmw::captura::Arrancar(nfsmw::captura::Capturador(
                [](rex::ui::RawImage& image) { return renut::gpu::CaptureFrame(image); }));
        } else
#endif
        nfsmw::captura::Arrancar([this]() -> rex::ui::Presenter* {
            const auto* rt = runtime();
            const auto* graphics = rt ? rt->graphics_system() : nullptr;
            return graphics ? graphics->presenter() : nullptr;
        });
#if !REX_PLATFORM_SWITCH
        nfsmw::perfil_pc::Arrancar();
#endif
        banjo::pgo::Start();
        renut::bolt::Start();
        bool renut_active = false;
#if BANJO_RENUT_RENDERER
        renut_active = banjo::renut_gpu::Active();
#endif
        if (!renut_active && REXCVAR_GET(banjo_diag_runtime_census)) {
            census_reporter_ = std::thread([this] {
                auto next = std::chrono::steady_clock::now();
                while (!census_stop_.load(std::memory_order_relaxed)) {
                    next += std::chrono::seconds(10);
                    while (!census_stop_.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < next)
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    if (!census_stop_.load(std::memory_order_relaxed)) banjo::CodegenChecksReport(10);
                }
            });
        }
    }

    void OnWindowFocusChanged(bool focused) override {
        if (!focused) {
            banjo::pgo::DumpNow();
            renut::bolt::DumpNow();
        }
    }

    void OnShutdown() override {
        game_menu_.reset();
        profiler_dialog_.reset();
        fps_dialog_.reset();
        census_stop_.store(true, std::memory_order_relaxed);
        if (census_reporter_.joinable()) census_reporter_.join();
        if (apm_thread_.joinable()) apm_thread_.join();
#if !REX_PLATFORM_SWITCH
        mnk_dialog_.reset();
#endif
#if BANJO_RENUT_RENDERER
        if (banjo::renut_gpu::Active()) renut::gpu::ShutdownRenderer();
#endif
        banjo::pc_profiler::Stop();
        nfsmw::captura::Parar();
#if !REX_PLATFORM_SWITCH
        nfsmw::perfil_pc::Parar();
#endif
        renut::mnk::DetachWindow();
        banjo::pgo::Stop();
        renut::bolt::Stop();
    }

    void OnConfigurePaths(rex::PathConfig& paths) override {
#if defined(KATAMARI_BUILTIN_CONFIG)
        paths.config_path = rex::filesystem::GetExecutableFolder() / "katamari.toml";
#endif
#if REX_PLATFORM_SWITCH && !defined(KATAMARI_BUILTIN_CONFIG)
        {
            const auto folder = rex::filesystem::GetExecutableFolder();
            if (!folder.empty()) {
                std::error_code ec;
                const auto old_toml = folder / "renut.toml", new_toml = folder / "ac6.toml";
                if (!std::filesystem::exists(new_toml, ec) && std::filesystem::exists(old_toml, ec)) {
                    std::filesystem::rename(old_toml, new_toml, ec);
                    std::fprintf(stderr, "[paths] renut.toml -> ac6.toml: %s\n", ec ? ec.message().c_str() : "moved");
                }
                paths.config_path = new_toml;
                const auto default_user = rex::filesystem::GetUserFolder() / GetName();
                if (paths.user_data_root == default_user) {
                    const auto old_user = folder / "renut", new_user = folder / "userdata";
                    paths.user_data_root = Ac6MoveUserData(old_user, new_user) ? new_user : old_user;
                    std::fprintf(stderr, "[paths] user data: %s\n", paths.user_data_root.string().c_str());
                    if (paths.cache_root == default_user / "cache")
                        paths.cache_root = paths.user_data_root / "cache";
                }
            }
        }
#endif
        if (paths.game_data_root.empty()) {
            const auto folder = rex::filesystem::GetExecutableFolder();
            std::error_code ec;
            const auto extracted = folder / "game_root";
            if (!folder.empty() && std::filesystem::is_directory(extracted, ec)) {
                paths.game_data_root = extracted;
            }
        }
        if (paths.update_data_root.empty()) {
            const auto folder = rex::filesystem::GetExecutableFolder();
            std::error_code ec;
            const auto update = folder / "update";
            if (!folder.empty() && std::filesystem::is_directory(update, ec)) {
                paths.update_data_root = update;
            }
        }
        renut::dlc::SetUserDataRoot(paths.user_data_root);
    }

#if !REX_PLATFORM_SWITCH
    std::optional<rex::PathConfig> OnFinalizePaths(
        const rex::PathConfig& defaults,
        std::function<void(rex::PathConfig)> resume) override
    {
        StartRenutRenderer();
        std::error_code given_ec;
        const bool given = !defaults.game_data_root.empty() &&
                           std::filesystem::is_regular_file(defaults.game_data_root / "default.xex", given_ec) &&
                           !PathConfigStore::TryLoad(app_name_);
        if (!path_wizard_ || given) {
            renut::dlc::SetUserDataRoot(defaults.user_data_root);
            return rex::ReXApp::OnFinalizePaths(defaults, std::move(resume));
        }
        path_wizard_->Init(app_name_, defaults, [resume](rex::PathConfig resolved) {
            renut::dlc::SetUserDataRoot(resolved.user_data_root);
            resume(resolved);
            });
        return std::nullopt;
    }
#else
    std::optional<rex::PathConfig> OnFinalizePaths(
        const rex::PathConfig& defaults,
        std::function<void(rex::PathConfig)> resume) override
    {
        StartRenutRenderer();
        return rex::ReXApp::OnFinalizePaths(defaults, std::move(resume));
    }
#endif

private:
    std::string      app_name_;
#if !REX_PLATFORM_SWITCH
    PathSetupWizard* path_wizard_ = nullptr;
    std::unique_ptr<MnkControlsDialog> mnk_dialog_;
#endif
    std::unique_ptr<FpsOverlayDialog> fps_dialog_;
    std::unique_ptr<ProfilerOverlayDialog> profiler_dialog_;
    std::unique_ptr<blur::GameMenuDialog> game_menu_;
    std::thread census_reporter_;
    std::thread apm_thread_;
    std::atomic<bool> census_stop_{false};
};
