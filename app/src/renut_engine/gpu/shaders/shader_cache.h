#pragma once

#include <cstddef>
#include <cstdint>

struct ShaderCacheEntry {
  uint64_t hash;
  uint32_t dxilOffset;
  uint32_t dxilSize;
  uint32_t spirvOffset;
  uint32_t spirvSize;
  uint32_t specConstantsMask;
  uint32_t vertexFetchMemoryMask;
  uint32_t textureFetchMask;
  uint32_t memExportConstants[8];
  uint32_t floatConstants[8];
  uint32_t vertexInputOffset;
  uint32_t vertexInputCount;
  uint32_t literalOffset;
  uint32_t literalCount;
  uint32_t shaderFlags;
};

constexpr uint32_t kShaderFlagPixelKill = 1;
constexpr uint32_t kShaderFlagPixelDepth = 2;

struct ShaderLiteral {
  uint32_t reg;
  uint32_t value[4];
};
extern ShaderLiteral g_shaderLiterals[];

struct ShaderVertexInput {
  uint8_t usage;
  uint8_t usageIndex;
  uint8_t fetchIndex;
  uint8_t format;
  uint8_t flags;
  uint8_t strideDwords;
  uint16_t offsetDwords;
};

constexpr uint8_t kVertexInputBoundFetch = 4;
constexpr uint32_t kMaxBoundFetches = 16;

extern ShaderCacheEntry g_shaderCacheEntries[];
extern const size_t g_shaderCacheEntryCount;
extern ShaderVertexInput g_shaderVertexInputs[];

constexpr uint32_t kShaderCacheLayout = 7;
extern const uint32_t g_shaderCacheLayout;

extern const uint8_t g_compressedDxilCache[];
extern const size_t g_dxilCacheCompressedSize;
extern const size_t g_dxilCacheDecompressedSize;

extern const uint8_t g_compressedSpirvCache[];
extern const size_t g_spirvCacheCompressedSize;
extern const size_t g_spirvCacheDecompressedSize;
