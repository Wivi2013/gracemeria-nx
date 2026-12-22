#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace plume {
struct RenderDevice;
struct RenderShader;
}
struct ShaderCacheEntry;
struct ShaderVertexInput;
struct ShaderLiteral;

namespace banjo::renut_gpu::deko3d {

bool PackageAvailable();

bool InstalledShaderTable(std::vector<ShaderCacheEntry> &entries, std::vector<ShaderVertexInput> &inputs,
                          std::vector<ShaderLiteral> &literals);

std::unique_ptr<plume::RenderShader> CreateGameShader(plume::RenderDevice *device, uint64_t hash);

bool BoolSpecMask(uint64_t hash, uint32_t mask[8]);

void InstallShaderCache();
void SaveShaderCache();

struct ShaderPrepProgress {
  std::atomic<bool> active{false};
  std::atomic<uint32_t> done{0}, total{0}, compiled{0}, failed{0};
};
ShaderPrepProgress &ShaderPrep();
void PrepareListedVariants();

std::string Report();

void TraceFrameBoundary();

}
