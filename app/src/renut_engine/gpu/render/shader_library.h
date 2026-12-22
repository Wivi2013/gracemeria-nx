#pragma once

#include <cstdint>
#include <memory>

#include <plume_render_interface.h>

#include "shader_cache.h"

namespace renut::gpu {

uint64_t HashShaderContainer(const uint8_t *container);

const ShaderCacheEntry *FindShaderEntry(uint64_t hash);

extern const ShaderVertexInput *g_activeShaderVertexInputs;
extern const ShaderLiteral *g_activeShaderLiterals;

std::unique_ptr<plume::RenderShader> CreateCachedShader(plume::RenderDevice *device,
                                                        const ShaderCacheEntry &entry);

void CaptureMissingShader(const uint8_t *container, bool pixel_shader, uint64_t hash);

uint64_t ShaderCacheHostBytes();

void ShaderBoolSpecMask(const ShaderCacheEntry &entry, uint32_t mask[8]);

}
