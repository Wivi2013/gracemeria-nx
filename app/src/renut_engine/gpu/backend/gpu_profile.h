#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace renut::gpu {
struct VideoState;
}

namespace renut::gpu::gpu_profile {

uint32_t Label(std::string_view name);

void Mark(VideoState &s, uint32_t label);
std::string_view Name(uint32_t label);
void CountDraw(VideoState &s, uint32_t label);

void BeginList(VideoState &s);
void EndList(VideoState &s, bool last_in_frame);

void Collect(VideoState &s, uint32_t slot);

extern bool g_recording_timed;
inline bool Timed() { return g_recording_timed; }

void RequestFrameDiagCapture();
std::string FrameDiagStatus();

extern std::atomic<bool> g_frame_diag_recording;
inline bool FrameDiagActive() {
  return g_frame_diag_recording.load(std::memory_order_relaxed);
}
void FrameDiagNoteEvent(std::string_view line);
uint32_t FrameDiagNextDrawOrdinal();

}
