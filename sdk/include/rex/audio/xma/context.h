/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

#include <rex/kernel.h>
#include <rex/memory.h>
#include <rex/thread.h>

struct AVCodec;
struct AVCodecParserContext;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace rex::audio {

struct XMA_CONTEXT_DATA {
  uint32_t input_buffer_0_packet_count : 12;
  uint32_t loop_count : 8;
  uint32_t input_buffer_0_valid : 1;
  uint32_t input_buffer_1_valid : 1;
  uint32_t output_buffer_block_count : 5;
  uint32_t output_buffer_write_offset : 5;

  uint32_t input_buffer_1_packet_count : 12;
  uint32_t loop_subframe_end : 2;
  uint32_t unk_dword_1_a : 3;
  uint32_t loop_subframe_skip : 3;
  uint32_t subframe_decode_count : 4;
  uint32_t output_buffer_padding : 3;
  uint32_t sample_rate : 2;
  uint32_t is_stereo : 1;
  uint32_t unk_dword_1_c : 1;
  uint32_t output_buffer_valid : 1;

  uint32_t input_buffer_read_offset : 26;
  uint32_t error_status : 5;
  uint32_t error_set : 1;

  uint32_t loop_start : 26;
  uint32_t parser_error_status : 5;
  uint32_t parser_error_set : 1;

  uint32_t loop_end : 26;
  uint32_t packet_metadata : 5;
  uint32_t current_buffer : 1;

  uint32_t input_buffer_0_ptr;
  uint32_t input_buffer_1_ptr;
  uint32_t output_buffer_ptr;
  uint32_t work_buffer_ptr;

  uint32_t output_buffer_read_offset : 5;
  uint32_t : 25;
  uint32_t stop_when_done : 1;
  uint32_t interrupt_when_done : 1;

  uint32_t unk_dwords_10_15[6];

  static uint32_t LoadWord(const void* ptr, size_t index) {
    auto* words = const_cast<uint32_t*>(static_cast<const uint32_t*>(ptr));
    return rex::byte_swap(std::atomic_ref<uint32_t>(words[index]).load(std::memory_order_acquire));
  }

  explicit XMA_CONTEXT_DATA(const void* ptr) {
    auto* words = reinterpret_cast<uint32_t*>(this);
    for (size_t i = 0; i < sizeof(XMA_CONTEXT_DATA) / 4; ++i) {
      words[i] = LoadWord(ptr, i);
    }
  }

  void Store(void* ptr) {
    static_assert(std::atomic_ref<uint32_t>::is_always_lock_free);
    static_assert(std::atomic_ref<uint32_t>::required_alignment <= alignof(uint32_t));
    auto* dest = static_cast<uint32_t*>(ptr);
    const auto* words = reinterpret_cast<const uint32_t*>(this);
    for (size_t i = 2; i < sizeof(XMA_CONTEXT_DATA) / 4; ++i) {
      std::atomic_ref<uint32_t>(dest[i]).store(rex::byte_swap(words[i]), std::memory_order_relaxed);
    }
    std::atomic_ref<uint32_t>(dest[1]).store(rex::byte_swap(words[1]), std::memory_order_release);
    std::atomic_ref<uint32_t>(dest[0]).store(rex::byte_swap(words[0]), std::memory_order_release);
  }

  bool IsInputBufferValid(uint8_t buffer_index) const {
    return buffer_index == 0 ? input_buffer_0_valid : input_buffer_1_valid;
  }

  bool IsCurrentInputBufferValid() const { return IsInputBufferValid(current_buffer); }

  bool IsAnyInputBufferValid() const { return input_buffer_0_valid || input_buffer_1_valid; }

  uint32_t GetInputBufferAddress(uint8_t buffer_index) const {
    return buffer_index == 0 ? input_buffer_0_ptr : input_buffer_1_ptr;
  }

  uint32_t GetCurrentInputBufferAddress() const { return GetInputBufferAddress(current_buffer); }

  uint32_t GetInputBufferPacketCount(uint8_t buffer_index) const {
    return buffer_index == 0 ? input_buffer_0_packet_count : input_buffer_1_packet_count;
  }

  uint32_t GetCurrentInputBufferPacketCount() const {
    return GetInputBufferPacketCount(current_buffer);
  }

  bool IsConsumeOnlyContext() const {
    return (input_buffer_0_packet_count | input_buffer_1_packet_count) == 0;
  }
};
static_assert_size(XMA_CONTEXT_DATA, 64);

inline void SetContextLoopFields(void* context_be, uint32_t loop_start, uint32_t loop_end, uint32_t loop_count,
                                 uint32_t subframe_end, uint32_t subframe_skip) {
  constexpr int kWords = sizeof(XMA_CONTEXT_DATA) / 4;
  auto bits = [](auto fill) {
    uint8_t zero[sizeof(XMA_CONTEXT_DATA)] = {};
    XMA_CONTEXT_DATA data(zero);
    fill(data);
    return std::bit_cast<std::array<uint32_t, kWords>>(data);
  };
  static const auto mask = bits([](XMA_CONTEXT_DATA& d) {
    d.loop_count = 0xFF;
    d.loop_subframe_end = 0x3;
    d.loop_subframe_skip = 0x7;
    d.loop_start = 0x3FFFFFF;
    d.loop_end = 0x3FFFFFF;
  });
  const auto wanted = bits([&](XMA_CONTEXT_DATA& d) {
    d.loop_start = loop_start;
    d.loop_end = loop_end;
    d.loop_count = loop_count;
    d.loop_subframe_end = subframe_end;
    d.loop_subframe_skip = subframe_skip;
  });
  auto* words = static_cast<uint32_t*>(context_be);
  for (int i = 0; i < kWords; ++i) {
    if (!mask[i])
      continue;
    std::atomic_ref<uint32_t> word(words[i]);
    uint32_t old_be = word.load(std::memory_order_relaxed);
    uint32_t new_be;
    do {
      new_be = rex::byte_swap((rex::byte_swap(old_be) & ~mask[i]) | (wanted[i] & mask[i]));
    } while (!word.compare_exchange_weak(old_be, new_be, std::memory_order_acq_rel));
  }
}

inline void UpdateContextWord(void* context_be, size_t index, uint32_t mask, uint32_t value) {
  if (!mask || index >= sizeof(XMA_CONTEXT_DATA) / 4)
    return;
  std::atomic_ref<uint32_t> word(static_cast<uint32_t*>(context_be)[index]);
  uint32_t old_be = word.load(std::memory_order_relaxed);
  uint32_t new_be;
  do {
    new_be = rex::byte_swap((rex::byte_swap(old_be) & ~mask) | (value & mask));
  } while (!word.compare_exchange_weak(old_be, new_be, std::memory_order_release, std::memory_order_relaxed));
}

inline void PublishDecodeProgress(void* context_be, const XMA_CONTEXT_DATA& before, const XMA_CONTEXT_DATA& after) {
  uint32_t mask = 0;
  if (before.input_buffer_read_offset != after.input_buffer_read_offset)
    mask |= 0x03FFFFFFu;
  if (before.error_status != after.error_status)
    mask |= 0x1Fu << 26;
  UpdateContextWord(context_be, 2, mask, after.input_buffer_read_offset | (uint32_t(after.error_status) << 26));
  if (before.current_buffer != after.current_buffer)
    UpdateContextWord(context_be, 4, 1u << 31, uint32_t(after.current_buffer) << 31);
  if (before.output_buffer_valid && !after.output_buffer_valid)
    UpdateContextWord(context_be, 1, 1u << 31, 0);
  mask = 0;
  if (before.input_buffer_0_valid && !after.input_buffer_0_valid)
    mask |= 1u << 20;
  if (before.input_buffer_1_valid && !after.input_buffer_1_valid)
    mask |= 1u << 21;
  if (before.loop_count != after.loop_count)
    mask |= 0xFFu << 12;
  if (before.output_buffer_write_offset != after.output_buffer_write_offset)
    mask |= 0x1Fu << 27;
  UpdateContextWord(context_be, 0, mask,
                    (uint32_t(after.loop_count) << 12) | (uint32_t(after.output_buffer_write_offset) << 27));
}

bool ContextWordUpdates();

#pragma pack(push, 1)
struct Xma2ExtraData {
  uint8_t raw[34];
};
static_assert_size(Xma2ExtraData, 34);
#pragma pack(pop)

struct kPacketInfo {
  uint8_t frame_count_ = 0;
  uint8_t current_frame_ = 0;
  uint32_t current_frame_size_ = 0;

  bool isLastFrameInPacket() const {
    return frame_count_ == 0 || current_frame_ == frame_count_ - 1;
  }
};

static constexpr int kIdToSampleRate[4] = {24000, 32000, 44100, 48000};

uint32_t XmaEnabledWord(uint32_t word);

size_t LimitXmaFrameCache(uint32_t percent);
size_t XmaFrameCacheBytes();

class XmaContext {
 public:
  static const uint32_t kBytesPerPacket = 2048;
  static const uint32_t kBitsPerPacket = kBytesPerPacket * 8;
  static const uint32_t kBitsPerPacketHeader = 32;
  static const uint32_t kBitsPerFrameHeader = 15;
  static const uint32_t kBytesPerPacketHeader = 4;
  static const uint32_t kBytesPerPacketData = kBytesPerPacket - kBytesPerPacketHeader;

  static const uint32_t kBytesPerSample = 2;
  static const uint32_t kSamplesPerFrame = 512;
  static const uint32_t kSamplesPerSubframe = 128;
  static const uint32_t kBytesPerFrameChannel = kSamplesPerFrame * kBytesPerSample;
  static const uint32_t kBytesPerSubframeChannel = kSamplesPerSubframe * kBytesPerSample;

  static const uint32_t kOutputBytesPerBlock = 256;
  static const uint32_t kOutputMaxSizeBytes = 31 * kOutputBytesPerBlock;
  static const uint32_t kMaxFrameSizeinBits = 0x4000 - kBitsPerPacketHeader;

  explicit XmaContext();
  ~XmaContext();

  int Setup(uint32_t id, memory::Memory* memory, uint32_t guest_ptr);
  bool Work();

  void Enable();
  bool Block(bool poll);
  void Clear();
  void Disable();
  void Release();

  memory::Memory* memory() const { return memory_; }

  uint32_t id() { return id_; }
  uint32_t guest_ptr() { return guest_ptr_; }
  bool is_allocated() { return is_allocated_.load(std::memory_order_acquire); }
  bool is_enabled() { return is_enabled_.load(std::memory_order_acquire); }

  void set_is_allocated(bool is_allocated) {
    is_allocated_.store(is_allocated, std::memory_order_release);
  }
  void set_is_enabled(bool is_enabled);
  void SetEnabledBit();
  void ClearEnabledBit();

  void SignalWorkDone() {
    if (work_completion_event_) {
      work_completion_event_->Set();
    }
  }
  void WaitForWorkDone() {
    if (work_completion_event_) {
      rex::thread::Wait(work_completion_event_.get(), false);
    }
  }

 private:
  static void SwapInputBuffer(XMA_CONTEXT_DATA* data);
  static int GetSampleRate(int id);
  static int16_t GetPacketNumber(size_t size, size_t bit_offset);
  static uint32_t GetCurrentInputBufferSize(XMA_CONTEXT_DATA* data);

  kPacketInfo GetPacketInfo(uint8_t* packet, uint32_t frame_offset);
  uint32_t GetAmountOfBitsToRead(uint32_t remaining_stream_bits, uint32_t frame_size);
  const uint8_t* GetNextPacket(XMA_CONTEXT_DATA* data, uint32_t next_packet_index,
                               uint32_t current_input_packet_count);
  uint32_t GetNextPacketReadOffset(uint8_t* buffer, uint32_t next_packet_index,
                                   uint32_t current_input_packet_count);
  uint8_t* GetCurrentInputBuffer(XMA_CONTEXT_DATA* data);
  void AdvanceInputPacket(XMA_CONTEXT_DATA* data, uint32_t next_packet_index);

  void Decode(XMA_CONTEXT_DATA* data);
  uint32_t Consume(memory::RingBuffer* output_rb, const XMA_CONTEXT_DATA* data);
  void UpdateLoopStatus(XMA_CONTEXT_DATA* data);
  void ClearLocked(XMA_CONTEXT_DATA* data);
  void ResetDecoderState();

  memory::RingBuffer PrepareOutputRingBuffer(XMA_CONTEXT_DATA* data);
  int PrepareDecoder(int sample_rate, bool is_two_channel);
  void PreparePacket(uint32_t frame_size, uint32_t frame_padding);
  bool DecodePacket(AVCodecContext* av_context, const AVPacket* av_packet, AVFrame*& av_frame);

  void StoreContextMerged(const XMA_CONTEXT_DATA& data, const XMA_CONTEXT_DATA& initial_data,
                          uint8_t* context_ptr);

  static void ConvertFrame(const uint8_t** samples, bool is_two_channel, uint8_t* output_buffer);

  memory::Memory* memory_ = nullptr;
  std::unique_ptr<rex::thread::Event> work_completion_event_;

  uint32_t id_ = 0;
  uint32_t guest_ptr_ = 0;
  std::mutex lock_;
  void NoteProduction(bool produced, uint8_t reason, const XMA_CONTEXT_DATA& data);
  std::chrono::steady_clock::time_point silence_from_{};
  bool in_silence_ = false;
  uint32_t passed_silence_ = 0;
  uint8_t silence_reason_ = 0;
  std::atomic<bool> is_allocated_ = false;
  std::atomic<bool> is_enabled_ = false;

  AVPacket* av_packet_ = nullptr;
  AVCodec* av_codec_ = nullptr;
  AVCodecContext* av_context_ = nullptr;
  AVFrame* av_frame_ = nullptr;

  std::array<uint8_t, kBytesPerPacketData * 2> input_buffer_;
  static constexpr size_t kXmaPacketMaxBytes = 1 + 4097;
  static constexpr size_t kXmaPacketPadding = 64;
  std::array<uint8_t, kXmaPacketMaxBytes + kXmaPacketPadding> xma_frame_;
  std::array<uint8_t, kBytesPerFrameChannel * 2> raw_frame_;

  int32_t remaining_subframe_blocks_in_output_buffer_ = 0;
  uint8_t current_frame_remaining_subframes_ = 0;

  uint8_t loop_frame_output_limit_ = 0;
  bool loop_start_skip_pending_ = false;

  bool LoopWholeBuffer(XMA_CONTEXT_DATA* data, uint32_t next_packet_index, uint32_t current_input_packet_count);

  uint32_t trace_lines_ = 0;
  uint32_t trace_last_offset_ = UINT32_MAX;
  uint32_t trace_same_offset_ = 0;
  uint8_t trace_stored_inputs_ = 0;
  bool trace_stored_output_ = false;
  bool trace_stored_known_ = false;
  bool TraceOn();
  void NoteStored(const uint8_t* context_ptr);

  enum class CachePrev : uint8_t { kUnknown, kFresh, kKnown };
  CachePrev cache_prev_ = CachePrev::kUnknown;
  bool cache_behind_ = false;
  uint32_t cache_prev_size_ = 0;
  uint64_t cache_prev_hash_ = 0;
  std::array<uint8_t, kXmaPacketMaxBytes + kXmaPacketPadding> cache_prev_packet_;
  void CacheKeepPrev(const uint8_t* data, uint32_t size, uint64_t hash);
  int codec_rate_ = 0;
  int codec_channels_ = 0;
  bool codec_stale_ = false;
  bool codec_open_failed_ = false;
  bool OpenCodec();
  bool DecodeFrame(int prepared, int sample_rate, bool stereo);
  AVCodecContext* chain_context_ = nullptr;
  AVFrame* chain_frame_ = nullptr;
  std::array<uint8_t, kBytesPerFrameChannel * 2> chain_raw_;

  struct XmoState;
  XmoState* xmo_ = nullptr;
  int DecodeXmoFrame(const uint8_t* packet, uint32_t frame_offset, bool stereo);

};

}
