#include <rex/logging.h>
#include "Fps.h"
#include <renut_engine/hooks.h>
#include <renut_engine/Timer.h>
#include <rex/hook.h>
#include "profiler/profiler.h"

REXCVAR_DEFINE_BOOL(deadpool_fps_overlay_skip_empty, true, "Banjo/Enhancements",
                    "deadpool-nx: the FPS overlay draws no window while it has nothing to show (no counter yet, no host "
                    "or generated rate). false: an empty box in the corner then, as before");

namespace banjo::harvest { void Fotograma(); }
namespace banjo::renderdoc { void GameFrame(); }

void RenutCountShownFrame() {
    static FPSCounter *const shown_counter = fpsManager.GetCreateCounter("Shown");
    shown_counter->Tick();
}

#if KATAMARI_BANJO_ADDRESS_HOOKS
REX_EXTERN(__imp__appMainTickPreDraw);
REX_HOOK_RAW(appMainTickPreDraw){
    Timer timer;
    timer.start();
    __imp__appMainTickPreDraw(ctx, base);
    timer.stop();
    cpuMS = timer.elapsedMilliseconds();
    banjo::profiler::RecordTick(cpuMS);
    auto fpshook = fpsManager.GetCreateCounter("Tick");
    fpshook->Tick();
}

void renutFrameLimit();
void renutApplyShaderCompileMode();

REX_EXTERN(__imp__appMainDraw);
REX_HOOK_RAW(appMainDraw){
    static uint32_t drawTicks = 0;
    if (++drawTicks <= 6 || (drawTicks % 300) == 0) {
        REXLOG_INFO("game: appMainDraw tick {}", drawTicks);
    }
    renutApplyShaderCompileMode();

    Timer timer;
    timer.start();
    __imp__appMainDraw(ctx, base);
    timer.stop();
    gpuMS = timer.elapsedMilliseconds();
    banjo::profiler::RecordDraw(gpuMS);

    renutFrameLimit();

    banjo::profiler::FrameBoundary();
    banjo::harvest::Fotograma();
    banjo::renderdoc::GameFrame();
}
#endif

void FPSCounter::Tick(){
    auto Time = std::chrono::steady_clock::now();
    std::chrono::duration<double, std::milli> delta = Time - lastTick;
    lastTick = Time;
    float ms = static_cast<float>(delta.count());
    frameTimes.push_back(ms);
    if (frameTimes.size() > AverageCount) {
        frameTimes.erase(frameTimes.begin());
    }
    float total = 0.0f;
    for (float f : frameTimes) {
        total += f;
    }
    averageMs = total / frameTimes.size();
    averageFps = 1000.0f / averageMs;
}

