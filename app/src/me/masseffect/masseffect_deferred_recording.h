#pragma once

#include <rex/ui/vulkan/device.h>

namespace masseffect::native::deferred {

using Functions = rex::ui::vulkan::VulkanDevice::Functions;

const Functions& Table(const Functions& real_fns);

PFN_vkVoidFunction Proc(PFN_vkGetDeviceProcAddr real, VkDevice device, const char* name);

void Drain();

void SetDirect(bool direct);

void Flush();

bool PacketBindPipeline(VkCommandBuffer cb, VkPipeline pipeline);
bool PacketBindSets(VkCommandBuffer cb, VkPipelineLayout layout, uint32_t first, uint32_t n,
                    const VkDescriptorSet* sets, uint32_t nd, const uint32_t* dynamic_offsets);
bool PacketPush(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset,
                uint32_t size, const void* data);
bool PacketViewport(VkCommandBuffer cb, const VkViewport& v);
bool PacketScissor(VkCommandBuffer cb, const VkRect2D& r);
bool PacketBlend(VkCommandBuffer cb, const float k[4]);
bool PacketBias(VkCommandBuffer cb, float constant, float clamp, float slope);
bool PacketStencil(VkCommandBuffer cb, uint32_t front, uint32_t back);
bool PacketVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer* buffers,
                         const VkDeviceSize* offsets);
bool PacketIndexBuffer(VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize offset, VkIndexType type);
bool PacketDrawIndexed(VkCommandBuffer cb, uint32_t count, uint32_t instances, uint32_t first, int32_t vertex_offset,
                       uint32_t first_instance);
bool PacketDraw(VkCommandBuffer cb, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance);

void ReportCalls(uint64_t swaps);

}
