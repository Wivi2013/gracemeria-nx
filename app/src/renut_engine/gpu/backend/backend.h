#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include <plume_render_interface.h>

namespace renut::gpu {

enum class Backend { D3D12, Vulkan, Deko3D };

namespace detail {
extern uint8_t g_backend_plus1;
Backend LatchBackend();
}
inline Backend ActiveBackend() {
  const uint8_t b = detail::g_backend_plus1;
  return b ? static_cast<Backend>(b - 1) : detail::LatchBackend();
}
inline bool IsVulkan() { return ActiveBackend() == Backend::Vulkan; }
inline bool IsDeko3D() { return ActiveBackend() == Backend::Deko3D; }
inline bool UsesVulkanBindings() { return ActiveBackend() != Backend::D3D12; }
const char *BackendName(Backend backend);

plume::RenderShaderFormat HostShaderFormat();

std::unique_ptr<plume::RenderInterface> CreateRenderInterface();

plume::RenderBufferFlags AddressableBufferFlags();
plume::RenderBufferFlags StorageBufferFlags();

bool GraphicsPipelineCreated(const plume::RenderPipeline *pipeline);

bool TextureCreated(const plume::RenderTexture *texture);

bool ReportDeviceLost(plume::RenderDevice *device);

struct GpuMemoryUsage {
  bool valid = false;
  uint64_t local_used = 0, local_budget = 0;
  uint64_t shared_used = 0, shared_budget = 0;
};
GpuMemoryUsage QueryGpuMemory(plume::RenderDevice *device);

bool SetBlendConstant(plume::RenderCommandList *cmd, const float rgba[4]);

struct HostShaderBlob {
  const uint8_t *spirv = nullptr;
  size_t spirv_size = 0;
  const uint8_t *dxil = nullptr;
  size_t dxil_size = 0;
  const uint8_t *deko3d = nullptr;
  size_t deko3d_size = 0;
};

std::unique_ptr<plume::RenderShader> CreateHostShader(plume::RenderDevice *device,
                                                      const HostShaderBlob &blob,
                                                      const char *name);

}

#if defined(_WIN32)
#define RENUT_HOST_SHADER(stem)                                                    \
  ::renut::gpu::HostShaderBlob {                                                   \
    g_##stem##_spirv, sizeof(g_##stem##_spirv), g_##stem##_dxil, sizeof(g_##stem##_dxil) \
  }
#elif defined(PLUME_DEKO3D)
#define RENUT_HOST_SHADER(stem)                                                    \
  ::renut::gpu::HostShaderBlob {                                                   \
    g_##stem##_spirv, sizeof(g_##stem##_spirv), nullptr, 0, g_##stem##_deko3d, sizeof(g_##stem##_deko3d) \
  }
#else
#define RENUT_HOST_SHADER(stem)                                                    \
  ::renut::gpu::HostShaderBlob { g_##stem##_spirv, sizeof(g_##stem##_spirv), nullptr, 0 }
#endif
