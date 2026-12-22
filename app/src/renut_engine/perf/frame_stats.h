#pragma once
#include <cstdint>
#include <string>

namespace renut::frame_stats {

struct Snapshot {
    static constexpr int kHistory = 180;

    double fps = 0.0;
    double frame_ms = 0.0;
    double worst_ms = 0.0;
    double cpu_ms = 0.0;
    double gpu_ms = 0.0;
    bool gpu_known = false;
    double render_thread_ms = 0.0;
    bool render_thread_known = false;
    double update_ms = 0.0;
    double render_ms = 0.0;
    float history[kHistory] = {};
    int history_count = 0;
};

void OnGameFrame();
uint64_t GameFrames();

void OnGpuFrame(double ms);

void OnRenderThreadFrame(double busy_ms);

void OnGameThreadWait(double ms, int source = 0);
std::string WaitReport();
std::string PacingReport();

struct PacingSnapshot {
    int count = 0;
    double best_ms = 0.0;
    double worst_ms = 0.0;
    double median_ms = 0.0;
    double avg_ms = 0.0;
    double avg_fps = 0.0;
    double low1_fps = 0.0;
    int low1_count = 0;
    int stutters = 0;
    int hitches_45ms = 0;
    int vblank_pct[5] = {};
    double cur_cpu_active_ms = 0.0, avg_cpu_active_ms = 0.0;
    double cur_wait_fence_ms = 0.0, avg_wait_fence_ms = 0.0;
    double cur_wait_swap_ms = 0.0, avg_wait_swap_ms = 0.0;
    double cur_wait_display_ms = 0.0, avg_wait_display_ms = 0.0;
    double cur_wait_limiter_ms = 0.0, avg_wait_limiter_ms = 0.0;
    double cur_render_ms = 0.0, avg_render_ms = 0.0;
    double cur_gpu_ms = 0.0, avg_gpu_ms = 0.0;
};

Snapshot Get();
PacingSnapshot GetPacingSnapshot();

}
