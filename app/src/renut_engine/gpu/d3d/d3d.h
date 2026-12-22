#pragma once

#include <cstddef>

#include <rex/types.h>

namespace renut::gpu::d3d {

enum class ResourceType : u32 {
  VertexBuffer = 1,
  IndexBuffer = 2,
  Texture = 3,
  Surface = 4,
  VertexDeclaration = 5,
  VertexShader = 6,
  PixelShader = 7,
  ConstantBuffer = 8,
  CommandBuffer = 9,
  AsyncCommandBufferCall = 10,
  PerfCounterBatch = 11,
  OcclusionQueryBatch = 12,
  Volume = 16,
  VolumeTexture = 17,
  CubeTexture = 18,
  ArrayTexture = 19,
  LineTexture = 20,
};
constexpr u32 kCommonTypeMask = 0xF;

struct Resource {
  be_u32 Common;
  be_u32 ReferenceCount;
  be_u32 Fence;
  be_u32 ReadFence;
  be_u32 Identifier;
  be_u32 BaseFlush;
};
static_assert(sizeof(Resource) == 24);

struct TextureFetchConstant {
  be_u32 dword[6];
};
static_assert(sizeof(TextureFetchConstant) == 24);

constexpr u32 CpuToGpuAddress(u32 cpu_address) {
  return (cpu_address & 0x1FFFFFFFu) + (((cpu_address >> 20) + 0x200u) & 0x1000u);
}

struct VertexFetchConstant {
  be_u32 dword[2];
};
static_assert(sizeof(VertexFetchConstant) == 8);

struct BaseTexture {
  Resource resource;
  be_u32 MipFlush;
  TextureFetchConstant Format;
};
static_assert(sizeof(BaseTexture) == 52);
static_assert(offsetof(BaseTexture, Format) == 0x1C);

struct Surface {
  Resource resource;
  be_u32 word[6];
};
static_assert(sizeof(Surface) == 48);

struct VertexBuffer {
  Resource resource;
  VertexFetchConstant Format;
};
static_assert(sizeof(VertexBuffer) == 32);

struct IndexBuffer {
  Resource resource;
  be_u32 Address;
  be_u32 Size;
};
static_assert(sizeof(IndexBuffer) == 32);

struct Shader {
  Resource resource;
};
static_assert(sizeof(Shader) == 24);

struct ShaderContainer {
  be_u32 flags;
  be_u32 virtualSize;
  be_u32 physicalSize;
  be_u32 fieldC;
  be_u32 constantTableOffset;
  be_u32 definitionTableOffset;
  be_u32 shaderOffset;
  be_u32 field1C;
  be_u32 field20;
};
static_assert(sizeof(ShaderContainer) == 0x24);

constexpr u32 kTextureFetchSlots = 26;
constexpr u32 kVertexFetchConstants = 18;
constexpr u32 kFirstVertexFetchIndex = 78;

struct Constants {
  TextureFetchConstant TextureFetch[kTextureFetchSlots];
  VertexFetchConstant VertexFetch[kVertexFetchConstants];
  be_f32 VertexShaderF[256][4];
  be_f32 PixelShaderF[256][4];
  be_u32 VertexShaderB[4];
  be_u32 PixelShaderB[4];
  be_u32 VertexShaderI[16];
  be_u32 PixelShaderI[16];
};
static_assert(sizeof(Constants) == 9120);
static_assert(offsetof(Constants, VertexFetch) == 0x270);
static_assert(offsetof(Constants, VertexShaderF) == 0x300);
static_assert(offsetof(Constants, PixelShaderF) == 0x1300);
static_assert(offsetof(Constants, VertexShaderB) == 0x2300);
static_assert(offsetof(Constants, VertexShaderI) == 0x2320);

struct DestinationPacket {
  be_u32 SurfaceInfo;
  be_u32 Color0Info;
  be_u32 DepthInfo;
  be_u32 Color1Info;
  be_u32 Color2Info;
  be_u32 Color3Info;
  be_u32 CoherDestBase[8];
  be_u32 ScreenScissorTL;
  be_u32 ScreenScissorBR;
};
static_assert(sizeof(DestinationPacket) == 64);

struct WindowPacket {
  be_u32 WindowOffset;
  be_u32 WindowScissorTL;
  be_u32 WindowScissorBR;
};
static_assert(sizeof(WindowPacket) == 12);

struct ValuesPacket {
  be_u32 MaxVtxIndx;
  be_u32 MinVtxIndx;
  be_u32 IndxOffset;
  be_u32 MultiPrimIbResetIndx;
  be_u32 ColorMask;
  be_f32 BlendRed;
  be_f32 BlendGreen;
  be_f32 BlendBlue;
  be_f32 BlendAlpha;
  be_u32 Unused[3];
  be_u32 StencilRefMaskBF;
  be_u32 StencilRefMask;
  be_f32 AlphaRef;
  be_f32 VportXScale;
  be_f32 VportXOffset;
  be_f32 VportYScale;
  be_f32 VportYOffset;
  be_f32 VportZScale;
  be_f32 VportZOffset;
};
static_assert(sizeof(ValuesPacket) == 84);

struct ProgramPacket {
  be_u32 ProgramControl;
  be_u32 ContextMisc;
  be_u32 InterpolatorControl;
  be_u32 Wrapping0;
  be_u32 Wrapping1;
};
static_assert(sizeof(ProgramPacket) == 20);

struct ControlPacket {
  be_u32 DepthControl;
  be_u32 BlendControl0;
  be_u32 ColorControl;
  be_u32 HiControl;
  be_u32 ClipControl;
  be_u32 ModeControl;
  be_u32 VteControl;
  be_u32 Unused;
  be_u32 EdramModeControl;
  be_u32 BlendControl1;
  be_u32 BlendControl2;
  be_u32 BlendControl3;
};
static_assert(sizeof(ControlPacket) == 48);

constexpr u32 kDeviceAllocSize = 0x5780;
constexpr u32 kDeviceAlignment = 0x80;

struct Device {
  be_u64 m_Pending[5];
  be_u64 m_Predicated_PendingMask2;
  be_u32 m_pRing;
  be_u32 m_pRingLimit;
  be_u32 m_pRingGuarantee;
  be_u32 m_ReferenceCount;
  be_u32 m_SetRenderStateCall[101];
  be_u32 m_SetSamplerStateCall[20];
  be_u32 m_GetRenderStateCall[101];
  be_u32 m_GetSamplerStateCall[20];
  u8 pad_0408[0x480 - 0x408];
  Constants m_Constants;
  be_f32 m_ClipPlanes[6][4];
  DestinationPacket m_DestinationPacket;
  WindowPacket m_WindowPacket;
  ValuesPacket m_ValuesPacket;
  ProgramPacket m_ProgramPacket;
  ControlPacket m_ControlPacket;
  u8 m_TessellatorPacket[84];
  u8 m_MiscPacket[152];
  u8 m_PointPacket[32];
  u8 m_MaxAnisotropy[26];
  u8 m_ZFilter[26];
  u8 pad_2AA4[0x2B00 - 0x2AA4];
  u8 private_[kDeviceAllocSize - 0x2B00];
};
static_assert(sizeof(Device) == kDeviceAllocSize);
static_assert(offsetof(Device, m_pRing) == 0x30);
static_assert(offsetof(Device, m_ReferenceCount) == 0x3C);
static_assert(offsetof(Device, m_SetRenderStateCall) == 0x40);
static_assert(offsetof(Device, m_SetSamplerStateCall) == 0x1D4);
static_assert(offsetof(Device, m_GetRenderStateCall) == 0x224);
static_assert(offsetof(Device, m_GetSamplerStateCall) == 0x3B8);
static_assert(offsetof(Device, m_Constants) == 0x480);
static_assert(offsetof(Device, m_ClipPlanes) == 0x2820);
static_assert(offsetof(Device, m_DestinationPacket) == 0x2880);
static_assert(offsetof(Device, m_WindowPacket) == 0x28C0);
static_assert(offsetof(Device, m_ValuesPacket) == 0x28CC);
static_assert(offsetof(Device, m_ProgramPacket) == 0x2920);
static_assert(offsetof(Device, m_ControlPacket) == 0x2934);
static_assert(offsetof(Device, m_TessellatorPacket) == 0x2964);
static_assert(offsetof(Device, m_MiscPacket) == 0x29B8);
static_assert(offsetof(Device, m_PointPacket) == 0x2A50);
static_assert(offsetof(Device, m_MaxAnisotropy) == 0x2A70);
static_assert(offsetof(Device, m_ZFilter) == 0x2A8A);

constexpr u32 kDeviceOffsetCreationThreadId = 10888;
constexpr u32 kDeviceOffsetIsTitleProcess = 10892;
constexpr u32 kDeviceOffsetBehaviorFlags = 22280;

constexpr u32 kDeviceOffsetVertexDeclaration = 0x2E24;
constexpr u32 kDeviceOffsetIndexBuffer = 0x308C;
constexpr u32 kDeviceOffsetRenderTargets = 0x3090;
constexpr u32 kDeviceOffsetDepthStencil = 0x30A0;
constexpr u32 kDeviceOffsetStreamSources = 0x30A4;
constexpr u32 kDeviceOffsetStreamStrides = 0x30E8;
constexpr u32 kDeviceOffsetTextures = 0x30F8;
constexpr u32 kDeviceOffsetPixelShader = 0x318C;
constexpr u32 kDeviceOffsetVertexShader = 0x3190;
constexpr u32 kDeviceOffsetViewport = 0x3160;
constexpr u32 kDeviceOffsetTessellationControl = 0x2978;
constexpr u32 kDeviceOffsetMaxTessellationLevel = 0x297C;
constexpr u32 kDeviceOffsetMinTessellationLevel = 0x2980;
constexpr u32 kDeviceOffsetPredication = 0x319C;
constexpr u32 kDeviceOffsetCommandBuffer = 13500;
constexpr u32 kDeviceSnapshotSize = 0x31A0;
static_assert(kDeviceOffsetVertexShader + 4 <= kDeviceSnapshotSize);
static_assert(kDeviceOffsetPredication + 4 <= kDeviceSnapshotSize);
constexpr u32 kDeviceOffsetVerticesRingEnd = 0x3474;
constexpr u32 kDeviceOffsetSwapCount = 0x40A0;
constexpr u32 kDeviceOffsetFenceTag = 0x2A9C;
constexpr u32 kDeviceOffsetSwapFenceTag = 0x2AB0;
constexpr u32 kDeviceOffsetPresentFenceTag = 0x3A4C;
constexpr u32 kDeviceOffsetSwapFlags = 0x2ABD;
constexpr u8 kSwapFlagPending = 0x10;

constexpr u32 kMaxStreams = 16;
constexpr u32 kMaxRenderTargets = 4;

constexpr u32 StreamFetchIndex(u32 stream) {
  return kVertexFetchConstants - 1 - stream;
}

constexpr u32 kIndexBufferCommon32Bit = 0x80000000u;
constexpr u32 IndexBufferEndian(u32 common) {
  return (common >> 29) & 3;
}

struct SurfaceDesc {
  be_u32 SurfaceInfo;
  be_u32 ColorInfo;
  be_u32 HiControl;
  be_u32 Size;
  be_u32 Format;
  be_u32 EdramSize;
};
static_assert(sizeof(SurfaceDesc) == 24);

inline u32 SurfaceWidth(u32 size) {
  return ((size >> 18) & 0x3FFF) + 1;
}
inline u32 SurfaceHeight(u32 size) {
  return ((size >> 3) & 0x7FFF) + 1;
}
inline bool IsDepthFormat(u32 d3d_format) {
  const u32 f = d3d_format & 0x3F;
  return f == 22 || f == 23;
}

}
