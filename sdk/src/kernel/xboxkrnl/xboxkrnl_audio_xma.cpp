/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <array>
#include <atomic>
#include <bit>
#include <cstring>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/xma/decoder.h>
#include <rex/kernel/xboxkrnl/private.h>
#include <chrono>

#include <rex/memory/utils.h>
#include <rex/thread.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xboxkrnl {
using namespace rex::system;

using rex::audio::XMA_CONTEXT_DATA;

u32 XMACreateContext_entry(mapped_u32 context_out_ptr) {
  REXKRNL_NOISY_DEBUG("XMACreateContext called!");
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
          ->xma_decoder();
  uint32_t context_ptr = xma_decoder->AllocateContext();
  *context_out_ptr = context_ptr;
  if (!context_ptr) {
    return X_STATUS_NO_MEMORY;
  }
  return X_STATUS_SUCCESS;
}

u32 XMAReleaseContext_entry(mapped_void context_ptr) {
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
          ->xma_decoder();
  xma_decoder->ReleaseContext(context_ptr.guest_address());
  return 0;
}

void StoreXmaContextIndexedRegister(system::KernelState* kernel_state, uint32_t base_reg,
                                    uint32_t context_ptr) {
  uint32_t context_physical_address = REX_KERNEL_MEMORY()->GetPhysicalAddress(context_ptr);
  assert_true(context_physical_address != UINT32_MAX);
  auto xma_decoder =
      static_cast<audio::AudioSystem*>(kernel_state->emulator()->audio_system())->xma_decoder();
  uint32_t hw_index =
      (context_physical_address - xma_decoder->context_array_ptr()) / sizeof(XMA_CONTEXT_DATA);
  uint32_t reg_num = base_reg + (hw_index >> 5) * 4;
  uint32_t reg_value = 1 << (hw_index & 0x1F);
  xma_decoder->WriteRegister(reg_num, rex::byte_swap(reg_value));
}

struct XMA_LOOP_DATA {
  rex::be<uint32_t> loop_start;
  rex::be<uint32_t> loop_end;
  uint8_t loop_count;
  uint8_t loop_subframe_end;
  uint8_t loop_subframe_skip;
};
static_assert_size(XMA_LOOP_DATA, 12);

struct XMA_CONTEXT_INIT {
  rex::be<uint32_t> input_buffer_0_ptr;
  rex::be<uint32_t> input_buffer_0_packet_count;
  rex::be<uint32_t> input_buffer_1_ptr;
  rex::be<uint32_t> input_buffer_1_packet_count;
  rex::be<uint32_t> input_buffer_read_offset;
  rex::be<uint32_t> output_buffer_ptr;
  rex::be<uint32_t> output_buffer_block_count;
  rex::be<uint32_t> work_buffer;
  rex::be<uint32_t> subframe_decode_count;
  rex::be<uint32_t> channel_count;
  rex::be<uint32_t> sample_rate;
  XMA_LOOP_DATA loop_data;
};
static_assert_size(XMA_CONTEXT_INIT, 56);

REXCVAR_DEFINE_BOOL(xma_init_keeps_read_offset, true, "Audio",
                    "XMAInitializeContext clears the decoder's context first, then stores the caller's values, so the "
                    "input read offset the game asks for stays (upstream ReXGlue v0.15.0). false: the clear last, which "
                    "put the read offset back to the first frame, as before. Read at the first call")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

u32 XMAInitializeContext_entry(mapped_void context_ptr, ppc_ptr_t<XMA_CONTEXT_INIT> context_init) {
  uint32_t input_buffer_0_guest_ptr = context_init->input_buffer_0_ptr;
  uint32_t input_buffer_0_physical_address = 0;
  if (input_buffer_0_guest_ptr) {
    input_buffer_0_physical_address =
        REX_KERNEL_MEMORY()->GetPhysicalAddress(input_buffer_0_guest_ptr);
    assert_true(input_buffer_0_physical_address != UINT32_MAX);
    if (input_buffer_0_physical_address == UINT32_MAX) {
      REXKRNL_ERROR("XMAInitializeContext: Invalid input buffer 0 virtual address {:08X}",
                    input_buffer_0_guest_ptr);
      return X_E_FALSE;
    }
  }
  uint32_t input_buffer_1_guest_ptr = context_init->input_buffer_1_ptr;
  uint32_t input_buffer_1_physical_address = 0;
  if (input_buffer_1_guest_ptr) {
    input_buffer_1_physical_address =
        REX_KERNEL_MEMORY()->GetPhysicalAddress(input_buffer_1_guest_ptr);
    assert_true(input_buffer_1_physical_address != UINT32_MAX);
    if (input_buffer_1_physical_address == UINT32_MAX) {
      REXKRNL_ERROR("XMAInitializeContext: Invalid input buffer 1 virtual address {:08X}",
                    input_buffer_1_guest_ptr);
      return X_E_FALSE;
    }
  }
  uint32_t output_buffer_guest_ptr = context_init->output_buffer_ptr;
  assert_not_zero(output_buffer_guest_ptr);
  uint32_t output_buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(output_buffer_guest_ptr);
  assert_true(output_buffer_physical_address != UINT32_MAX);
  if (output_buffer_physical_address == UINT32_MAX) {
    REXKRNL_ERROR("XMAInitializeContext: Invalid output buffer virtual address {:08X}",
                  output_buffer_guest_ptr);
    return X_E_FALSE;
  }

  static const bool clear_first = REXCVAR_GET(xma_init_keeps_read_offset);
  if (clear_first)
    StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1A80, context_ptr.guest_address());

  std::memset(context_ptr, 0, sizeof(XMA_CONTEXT_DATA));

  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_0_ptr = input_buffer_0_physical_address;
  context.input_buffer_0_packet_count = context_init->input_buffer_0_packet_count;
  context.input_buffer_1_ptr = input_buffer_1_physical_address;
  context.input_buffer_1_packet_count = context_init->input_buffer_1_packet_count;
  context.input_buffer_read_offset = context_init->input_buffer_read_offset;
  context.output_buffer_ptr = output_buffer_physical_address;
  context.output_buffer_block_count = context_init->output_buffer_block_count;

  context.subframe_decode_count = context_init->subframe_decode_count;
  context.is_stereo = context_init->channel_count >= 1;
  context.sample_rate = context_init->sample_rate;

  context.loop_start = context_init->loop_data.loop_start;
  context.loop_end = context_init->loop_data.loop_end;
  context.loop_count = context_init->loop_data.loop_count;
  context.loop_subframe_end = context_init->loop_data.loop_subframe_end;
  context.loop_subframe_skip = context_init->loop_data.loop_subframe_skip;

  context.Store(context_ptr);

  if (!clear_first)
    StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1A80, context_ptr.guest_address());

  return 0;
}

REXCVAR_DEFINE_BOOL(xma_set_loop_data_exact, true, "Audio",
                    "XMASetLoopData reads the caller's 12-byte loop data (start, end, count, subframes) and writes only "
                    "the context's loop fields (port 463, from rr6-nx). false: the loop data read as a whole context, as "
                    "before (the fields from the wrong bytes). Read at the first call")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

u32 XMASetLoopData_entry(mapped_void context_ptr, ppc_ptr_t<XMA_LOOP_DATA> loop_data) {
  if (!context_ptr || !loop_data)
    return 0;
  static const bool exact = REXCVAR_GET(xma_set_loop_data_exact);
  if (!exact) {
    const auto *as_context = reinterpret_cast<const XMA_CONTEXT_DATA *>(loop_data.host_address());
    XMA_CONTEXT_DATA context(context_ptr);
    context.loop_start = as_context->loop_start;
    context.loop_end = as_context->loop_end;
    context.loop_count = as_context->loop_count;
    context.loop_subframe_end = as_context->loop_subframe_end;
    context.loop_subframe_skip = as_context->loop_subframe_skip;
    context.Store(context_ptr);
    return 0;
  }
  rex::audio::SetContextLoopFields(context_ptr.host_address(), uint32_t(loop_data->loop_start),
                                    uint32_t(loop_data->loop_end), loop_data->loop_count,
                                    loop_data->loop_subframe_end, loop_data->loop_subframe_skip);
  return 0;
}

u32 XMAGetInputBufferReadOffset_entry(mapped_void context_ptr) {
  return XMA_CONTEXT_DATA::LoadWord(context_ptr, 2) & 0x03FFFFFF;
}

u32 XMASetInputBufferReadOffset_entry(mapped_void context_ptr, u32 value) {
  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 2, 0x03FFFFFFu, value);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_read_offset = value;
  context.Store(context_ptr);

  return 0;
}

u32 XMASetInputBuffer0_entry(mapped_void context_ptr, mapped_void buffer, u32 packet_count) {
  uint32_t buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(buffer.guest_address());
  assert_true(buffer_physical_address != UINT32_MAX);
  if (buffer_physical_address == UINT32_MAX) {
    REXKRNL_ERROR("XMASetInputBuffer0: Invalid buffer virtual address {:08X}",
                  buffer.guest_address());
    return X_E_FALSE;
  }

  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 5, ~0u, buffer_physical_address);
    rex::audio::UpdateContextWord(context_ptr.host_address(), 0, 0xFFFu, packet_count);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_0_ptr = buffer_physical_address;
  context.input_buffer_0_packet_count = packet_count;

  context.Store(context_ptr);

  return 0;
}

u32 XMAIsInputBuffer0Valid_entry(mapped_void context_ptr) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 0) >> 20) & 1;
}

u32 XMASetInputBuffer0Valid_entry(mapped_void context_ptr) {
  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 0, 1u << 20, 1u << 20);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_0_valid = 1;
  context.Store(context_ptr);

  return 0;
}

u32 XMASetInputBuffer1_entry(mapped_void context_ptr, mapped_void buffer, u32 packet_count) {
  uint32_t buffer_physical_address =
      REX_KERNEL_MEMORY()->GetPhysicalAddress(buffer.guest_address());
  assert_true(buffer_physical_address != UINT32_MAX);
  if (buffer_physical_address == UINT32_MAX) {
    REXKRNL_ERROR("XMASetInputBuffer1: Invalid buffer virtual address {:08X}",
                  buffer.guest_address());
    return X_E_FALSE;
  }

  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 6, ~0u, buffer_physical_address);
    rex::audio::UpdateContextWord(context_ptr.host_address(), 1, 0xFFFu, packet_count);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);

  context.input_buffer_1_ptr = buffer_physical_address;
  context.input_buffer_1_packet_count = packet_count;

  context.Store(context_ptr);

  return 0;
}

u32 XMAIsInputBuffer1Valid_entry(mapped_void context_ptr) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 0) >> 21) & 1;
}

u32 XMASetInputBuffer1Valid_entry(mapped_void context_ptr) {
  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 0, 1u << 21, 1u << 21);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  context.input_buffer_1_valid = 1;
  context.Store(context_ptr);

  return 0;
}

u32 XMAIsOutputBufferValid_entry(mapped_void context_ptr) {
  return XMA_CONTEXT_DATA::LoadWord(context_ptr, 1) >> 31;
}

u32 XMASetOutputBufferValid_entry(mapped_void context_ptr) {
  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 1, 1u << 31, 1u << 31);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  context.output_buffer_valid = 1;
  context.Store(context_ptr);

  return 0;
}

namespace {

constexpr size_t kXmaReadOffsetWord = 9;
constexpr unsigned kXmaReadOffsetShift = 0;

constexpr size_t kXmaWriteOffsetWord = 0;
constexpr unsigned kXmaWriteOffsetShift = 27;

constexpr u32 kXmaOffsetMask = 0x1F;

constexpr u32 XmaProbeWord(unsigned shift) { return kXmaOffsetMask << shift; }

inline u32 XmaContextField(const void* context_ptr, size_t word, unsigned shift) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, word) >> shift) & kXmaOffsetMask;
}

#if 0
constexpr unsigned kLapsInEmpty = 32;
constexpr auto kSleep = std::chrono::microseconds(50);

struct PollState {
  const void* context = nullptr;
  u32 last_read = ~0u;
  u32 last_write = ~0u;
  unsigned laps = 0;
};
PollState g_poll;

void BrakePoll(const void* context_ptr, u32 value, bool is_read) {
  PollState& e = g_poll;
  u32& last = is_read ? e.last_read : e.last_write;

  if (context_ptr != e.context) {
    e.context = context_ptr;
    e.last_read = ~0u;
    e.last_write = ~0u;
    e.laps = 0;
    last = value;
    return;
  }
  if (value != last) {
    last = value;
    e.laps = 0;
    return;
  }
  if (++e.laps >= kLapsInEmpty) {
    rex::thread::Sleep(kSleep);
  }
}
#else
inline void BrakePoll(const void*, u32, bool) {}
#endif

}

u32 XMAGetOutputBufferReadOffset_entry(mapped_void context_ptr) {
  const u32 value = XmaContextField(context_ptr, kXmaReadOffsetWord, kXmaReadOffsetShift);
  BrakePoll(context_ptr, value, true);
  return value;
}

u32 XMASetOutputBufferReadOffset_entry(mapped_void context_ptr, u32 value) {
  if (rex::audio::ContextWordUpdates()) {
    rex::audio::UpdateContextWord(context_ptr.host_address(), 9, 0x1Fu, value);
    return 0;
  }
  XMA_CONTEXT_DATA context(context_ptr);
  context.output_buffer_read_offset = value;
  context.Store(context_ptr);

  return 0;
}

u32 XMAGetOutputBufferWriteOffset_entry(mapped_void context_ptr) {
  const u32 value = XmaContextField(context_ptr, kXmaWriteOffsetWord, kXmaWriteOffsetShift);
  BrakePoll(context_ptr, value, false);
  return value;
}

namespace {

struct XmaOffsetCheck {
  XmaOffsetCheck() {
    uint32_t raw[sizeof(XMA_CONTEXT_DATA) / 4] = {};
    XMA_CONTEXT_DATA c(raw);
    c.output_buffer_read_offset = kXmaOffsetMask;
    c.Store(raw);
    assert_true(XmaContextField(raw, kXmaReadOffsetWord, kXmaReadOffsetShift) ==
                kXmaOffsetMask);

    std::memset(raw, 0, sizeof(raw));
    XMA_CONTEXT_DATA w(raw);
    w.output_buffer_write_offset = kXmaOffsetMask;
    w.Store(raw);
    assert_true(XmaContextField(raw, kXmaWriteOffsetWord, kXmaWriteOffsetShift) ==
                kXmaOffsetMask);
  }
};

const XmaOffsetCheck g_xma_offset_check;

}

u32 XMAGetPacketMetadata_entry(mapped_void context_ptr) {
  return (XMA_CONTEXT_DATA::LoadWord(context_ptr, 4) >> 26) & 0x1F;
}

u32 XMAEnableContext_entry(mapped_void context_ptr) {
  StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1940, context_ptr.guest_address());
  return 0;
}

u32 XMADisableContext_entry(mapped_void context_ptr, u32 wait) {
  X_HRESULT result = X_E_SUCCESS;
  StoreXmaContextIndexedRegister(REX_KERNEL_STATE(), 0x1A40, context_ptr.guest_address());
  if (!static_cast<audio::AudioSystem*>(REX_KERNEL_STATE()->emulator()->audio_system())
           ->xma_decoder()
           ->BlockOnContext(context_ptr.guest_address(), !wait)) {
    result = X_E_FALSE;
  }
  return result;
}

u32 XMABlockWhileInUse_entry(mapped_void context_ptr) {
  do {
    XMA_CONTEXT_DATA context(context_ptr);
    if (!context.input_buffer_0_valid && !context.input_buffer_1_valid) {
      break;
    }
    if (!context.work_buffer_ptr) {
      break;
    }
    rex::thread::Sleep(std::chrono::milliseconds(1));
  } while (true);
  return 0;
}

}

REX_EXPORT(__imp__XMACreateContext, rex::kernel::xboxkrnl::XMACreateContext_entry)
REX_EXPORT(__imp__XMAReleaseContext, rex::kernel::xboxkrnl::XMAReleaseContext_entry)
REX_EXPORT(__imp__XMAInitializeContext, rex::kernel::xboxkrnl::XMAInitializeContext_entry)
REX_EXPORT(__imp__XMASetLoopData, rex::kernel::xboxkrnl::XMASetLoopData_entry)
REX_EXPORT(__imp__XMAGetInputBufferReadOffset,
           rex::kernel::xboxkrnl::XMAGetInputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetInputBufferReadOffset,
           rex::kernel::xboxkrnl::XMASetInputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetInputBuffer0, rex::kernel::xboxkrnl::XMASetInputBuffer0_entry)
REX_EXPORT(__imp__XMAIsInputBuffer0Valid, rex::kernel::xboxkrnl::XMAIsInputBuffer0Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer0Valid, rex::kernel::xboxkrnl::XMASetInputBuffer0Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer1, rex::kernel::xboxkrnl::XMASetInputBuffer1_entry)
REX_EXPORT(__imp__XMAIsInputBuffer1Valid, rex::kernel::xboxkrnl::XMAIsInputBuffer1Valid_entry)
REX_EXPORT(__imp__XMASetInputBuffer1Valid, rex::kernel::xboxkrnl::XMASetInputBuffer1Valid_entry)
REX_EXPORT(__imp__XMAIsOutputBufferValid, rex::kernel::xboxkrnl::XMAIsOutputBufferValid_entry)
REX_EXPORT(__imp__XMASetOutputBufferValid, rex::kernel::xboxkrnl::XMASetOutputBufferValid_entry)
REX_EXPORT(__imp__XMAGetOutputBufferReadOffset,
           rex::kernel::xboxkrnl::XMAGetOutputBufferReadOffset_entry)
REX_EXPORT(__imp__XMASetOutputBufferReadOffset,
           rex::kernel::xboxkrnl::XMASetOutputBufferReadOffset_entry)
REX_EXPORT(__imp__XMAGetOutputBufferWriteOffset,
           rex::kernel::xboxkrnl::XMAGetOutputBufferWriteOffset_entry)
REX_EXPORT(__imp__XMAGetPacketMetadata, rex::kernel::xboxkrnl::XMAGetPacketMetadata_entry)
REX_EXPORT(__imp__XMAEnableContext, rex::kernel::xboxkrnl::XMAEnableContext_entry)
REX_EXPORT(__imp__XMADisableContext, rex::kernel::xboxkrnl::XMADisableContext_entry)
REX_EXPORT(__imp__XMABlockWhileInUse, rex::kernel::xboxkrnl::XMABlockWhileInUse_entry)
