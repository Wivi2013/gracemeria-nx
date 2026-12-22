#pragma once

#include "masseffect_native_draws.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace rex::memory {
class Memory;
}
namespace rex::ui {
class Presenter;
}
namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace masseffect::native {

struct RegistersCopy {
  uint32_t rb_surface_info = 0;
  uint32_t rb_color_info[4] = {};
  uint32_t rb_depth_info = 0;
  uint32_t rb_copy_control = 0;
  uint32_t rb_copy_dest_base = 0;
  uint32_t rb_copy_dest_pitch = 0;
  uint32_t rb_copy_dest_info = 0;
  uint32_t rb_color_clear = 0;
  uint32_t rb_color_clear_lo = 0;
  uint32_t rb_depth_clear = 0;
  uint32_t pa_sc_window_offset = 0;
  uint32_t pa_sc_window_scissor_tl = 0;
  uint32_t pa_sc_window_scissor_br = 0;
  uint32_t pa_su_sc_mode_cntl = 0;
  uint32_t pa_su_vtx_cntl = 0;
  uint32_t fetch_vertices[2] = {};
  bool tiles_once_extension = false;
  int32_t rect_override[4] = {};
  uint32_t banjo_surface_size = 0;
};

struct TextureSwap {
  uint32_t dword[6] = {};
};

class TargetsNative {
 public:
  static std::unique_ptr<TargetsNative> Create(const rex::ui::vulkan::VulkanDevice* vulkan_device,
                                                rex::memory::Memory* memory);
  virtual ~TargetsNative() = default;

  virtual bool Copy(const RegistersCopy& registers) = 0;

  virtual bool TilesOnceCheck(uint32_t surface_info, uint32_t color_info, uint32_t depth_info, uint32_t bottom) = 0;
  virtual bool CopyTilesOnce(const RegistersCopy& registers, const int32_t rect[4], uint32_t* base) = 0;
  virtual int ClearTilesOnce(const RegistersCopy& registers, const int32_t rect[4]) = 0;

  virtual bool Present(rex::ui::Presenter* presenter, const TextureSwap& swap, uint32_t width,
                         uint32_t height) = 0;

  virtual void RampGamma(const std::array<std::array<uint16_t, 3>, 256>& ramp) = 0;

  virtual bool Draw(const SubmissionDraw& submission) = 0;
  virtual StatsDraws StatsOfDraws() const = 0;
  virtual void WaitUploads() = 0;
  virtual size_t PendingCopies() const { return 0; }
  virtual void Stats(uint64_t& copies, uint64_t& cleared, uint64_t& presented,
                            uint64_t& rejections) const = 0;
  virtual void TimeGpuPerCategory(
      std::array<uint64_t, kGpuCategories>& nanoseconds) const = 0;
  virtual uint64_t ResolveClearsWidened() const { return 0; }
  virtual void TimeGpuAb(std::array<uint64_t, kGpuCategories>& on,
                         std::array<uint64_t, kGpuCategories>& off) const {
    on = {};
    off = {};
  }
  virtual void StatsPipeline(std::array<uint64_t, kGpuCategories>& fragments,
                                    std::array<uint64_t, kGpuCategories>& vertices,
                                    std::array<uint64_t, kGpuCategories>& primitives) const = 0;
};

}
