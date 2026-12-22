#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace banjo::profiler {

void Start();

void RecordTick(double ms);
void RecordDraw(double ms);
void RecordLimiterWait(double ms);
void FrameBoundary();
void FrameBoundaryAtSwap();

void SetGpuFrameMs(double ms);
void RecordHostPresent();
void SetRenderThreadMs(double ms);
void SetRendererInfo(const char* api, const char* device);

enum class Series : uint32_t { kApplication, kTick, kDraw, kLimiterWait, kGpuFrame, kPresent, kRenderThread, kCount };
const char* SeriesName(Series s);
double Current(Series s);
bool HasValue(Series s);
std::string RendererApi();
std::string RendererDevice();

std::string ThreadCpuUsage();

struct ProcessCpuUsage {
  bool valid = false;
  double pct_one_core = 0.0;
  double pct_four_cores = 0.0;
};
ProcessCpuUsage QueryProcessCpuUsage();

}
