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

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <system_error>
#include <thread>
#include <vector>

#include <rex/audio/xma/context.h>
#include <rex/audio/xma/decoder.h>
#include <rex/audio/xma/helpers.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/memory/ring_buffer.h>
#include <rex/platform.h>
#include <rex/stream.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <cmath>

#include <rex/filesystem/xmo.h>

#include "xmo_opus.h"

#if defined(__aarch64__) && !REX_ARCH_AMD64
#include <arm_neon.h>
#include <arm_acle.h>
#endif

extern "C" {
#if REX_COMPILER_MSVC
#pragma warning(push)
#pragma warning(disable : 4101 4244 5033)
#endif
#include "libavcodec/avcodec.h"
#include "libavutil/error.h"
#if REX_COMPILER_MSVC
#pragma warning(pop)
#endif
}

REXCVAR_DEFINE_INT32(audio_dump_xma_s, 0, "Audio",
                     "Diagnostic: seconds of each XMA context that are saved to "
                     "xma_<context>_frames/output_<hz>.wav next to the executable; 0 = none");
REXCVAR_DEFINE_INT32(audio_dump_xma_from_s, 0, "Audio",
                     "Diagnostic: seconds after the first XMA audio before starting to dump");
REXCVAR_DEFINE_INT32(audio_dump_xma_contexts, 12, "Audio",
                     "Diagnostic: maximum number of XMA contexts that are dumped");
REXCVAR_DEFINE_INT32(audio_dump_xma_mb, 32, "Audio",
                     "Diagnostic: maximum MB of accumulated XMA audio not yet written");
REXCVAR_DEFINE_INT32(audio_dump_xma_min_s, 2, "Audio",
                     "Diagnostic: minimum seconds of an XMA sound that are saved when it ends");
REXCVAR_DEFINE_BOOL(banjo_xma_frame_cache, true, "Banjo/Audio",
                    "XMA: a frame met before right after the same previous frame (or as the first after the codec "
                    "opened), in the same format, takes the samples decoded then instead of FFmpeg's decode (exact: "
                    "a frame's samples depend on those alone)");
REXCVAR_DEFINE_BOOL(banjo_xma_frame_cache_verify, false, "Banjo/Debug",
                    "XMA frame cache: decode every frame anyway and compare the cached samples with FFmpeg's; the log "
                    "counts the answers and the differences every 10 s");
REXCVAR_DEFINE_BOOL(banjo_xma_codec_lazy_open, true, "Banjo/Audio",
                    "XMA, with the frame cache on: a new sound's codec is opened before its first decode, not at its "
                    "first frame (a sound the cache answers whole never opens one; exact: the codec is opened fresh "
                    "before it decodes anything of the sound)");
REXCVAR_DEFINE_BOOL(banjo_xma_frame_cache_chain_verify, false, "Banjo/Debug",
                    "Diagnostic (M-01): a second FFmpeg codec per context decodes every frame, the ones the frame cache "
                    "answered too (the full chain, as before 2026-11-13), and every frame the context's own codec decodes "
                    "after its one-frame catch-up, and (blur-nx 2026-11-13, cache v2) every frame the cache answers, is "
                    "compared with it, byte for byte (the 10 s line's 'chain verify')");
REXCVAR_DEFINE_INT32(audio_xma_loop_trace, 0, "Audio",
                     "Diagnostic: log the loop fields of a context each time it jumps back to its loop start "
                     "or decodes the same frame several times in a row (at most this many lines a context; "
                     "0 = off). Also: a sound's input ending, the game re-submitting input or re-validating the "
                     "output, a drained output marked done, a clear");
REXCVAR_DEFINE_BOOL(audio_xma_whole_buffer_loop, false, "Audio",
                    "XMA: a context with a loop count and no loop end (loop end below bit 32) goes back to its first "
                    "frame past the buffer's last one (rc5: Beautiful Katamari's one-shot effects then loop forever). "
                    "false = it plays to the end of its input, as Xenia's decoder does (no frame starts at such an "
                    "end) and as the game expects");
REXCVAR_DEFINE_BOOL(audio_xma_output_done_when_drained, false, "Audio",
                    "XMA: a pass that finds no input left, nothing pending and the output ring empty (the game took "
                    "every sample) clears output_buffer_valid, as Xenia clears it whenever the ring is empty after a "
                    "pass: the sound is done. false = only a pass that wrote PCM and filled the ring clears it "
                    "(banjo-nx's rule)");
REXCVAR_DEFINE_BOOL(xma_context_word_updates, true, "Audio",
                    "XMA: the game's calls and the decoder change only their own fields of a sound's context, each word "
                    "at once. false: all 64 bytes read, changed and written back, as before (a change the other side "
                    "made in between undone: a played buffer offered again, a read offset lost)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(xma_loop_count_guest_kept, true, "Audio",
                    "XMA: a decode stores its loop count back only when it changed it, so the game's own change made "
                    "during the decode (a loop's exit) stays (f3-nx). false: the decode's snapshot always stored back "
                    "(the game's change undone)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(xma_offset_past_end_swaps, true, "Audio",
                    "XMA: a read offset at or past the end of the input buffer ends that buffer and goes on in the other "
                    "one (upstream ReXGlue v0.15.0). false: the context stops with an error, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_xma_frame_cache_hash_only, false, "Banjo/Audio",
                    "XMA frame cache: match nodes on the 64-bit key, format and sizes without comparing the packets' "
                    "bytes (near-exact #12; a key collision would answer another frame's samples)");

REXCVAR_DEFINE_INT32(banjo_xma_frame_cache_mb, 24, "Banjo/Audio",
                     "XMA frame cache: memory for the decoded frames (about 2 KB each); full, the frames least "
                     "answered make room (a clock). A game with many short repeated sounds may want more (Blur's "
                     "first cache: 256, 26 -> 65 % of the frames answered)")
    .range(1, 512);

REXCVAR_DEFINE_BOOL(renut_xmo_pcm_store, true, "Renut",
                    "XMO sounds' Opus decoded once a sound, from its start, and kept: a context playing a sound from "
                    "its start reads the kept samples (the same as its own decoder made). Off: every context decodes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_xmo_pcm_store_mb, 48, "Renut",
                     "renut_xmo_pcm_store: the most the kept samples take (MB); a sound that does not fit decodes as "
                     "before")
    .range(1, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_xmo_pcm_store_verify, false, "Renut",
                    "renut_xmo_pcm_store: the context's own decoder decodes as well, and each packet's samples are "
                    "compared with the kept ones (a 10 s line counts the packets that differ)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

struct XmaDump {
  uint32_t frequency = 0;
  uint32_t channels = 0;
  std::vector<int16_t> samples;
  bool written = false;
  uint32_t sequence = 0;
};

std::mutex dump_xma_mutex;
std::map<std::pair<uint32_t, int>, XmaDump> dumped_xma;
uint32_t dumped_files_xma = 0;
uint32_t dumped_sequence_xma = 0;
uint32_t recorded_xma = 0;
size_t accumulated_samples_xma = 0;
std::set<uint32_t> dumped_contexts_xma;
bool dump_xma_with_clock = false;
std::chrono::steady_clock::time_point dump_xma_start;

void WriteDumpXmaInThread(uint32_t context, int type, const XmaDump& v) {
  const std::string number = std::to_string(context);
  const auto path = rex::filesystem::GetExecutableFolder() /
                    ("xma_" + std::string(number.size() < 3 ? 3 - number.size() : 0, '0') + number + "_" +
                     std::to_string(v.sequence) + (type ? "_output_" : "_frames_") +
                     std::to_string(v.frequency) + ".wav");
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    return;
  }
  const uint32_t bytes = uint32_t(v.samples.size() * 2);
  const auto u32 = [&](uint32_t x) { file.write(reinterpret_cast<const char*>(&x), 4); };
  const auto u16 = [&](uint16_t x) { file.write(reinterpret_cast<const char*>(&x), 2); };
  file.write("RIFF", 4);
  u32(36 + bytes);
  file.write("WAVEfmt ", 8);
  u32(16);
  u16(1);
  u16(uint16_t(v.channels));
  u32(v.frequency);
  u32(v.frequency * v.channels * 2);
  u16(uint16_t(v.channels * 2));
  u16(16);
  file.write("data", 4);
  u32(bytes);
  file.write(reinterpret_cast<const char*>(v.samples.data()), bytes);
  REXAPU_INFO("XMA: dump {} of context {}: {} samples at {} Hz, {} channels",
              type ? "of output" : "of frames", context, v.samples.size() / v.channels,
              v.frequency, v.channels);
}

class DumpedWriter {
 public:
  static void Enqueue(std::function<void()> work) {
    static DumpedWriter* const writer = Create();
    if (!writer) {
      work();
      return;
    }
    {
      std::lock_guard<std::mutex> latch(writer->mutex_);
      writer->queue_.push_back(std::move(work));
    }
    writer->warning_.notify_one();
  }

 private:
  DumpedWriter() : thread_([this]() { Loop(); }) {}

  static DumpedWriter* Create() {
    try {
      return new DumpedWriter();
    } catch (const std::system_error&) {
      return nullptr;
    }
  }

  void Loop() {
    for (;;) {
      std::function<void()> work;
      {
        std::unique_lock<std::mutex> latch(mutex_);
        warning_.wait(latch, [this]() { return !queue_.empty(); });
        work = std::move(queue_.front());
        queue_.pop_front();
      }
      work();
    }
  }

  std::mutex mutex_;
  std::condition_variable warning_;
  std::deque<std::function<void()>> queue_;
  std::thread thread_;
};

void WriteDumpXma(uint32_t context, int type, XmaDump& v) {
  XmaDump copy;
  copy.frequency = v.frequency;
  copy.channels = v.channels;
  copy.sequence = v.sequence;
  copy.samples = std::move(v.samples);
  DumpedWriter::Enqueue([context, type, copy = std::move(copy)]() {
    WriteDumpXmaInThread(context, type, copy);
  });
}

void DumpXma(uint32_t context, int type, uint32_t frequency, uint32_t channels, const uint8_t* be,
               size_t bytes) {
  const int32_t seconds = REXCVAR_GET(audio_dump_xma_s);
  if (seconds <= 0 || !frequency || !channels) {
    return;
  }
  std::lock_guard<std::mutex> latch(dump_xma_mutex);
  if (!dump_xma_with_clock) {
    dump_xma_with_clock = true;
    dump_xma_start = std::chrono::steady_clock::now();
  }
  if (std::chrono::steady_clock::now() - dump_xma_start <
      std::chrono::seconds(std::max(REXCVAR_GET(audio_dump_xma_from_s), 0))) {
    return;
  }
  if (dumped_files_xma >= 2 * uint32_t(std::max(REXCVAR_GET(audio_dump_xma_contexts), 0))) {
    return;
  }
  if (const auto written = dumped_xma.find({context, type});
      written != dumped_xma.end() && written->second.written) {
    return;
  }
  if (!dumped_contexts_xma.count(context)) {
    if (dumped_contexts_xma.size() >=
        size_t(std::max(REXCVAR_GET(audio_dump_xma_contexts), 0))) {
      return;
    }
    dumped_contexts_xma.insert(context);
  }
  XmaDump& v = dumped_xma[{context, type}];
  if (!v.samples.empty() && (v.frequency != frequency || v.channels != channels)) {
    accumulated_samples_xma -= v.samples.size();
    v.samples = std::vector<int16_t>();
  }
  if (v.samples.empty() && type == 0 && recorded_xma < 64) {
    ++recorded_xma;
    REXAPU_INFO("XMA: context {} with audio at {} Hz, {} channels", context, frequency, channels);
  }
  if (v.samples.empty()) {
    v.sequence = ++dumped_sequence_xma;
  }
  v.frequency = frequency;
  v.channels = channels;
  const size_t cap = size_t(std::max(REXCVAR_GET(audio_dump_xma_mb), 1)) * (1024 * 1024 / 2);
  if (accumulated_samples_xma + bytes / 2 > cap) {
    accumulated_samples_xma -= v.samples.size();
    v.samples = std::vector<int16_t>();
    return;
  }
  accumulated_samples_xma += bytes / 2;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    v.samples.push_back(int16_t(uint16_t((uint16_t(be[i]) << 8) | be[i + 1])));
  }
  if (v.samples.size() >= size_t(seconds) * frequency * channels) {
    ++dumped_files_xma;
    v.written = true;
    accumulated_samples_xma -= v.samples.size();
    WriteDumpXma(context, type, v);
    v.samples = std::vector<int16_t>();
    const auto other = dumped_xma.find({context, 1 - type});
    if (other == dumped_xma.end() || other->second.written) {
      dumped_contexts_xma.erase(context);
    }
  }
}

void ResetDumpXma(uint32_t context) {
  if (REXCVAR_GET(audio_dump_xma_s) <= 0) {
    return;
  }
  std::lock_guard<std::mutex> latch(dump_xma_mutex);
  for (int type = 0; type < 2; ++type) {
    const auto it = dumped_xma.find({context, type});
    if (it != dumped_xma.end() && !it->second.written) {
      XmaDump& v = it->second;
      accumulated_samples_xma -= v.samples.size();
      const size_t min = size_t(std::max(REXCVAR_GET(audio_dump_xma_min_s), 1)) *
                            std::max<uint32_t>(v.frequency, 1) * std::max<uint32_t>(v.channels, 1);
      if (v.frequency && v.samples.size() >= min &&
          dumped_files_xma < 2 * uint32_t(std::max(REXCVAR_GET(audio_dump_xma_contexts), 0))) {
        ++dumped_files_xma;
        WriteDumpXma(context, type, v);
      }
      dumped_xma.erase(it);
    }
  }
  dumped_contexts_xma.erase(context);
}

}

namespace rex::audio {

bool ContextWordUpdates() {
  static const bool on = REXCVAR_GET(xma_context_word_updates);
  return on;
}

using stream::BitStream;

const uint32_t XmaContext::kBitsPerPacketHeader;
const uint32_t XmaContext::kOutputMaxSizeBytes;

namespace {
constexpr uint32_t kXmoPreroll = 16;
constexpr uint32_t kXmoDecodeThrough = 25;
constexpr int kXmoMaxPacketSamples = 5760;
std::atomic<uint32_t> g_xmo_warnings{0};
std::atomic<uint32_t> g_xmo_started{0};

struct PcmBuffer {
  std::unique_ptr<float[]> data;
  size_t cap = 0, begin = 0, end = 0;
  size_t size() const { return end - begin; }
  const float* read() const { return data.get() + begin; }
  void clear() { begin = end = 0; }
  void drop(size_t n) {
    begin += n;
    if (begin >= end)
      begin = end = 0;
  }
  float* room(size_t n) {
    if (cap - end < n) {
      const size_t have = size();
      if (have + n <= cap && begin >= cap / 2) {
        std::memmove(data.get(), data.get() + begin, have * sizeof(float));
      } else {
        const size_t grown_cap = std::max<size_t>(std::max<size_t>(cap * 2, 16384), have + n + 4096);
        std::unique_ptr<float[]> grown(new float[grown_cap]);
        if (have)
          std::memcpy(grown.get(), data.get() + begin, have * sizeof(float));
        data = std::move(grown);
        cap = grown_cap;
      }
      begin = 0;
      end = have;
    }
    return data.get() + end;
  }
  void commit(size_t n) { end += n; }
};

struct XmoPcmStore {
  rex::audio::xmo_opus::Decoder* decoder = nullptr;
  std::vector<float> pcm;
  std::vector<uint32_t> ends;
  uint32_t first = 0;
  uint32_t done = 0;
  size_t bytes = 0;
  uint32_t users = 0;
  uint64_t last = 0;
};
std::mutex g_xmo_store_mutex;
size_t g_xmo_store_bytes = 0;
std::atomic<uint64_t> g_xmo_store_packets{0}, g_xmo_store_decoded{0}, g_xmo_own_decoded{0}, g_xmo_store_checked{0},
    g_xmo_store_differ{0}, g_xmo_store_refused{0}, g_xmo_frames{0};
bool XmoStoreOn() {
  static const bool on = REXCVAR_GET(renut_xmo_pcm_store);
  return on;
}
bool XmoStoreVerify() {
  static const bool on = REXCVAR_GET(renut_xmo_pcm_store_verify);
  return on;
}
struct XmoStoreKey {
  uint32_t id, rate, first;
  int channels;
  bool operator<(const XmoStoreKey& o) const {
    return id != o.id ? id < o.id : rate != o.rate ? rate < o.rate : first != o.first ? first < o.first : channels < o.channels;
  }
};
std::map<XmoStoreKey, std::unique_ptr<XmoPcmStore>> g_xmo_chains;
uint64_t g_xmo_store_clock = 0;
std::atomic<uint64_t> g_xmo_store_evicted{0}, g_xmo_store_from_zero{0}, g_xmo_store_from_later{0};
constexpr size_t kXmoChainMostBytes = size_t(4) << 20;
XmoPcmStore* XmoStoreAcquire(const rex::filesystem::XmoSound& s, int channels, uint32_t first) {
  const XmoStoreKey key{s.id, s.opus_rate, first, channels};
  std::lock_guard lock(g_xmo_store_mutex);
  auto it = g_xmo_chains.find(key);
  if (it != g_xmo_chains.end()) {
    ++it->second->users;
    it->second->last = ++g_xmo_store_clock;
    return it->second.get();
  }
  const size_t packets = s.opus_offset.size() - 1;
  if (first >= packets)
    return nullptr;
  const size_t bytes = (packets - first) * size_t(s.opus_rate / 50) * size_t(channels) * sizeof(float);
  static const size_t limit = size_t(REXCVAR_GET(renut_xmo_pcm_store_mb)) << 20;
  if (bytes > kXmoChainMostBytes) {
    g_xmo_store_refused.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }
  while (g_xmo_store_bytes + bytes > limit) {
    auto oldest = g_xmo_chains.end();
    for (auto c = g_xmo_chains.begin(); c != g_xmo_chains.end(); ++c)
      if (c->second->users == 0 && (oldest == g_xmo_chains.end() || c->second->last < oldest->second->last))
        oldest = c;
    if (oldest == g_xmo_chains.end()) {
      g_xmo_store_refused.fetch_add(1, std::memory_order_relaxed);
      return nullptr;
    }
    rex::audio::xmo_opus::Destroy(oldest->second->decoder);
    g_xmo_store_bytes -= oldest->second->bytes;
    g_xmo_chains.erase(oldest);
    g_xmo_store_evicted.fetch_add(1, std::memory_order_relaxed);
  }
  auto store = std::make_unique<XmoPcmStore>();
  store->decoder = rex::audio::xmo_opus::Create(channels, int(s.opus_rate));
  if (!store->decoder)
    return nullptr;
  rex::audio::xmo_opus::Reset(store->decoder);
  store->first = first;
  store->done = first;
  store->bytes = bytes;
  store->users = 1;
  store->last = ++g_xmo_store_clock;
  store->pcm.reserve(bytes / sizeof(float));
  store->ends.reserve(packets - first);
  g_xmo_store_bytes += bytes;
  (first ? g_xmo_store_from_later : g_xmo_store_from_zero).fetch_add(1, std::memory_order_relaxed);
  return g_xmo_chains.emplace(key, std::move(store)).first->second.get();
}
void XmoStoreRelease(XmoPcmStore* chain) {
  if (!chain)
    return;
  std::lock_guard lock(g_xmo_store_mutex);
  --chain->users;
}
int XmoStorePacket(XmoPcmStore& st, const rex::filesystem::XmoSound& s, int channels, uint32_t k, float* out,
                   uint32_t context_id) {
  const uint32_t packet_samples = s.opus_rate / 50;
  std::lock_guard lock(g_xmo_store_mutex);
  st.last = ++g_xmo_store_clock;
  while (st.done <= k) {
    const uint32_t at = s.opus_offset[st.done], size = s.opus_offset[st.done + 1] - at;
    const size_t base = st.pcm.size();
    st.pcm.resize(base + size_t(kXmoMaxPacketSamples) * channels);
    int n = rex::audio::xmo_opus::Decode(st.decoder, s.opus.data() + at, int(size), st.pcm.data() + base,
                                         kXmoMaxPacketSamples);
    if (n < 0) {
      if (g_xmo_warnings.fetch_add(1, std::memory_order_relaxed) < 20)
        REXAPU_WARN("[xmo] context {}: sound {:08X} packet {}: Opus error {}: silent", context_id, s.id, st.done, n);
      n = int(packet_samples);
      std::fill_n(st.pcm.begin() + ptrdiff_t(base), size_t(n) * channels, 0.0f);
    }
    st.pcm.resize(base + size_t(n) * channels);
    st.ends.push_back(uint32_t(st.pcm.size()));
    ++st.done;
    g_xmo_store_decoded.fetch_add(1, std::memory_order_relaxed);
  }
  const uint32_t j = k - st.first;
  const uint32_t from = j ? st.ends[j - 1] : 0u, to = st.ends[j];
  std::memcpy(out, st.pcm.data() + from, size_t(to - from) * sizeof(float));
  g_xmo_store_packets.fetch_add(1, std::memory_order_relaxed);
  return int((to - from) / uint32_t(channels));
}

constexpr int kResampleTaps = 8;
constexpr uint32_t kResampleUp = 160, kResampleDown = 147;
struct ResampleTable {
  float w[kResampleDown][2 * kResampleTaps];
  ResampleTable() {
    const double cutoff = double(kResampleDown) / double(kResampleUp);
    for (uint32_t ph = 0; ph < kResampleDown; ++ph) {
      const double frac = double(ph) / double(kResampleDown);
      double sum = 0;
      for (int k = 0; k < 2 * kResampleTaps; ++k) {
        const double t = double(k - (kResampleTaps - 1)) - frac;
        const double x = 3.14159265358979323846 * cutoff * t;
        const double sinc = std::abs(x) < 1e-9 ? 1.0 : std::sin(x) / x;
        const double u = t / double(kResampleTaps);
        const double win = std::abs(u) >= 1.0 ? 0.0
                                              : 0.42 + 0.5 * std::cos(3.14159265358979323846 * u) +
                                                    0.08 * std::cos(2.0 * 3.14159265358979323846 * u);
        w[ph][k] = float(sinc * win);
        sum += w[ph][k];
      }
      for (int k = 0; k < 2 * kResampleTaps; ++k) w[ph][k] = float(w[ph][k] / sum);
    }
  }
};
const ResampleTable& GetResampleTable() {
  static const ResampleTable table;
  return table;
}
}

struct XmaContext::XmoState {
  std::shared_ptr<const rex::filesystem::XmoSound> sound;
  rex::audio::xmo_opus::Decoder* decoder = nullptr;
  int decoder_channels = 0;
  uint32_t decoder_rate = 0;
  bool positioned = false;
  uint32_t next_packet = 0;
  uint64_t pcm_start = 0;
  PcmBuffer pcm;
  void* chain = nullptr;
  std::vector<float> verify_pcm;
  uint32_t missing_id = 0;
};

int XmaContext::DecodeXmoFrame(const uint8_t* packet, uint32_t frame_offset, bool stereo) {
  if (!rex::filesystem::AnyXmoSound()) return -1;
  uint32_t id = 0, packet_index = 0;
  if (!rex::filesystem::ReadXmoPacketTag(packet, &id, &packet_index) || !rex::filesystem::XmoSoundKnown(id)) {
    return -1;
  }
  if (!xmo_) xmo_ = new XmoState();
  XmoState& x = *xmo_;
  cache_prev_ = CachePrev::kUnknown;
  cache_behind_ = false;

  if (!x.sound || x.sound->id != id) {
    x.sound = rex::filesystem::FindXmoSound(id);
    x.positioned = false;
    if (x.sound && g_xmo_started.fetch_add(1, std::memory_order_relaxed) < 40)
      REXAPU_INFO("[xmo] context {}: sound {:08X} from Opus ({} ch, {} Hz from {} Hz Opus, {} frames, {} Opus packets)",
                  id_, id, x.sound->channels, x.sound->sample_rate, x.sound->opus_rate, x.sound->frame_pos.size(),
                  x.sound->opus_offset.size() - 1);
  }
  const rex::filesystem::XmoSound* s = x.sound.get();
  const int channels = s ? s->channels : 0;
  const int64_t found = s ? rex::filesystem::FindXmoFrame(
                                *s, uint64_t(packet_index) * kBitsPerPacket + frame_offset) : -1;
  if (s && found < 0) {
    if (g_xmo_warnings.fetch_add(1, std::memory_order_relaxed) < 20)
      REXAPU_WARN("[xmo] context {}: sound {:08X} has no frame at packet {} bit {}: silent", id_, id, packet_index,
                  frame_offset);
    s = nullptr;
  }
  const uint32_t index = found < 0 ? 0 : uint32_t(found);
  if (s && (!x.decoder || x.decoder_channels != channels || x.decoder_rate != s->opus_rate)) {
    rex::audio::xmo_opus::Destroy(x.decoder);
    x.decoder = rex::audio::xmo_opus::Create(channels, int(s->opus_rate));
    x.decoder_channels = x.decoder ? channels : 0;
    x.decoder_rate = x.decoder ? s->opus_rate : 0;
    x.positioned = false;
  }
  alignas(16) float planes[2][kSamplesPerFrame];
  if (!s || !x.decoder) {
    std::memset(planes, 0, sizeof(planes));
    if (x.missing_id != id && g_xmo_warnings.fetch_add(1, std::memory_order_relaxed) < 20)
      REXAPU_WARN("[xmo] context {}: sound {:08X} has no Opus to play: silent", id_, id);
    x.missing_id = id;
  } else {
    const uint32_t packet_samples = s->opus_rate / 50;
    const uint32_t packets = uint32_t(s->opus_offset.size() - 1);
    const bool resample = s->sample_rate != s->opus_rate;
    const uint64_t n0 = uint64_t(index) * kSamplesPerFrame;
    uint64_t a, b;
    if (!resample) {
      a = n0 + s->pre_skip;
      b = a + kSamplesPerFrame;
    } else {
      const uint64_t first = n0 * kResampleUp / kResampleDown, last = (n0 + kSamplesPerFrame - 1) * kResampleUp / kResampleDown;
      a = first + s->pre_skip >= uint64_t(kResampleTaps - 1) ? first + s->pre_skip - (kResampleTaps - 1) : 0;
      b = last + s->pre_skip + kResampleTaps + 1;
    }
    const uint64_t pcm_end = x.pcm_start + x.pcm.size() / channels;
    if (!x.positioned || a < x.pcm_start || a > pcm_end + uint64_t(kXmoDecodeThrough) * packet_samples) {
      rex::audio::xmo_opus::Reset(x.decoder);
      const uint32_t p = uint32_t(std::min<uint64_t>(a / packet_samples, packets));
      x.next_packet = p > kXmoPreroll ? p - kXmoPreroll : 0;
      x.pcm_start = uint64_t(x.next_packet) * packet_samples;
      x.pcm.clear();
      x.positioned = true;
      XmoStoreRelease(static_cast<XmoPcmStore*>(x.chain));
      x.chain = XmoStoreOn() ? XmoStoreAcquire(*s, channels, x.next_packet) : nullptr;
    }
    while (x.pcm_start + x.pcm.size() / channels < b && x.next_packet < packets) {
      float* const room = x.pcm.room(size_t(kXmoMaxPacketSamples) * channels);
      int n;
      if (x.chain) {
        n = XmoStorePacket(*static_cast<XmoPcmStore*>(x.chain), *s, channels, x.next_packet, room, id_);
        if (XmoStoreVerify()) [[unlikely]] {
          const uint32_t at = s->opus_offset[x.next_packet], size = s->opus_offset[x.next_packet + 1] - at;
          x.verify_pcm.resize(size_t(kXmoMaxPacketSamples) * channels);
          int m = rex::audio::xmo_opus::Decode(x.decoder, s->opus.data() + at, int(size), x.verify_pcm.data(),
                                              kXmoMaxPacketSamples);
          if (m < 0) {
            m = int(packet_samples);
            std::fill_n(x.verify_pcm.begin(), size_t(m) * channels, 0.0f);
          }
          g_xmo_store_checked.fetch_add(1, std::memory_order_relaxed);
          if (m != n || std::memcmp(x.verify_pcm.data(), room, size_t(n) * channels * sizeof(float)) != 0)
            g_xmo_store_differ.fetch_add(1, std::memory_order_relaxed);
        }
      } else {
        const uint32_t at = s->opus_offset[x.next_packet], size = s->opus_offset[x.next_packet + 1] - at;
        n = rex::audio::xmo_opus::Decode(x.decoder, s->opus.data() + at, int(size), room, kXmoMaxPacketSamples);
        if (n < 0) {
          if (g_xmo_warnings.fetch_add(1, std::memory_order_relaxed) < 20)
            REXAPU_WARN("[xmo] context {}: sound {:08X} packet {}: Opus error {}: silent", id_, id, x.next_packet, n);
          n = int(packet_samples);
          std::fill_n(room, size_t(n) * channels, 0.0f);
        }
        g_xmo_own_decoded.fetch_add(1, std::memory_order_relaxed);
      }
      x.pcm.commit(size_t(n) * channels);
      ++x.next_packet;
    }
    if ((g_xmo_frames.fetch_add(1, std::memory_order_relaxed) & 16383u) == 16383u && XmoStoreOn()) {
      REXAPU_INFO("[xmo] pcm store (renut_xmo_pcm_store), since the start: {} packets read from the chains, {} decoded "
                  "into them, {} decoded by contexts; chains made {} from packet 0 and {} from later packets, {} "
                  "evicted, {} refused (longer than 4 MB, or no room under renut_xmo_pcm_store_mb); {} MB held{}",
                  g_xmo_store_packets.load(std::memory_order_relaxed),
                  g_xmo_store_decoded.load(std::memory_order_relaxed),
                  g_xmo_own_decoded.load(std::memory_order_relaxed),
                  g_xmo_store_from_zero.load(std::memory_order_relaxed),
                  g_xmo_store_from_later.load(std::memory_order_relaxed),
                  g_xmo_store_evicted.load(std::memory_order_relaxed),
                  g_xmo_store_refused.load(std::memory_order_relaxed), g_xmo_store_bytes >> 20,
                  XmoStoreVerify() ? fmt::format("; verify: {} packets checked, {} differ",
                                                 g_xmo_store_checked.load(std::memory_order_relaxed),
                                                 g_xmo_store_differ.load(std::memory_order_relaxed))
                                   : std::string());
    }
    if (a > x.pcm_start) {
      const size_t drop = size_t(std::min<uint64_t>(a - x.pcm_start, x.pcm.size() / channels)) * channels;
      x.pcm.drop(drop);
      x.pcm_start += drop / channels;
    }
    const float* in = x.pcm.read();
    const uint64_t have_end = x.pcm_start + x.pcm.size() / channels;
    if (!resample) {
      const size_t have = size_t(std::min<uint64_t>(kSamplesPerFrame, have_end > a ? have_end - a : 0));
      const float* f = in + size_t(a - x.pcm_start) * channels;
      for (size_t i = 0; i < have; ++i) {
        if (channels == 2) {
          planes[0][i] = f[i * 2];
          planes[1][i] = f[i * 2 + 1];
        } else {
          planes[0][i] = planes[1][i] = f[i];
        }
      }
      for (size_t i = have; i < kSamplesPerFrame; ++i)
        planes[0][i] = planes[1][i] = 0.0f;
    } else {
      const ResampleTable& rt = GetResampleTable();
      for (uint32_t i = 0; i < kSamplesPerFrame; ++i) {
        const uint64_t num = (n0 + i) * kResampleUp;
        const int64_t ip = int64_t(num / kResampleDown) + s->pre_skip;
        const float* w = rt.w[num % kResampleDown];
        float acc0 = 0.0f, acc1 = 0.0f;
        for (int k = 0; k < 2 * kResampleTaps; ++k) {
          const int64_t at = ip + k - (kResampleTaps - 1);
          if (at < int64_t(x.pcm_start) || at >= int64_t(have_end)) continue;
          const float* f = in + size_t(at - int64_t(x.pcm_start)) * channels;
          acc0 += w[k] * f[0];
          if (channels == 2) acc1 += w[k] * f[1];
        }
        planes[0][i] = acc0;
        planes[1][i] = channels == 2 ? acc1 : acc0;
      }
    }
    if (!stereo && channels == 2) {
      for (size_t i = 0; i < kSamplesPerFrame; ++i) planes[0][i] = 0.5f * (planes[0][i] + planes[1][i]);
    }
  }
  const uint8_t* samples[2] = {reinterpret_cast<const uint8_t*>(planes[0]),
                               reinterpret_cast<const uint8_t*>(planes[1])};
  ConvertFrame(samples, stereo, raw_frame_.data());
  return 1;
}

XmaContext::XmaContext()
    : work_completion_event_(rex::thread::Event::CreateAutoResetEvent(false)) {}

XmaContext::~XmaContext() {
  if (xmo_) {
    XmoStoreRelease(static_cast<XmoPcmStore*>(xmo_->chain));
    rex::audio::xmo_opus::Destroy(xmo_->decoder);
    delete xmo_;
  }
  if (av_packet_) {
    av_packet_free(&av_packet_);
  }
  if (av_context_) {
    avcodec_free_context(&av_context_);
  }
  if (av_frame_) {
    av_frame_free(&av_frame_);
  }
  if (chain_context_) {
    avcodec_free_context(&chain_context_);
  }
  if (chain_frame_) {
    av_frame_free(&chain_frame_);
  }
}


namespace {

struct FrameNode {
  uint64_t key = 0;
  uint64_t format = 0;
  uint32_t prev_size = 0;
  uint32_t packet_size = 0;
  uint32_t pcm_bytes = 0;
  uint32_t cost = 0;
  uint8_t referenced = 0;
  std::unique_ptr<uint8_t[]> data;
  const uint8_t* prev() const { return data.get(); }
  const uint8_t* packet() const { return data.get() + prev_size; }
  const uint8_t* pcm() const { return data.get() + prev_size + packet_size; }
};

struct FrameCache {
  std::mutex mutex;
  std::deque<FrameNode> nodes;
  std::vector<uint32_t> free_nodes;
  size_t hand = 0;
  struct KeySlot {
    uint64_t key = 0;
    uint32_t index_plus1 = 0;
  };
  std::vector<KeySlot> table = std::vector<KeySlot>(size_t(1) << 16);
  size_t table_used = 0;
  size_t bytes = 0;
  size_t live = 0;
  uint64_t answered = 0, decoded = 0, caught_up = 0, unkeyed = 0, verified = 0, differ = 0, evicted = 0;
  uint64_t fresh = 0;
  std::atomic<uint64_t> opens{0};
  uint64_t chain_verified = 0, chain_differ = 0;
  uint64_t collisions = 0;
};
FrameCache& Cache() {
  static FrameCache c;
  return c;
}

uint64_t FormatKey(int sample_rate, bool stereo) { return uint64_t(uint32_t(sample_rate)) << 1 | uint64_t(stereo); }

uint64_t PacketKey(uint64_t seed, const uint8_t* data, size_t size) {
#if defined(__ARM_FEATURE_CRC32)
  uint32_t a = uint32_t(seed) ^ uint32_t(size), b = uint32_t(seed >> 32);
  size_t i = 0;
  for (; i + 16 <= size; i += 16) {
    uint64_t v0, v1;
    std::memcpy(&v0, data + i, 8);
    std::memcpy(&v1, data + i + 8, 8);
    a = __crc32cd(a, v0);
    b = __crc32cd(b, v1);
  }
  for (; i < size; ++i) a = __crc32cb(a, data[i]);
  return (uint64_t(b) << 32 | a) ^ seed * 0x9E3779B97F4A7C15ull;
#else
  uint64_t h = seed * 0x9E3779B97F4A7C15ull ^ size;
  size_t i = 0;
  for (; i + 8 <= size; i += 8) {
    uint64_t v;
    std::memcpy(&v, data + i, 8);
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    h ^= h >> 29;
  }
  for (; i < size; ++i) h = (h ^ data[i]) * 0x100000001B3ull;
  return h ^ (h >> 32);
#endif
}

uint64_t PairKey(uint64_t prev_hash, uint64_t hash) {
  return hash ^ (prev_hash * 0xC2B2AE3D27D4EB4Full + 0x165667B19E3779F9ull);
}

size_t SlotOf(const FrameCache& c, uint64_t key) { return size_t(key ^ (key >> 32)) & (c.table.size() - 1); }

bool KeysFull(const FrameCache& c) { return (c.table_used + 1) * 2 > c.table.size(); }

void GrowKeys(FrameCache& c) {
  std::vector<FrameCache::KeySlot> old(c.table.size() * 2);
  old.swap(c.table);
  for (const FrameCache::KeySlot& s : old) {
    if (!s.index_plus1) continue;
    size_t i = SlotOf(c, s.key);
    while (c.table[i].index_plus1) i = (i + 1) & (c.table.size() - 1);
    c.table[i] = s;
  }
}

void InsertKey(FrameCache& c, uint64_t key, uint32_t index) {
  if (KeysFull(c)) GrowKeys(c);
  size_t i = SlotOf(c, key);
  while (c.table[i].index_plus1) i = (i + 1) & (c.table.size() - 1);
  c.table[i].key = key;
  c.table[i].index_plus1 = index + 1;
  ++c.table_used;
}

void EraseKey(FrameCache& c, uint64_t key, uint32_t index) {
  const size_t mask = c.table.size() - 1;
  size_t i = SlotOf(c, key);
  for (;; i = (i + 1) & mask) {
    if (!c.table[i].index_plus1) return;
    if (c.table[i].index_plus1 == index + 1) break;
  }
  for (size_t j = i;;) {
    j = (j + 1) & mask;
    if (!c.table[j].index_plus1) break;
    const size_t home = SlotOf(c, c.table[j].key);
    const bool stays = i <= j ? (i < home && home <= j) : (i < home || home <= j);
    if (stays) continue;
    c.table[i] = c.table[j];
    i = j;
  }
  c.table[i] = FrameCache::KeySlot{};
  --c.table_used;
}

FrameNode* FindNode(FrameCache& c, uint64_t key, uint64_t format, const uint8_t* prev, uint32_t prev_size,
                    const uint8_t* data, uint32_t size, uint32_t pcm_bytes) {
  for (size_t i = SlotOf(c, key); c.table[i].index_plus1; i = (i + 1) & (c.table.size() - 1)) {
    if (c.table[i].key != key) continue;
    FrameNode& n = c.nodes[c.table[i].index_plus1 - 1];
    if (n.format != format || n.prev_size != prev_size || n.packet_size != size || n.pcm_bytes != pcm_bytes) continue;
    if (REXCVAR_GET(banjo_xma_frame_cache_hash_only)) return &n;
    if (std::memcmp(n.packet(), data, size) == 0 && std::memcmp(n.prev(), prev, prev_size) == 0) return &n;
    ++c.collisions;
  }
  return nullptr;
}

bool EvictOne(FrameCache& c) {
  if (!c.live) return false;
  for (;;) {
    if (c.hand >= c.nodes.size()) c.hand = 0;
    const uint32_t index = uint32_t(c.hand++);
    FrameNode& n = c.nodes[index];
    if (!n.cost) continue;
    if (n.referenced) {
      n.referenced = 0;
      continue;
    }
    EraseKey(c, n.key, index);
    c.bytes -= n.cost;
    n.cost = 0;
    n.data.reset();
    c.free_nodes.push_back(index);
    --c.live;
    ++c.evicted;
    return true;
  }
}

std::atomic<size_t> g_frame_cache_ceiling{0};

void NodeRefused(const FrameCache& c, size_t need, const char* what) {
  static std::atomic<uint32_t> refused{0};
  if (refused.fetch_add(1, std::memory_order_relaxed) < 8)
    REXAPU_WARN("XMA frame cache: the allocator refused {} ({} bytes of frame; {} nodes, {:.1f} MB cached): the frame "
                "is not cached",
                what, need, c.live, double(c.bytes) / double(1 << 20));
}

void AddNode(FrameCache& c, uint64_t key, uint64_t format, const uint8_t* prev, uint32_t prev_size, const uint8_t* data,
             uint32_t size, const uint8_t* pcm, uint32_t pcm_bytes) {
  const size_t need = size_t(prev_size) + size + pcm_bytes;
  const size_t cost = sizeof(FrameNode) + need;
  size_t limit = size_t(REXCVAR_GET(banjo_xma_frame_cache_mb)) << 20;
  if (const size_t ceiling = g_frame_cache_ceiling.load(std::memory_order_relaxed); ceiling && ceiling < limit)
    limit = ceiling;
  if (cost > limit) return;
  while (c.bytes + cost > limit && EvictOne(c)) {
  }
  std::unique_ptr<uint8_t[]> bytes(new (std::nothrow) uint8_t[need]);
  if (!bytes) [[unlikely]] {
    NodeRefused(c, need, "the node's bytes");
    return;
  }
  const bool append = c.free_nodes.empty();
  int step = 0;
  try {
    if (append) {
      c.nodes.emplace_back();
      step = 1;
      if (c.free_nodes.capacity() < c.nodes.size())
        c.free_nodes.reserve(std::max(c.nodes.size(), c.free_nodes.capacity() * 2));
    }
    step = 2;
    if (KeysFull(c)) GrowKeys(c);
  } catch (const std::bad_alloc&) {
    if (append && step > 0) c.nodes.pop_back();
    static constexpr const char* kWhat[] = {"a new node", "room in the free list", "the key table's doubling"};
    NodeRefused(c, need, kWhat[step]);
    return;
  }
  uint32_t index;
  if (!append) {
    index = c.free_nodes.back();
    c.free_nodes.pop_back();
  } else {
    index = uint32_t(c.nodes.size() - 1);
  }
  FrameNode& n = c.nodes[index];
  n.key = key;
  n.format = format;
  n.prev_size = prev_size;
  n.packet_size = size;
  n.pcm_bytes = pcm_bytes;
  n.cost = uint32_t(cost);
  n.referenced = 0;
  n.data = std::move(bytes);
  std::memcpy(n.data.get(), prev, prev_size);
  std::memcpy(n.data.get() + prev_size, data, size);
  std::memcpy(n.data.get() + prev_size + size, pcm, pcm_bytes);
  InsertKey(c, key, index);
  c.bytes += cost;
  ++c.live;
}

}

size_t LimitXmaFrameCache(uint32_t percent) {
  const size_t full = size_t(REXCVAR_GET(banjo_xma_frame_cache_mb)) << 20;
  const size_t keep = percent >= 100 ? 0 : full / 100 * std::max<uint32_t>(percent, 1);
  g_frame_cache_ceiling.store(keep, std::memory_order_relaxed);
  if (!keep) return 0;
  FrameCache& c = Cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  const size_t before = c.bytes;
  while (c.bytes > keep && EvictOne(c)) {
  }
  return before - c.bytes;
}

size_t XmaFrameCacheBytes() {
  FrameCache& c = Cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  return c.bytes;
}

static std::string XmaFrameCacheReport() {
  FrameCache& c = Cache();
  std::lock_guard<std::mutex> lock(c.mutex);
  if (!c.answered && !c.decoded) return {};
  std::string out = fmt::format(
      "XMA frame cache (banjo_xma_frame_cache): {} frames answered, {} decoded ({:.1f} % answered), {} decoded again "
      "to catch the codec up (one a run), {} decoded unkeyed (after an error); verify {} checked, {} differ; chain "
      "verify {} checked, {} differ; {} nodes, {:.1f} MB, {} evicted; {} new sounds, {} codecs opened; key collisions "
      "{} (cumulative{})",
      c.answered, c.decoded, 100.0 * double(c.answered) / double(c.answered + c.decoded), c.caught_up, c.unkeyed,
      c.verified, c.differ, c.chain_verified, c.chain_differ, c.live, double(c.bytes) / 1048576.0, c.evicted,
      c.fresh, c.opens.exchange(0, std::memory_order_relaxed), c.collisions,
      REXCVAR_GET(banjo_xma_frame_cache_hash_only) ? "; hash only: not compared" : "");
  c.answered = c.decoded = c.caught_up = c.unkeyed = c.verified = c.differ = c.chain_verified = c.chain_differ = 0;
  c.evicted = c.fresh = 0;
  return out;
}

void XmaContext::CacheKeepPrev(const uint8_t* data, uint32_t size, uint64_t hash) {
  static_assert(kXmaPacketPadding == AV_INPUT_BUFFER_PADDING_SIZE);
  static_assert(sizeof(cache_prev_packet_) >= kXmaPacketMaxBytes + AV_INPUT_BUFFER_PADDING_SIZE);
  std::memcpy(cache_prev_packet_.data(), data, size);
  std::memset(cache_prev_packet_.data() + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
  cache_prev_size_ = size;
  cache_prev_hash_ = hash;
  cache_prev_ = CachePrev::kKnown;
}

bool XmaContext::DecodeFrame(int prepared, int sample_rate, bool stereo) {
  static const bool on = REXCVAR_GET(banjo_xma_frame_cache);
  static const bool verify = REXCVAR_GET(banjo_xma_frame_cache_verify);
  static const bool chain_verify = on && REXCVAR_GET(banjo_xma_frame_cache_chain_verify);
  if (prepared == 1) {
    cache_prev_ = CachePrev::kFresh;
    cache_behind_ = false;
  }
  auto decode = [&]() {
    if (!OpenCodec()) {
      codec_open_failed_ = true;
      return false;
    }
    if (!DecodePacket(av_context_, av_packet_, av_frame_)) return false;
    ConvertFrame(reinterpret_cast<const uint8_t**>(&av_frame_->data), stereo, raw_frame_.data());
    av_frame_unref(av_frame_);
    return true;
  };
  if (!on) return decode();
  bool chain_ok = false;
  if (chain_verify) {
    if (prepared == 1 || !chain_context_) {
      if (chain_context_) avcodec_free_context(&chain_context_);
      if (!chain_frame_) chain_frame_ = av_frame_alloc();
      chain_context_ = avcodec_alloc_context3(av_codec_);
      chain_context_->sample_rate = codec_rate_;
      chain_context_->channels = codec_channels_;
      chain_context_->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
      if (avcodec_open2(chain_context_, av_codec_, NULL) < 0) avcodec_free_context(&chain_context_);
    }
    if (chain_context_ && chain_frame_ && DecodePacket(chain_context_, av_packet_, chain_frame_)) {
      ConvertFrame(reinterpret_cast<const uint8_t**>(&chain_frame_->data), stereo, chain_raw_.data());
      av_frame_unref(chain_frame_);
      chain_ok = true;
    }
  }
  if (static std::atomic<uint32_t> frames{0}; (frames.fetch_add(1, std::memory_order_relaxed) & 63) == 0) {
    static std::atomic<int64_t> last_ns{0};
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    int64_t prev_ns = last_ns.load(std::memory_order_relaxed);
    if (prev_ns == 0) {
      last_ns.compare_exchange_strong(prev_ns, now_ns, std::memory_order_relaxed);
    } else if (now_ns - prev_ns >= 10'000'000'000LL &&
               last_ns.compare_exchange_strong(prev_ns, now_ns, std::memory_order_relaxed)) {
      if (const std::string r = XmaFrameCacheReport(); !r.empty()) REXAPU_INFO("{}", r);
    }
  }
  const uint32_t pcm_bytes = kBytesPerFrameChannel << uint32_t(stereo);
  const uint64_t format = FormatKey(sample_rate, stereo);
  uint8_t* const data = av_packet_->data;
  const int size = av_packet_->size;
  const bool keyed = cache_prev_ != CachePrev::kUnknown;
  const uint32_t prev_size = cache_prev_ == CachePrev::kKnown ? cache_prev_size_ : 0;
  const uint64_t hash = keyed ? PacketKey(format, data, size_t(size)) : 0;
  const uint64_t key = PairKey(prev_size ? cache_prev_hash_ : 0, hash);
  FrameCache& c = Cache();
  bool verify_hit = false;
  std::array<uint8_t, kBytesPerFrameChannel * 2> verify_pcm;
  if (keyed) {
    std::lock_guard<std::mutex> lock(c.mutex);
    if (FrameNode* hit = FindNode(c, key, format, cache_prev_packet_.data(), prev_size, data, uint32_t(size),
                                  pcm_bytes)) {
      if (verify) {
        std::memcpy(verify_pcm.data(), hit->pcm(), pcm_bytes);
        verify_hit = true;
      } else {
        std::memcpy(raw_frame_.data(), hit->pcm(), pcm_bytes);
        hit->referenced = 1;
        ++c.answered;
        if (prepared == 1) ++c.fresh;
        if (chain_ok) {
          ++c.chain_verified;
          if (std::memcmp(raw_frame_.data(), chain_raw_.data(), pcm_bytes) != 0) {
            ++c.chain_differ;
            static std::atomic<uint32_t> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 16)
              REXAPU_ERROR("banjo_xma_frame_cache_chain_verify: context {}: a frame the cache answered differs from "
                           "the full chain's", id_);
          }
        }
        CacheKeepPrev(data, uint32_t(size), hash);
        cache_behind_ = true;
        return true;
      }
    }
  }
  bool caught_up = false;
  if (cache_behind_) {
    av_packet_->data = cache_prev_packet_.data();
    av_packet_->size = int(cache_prev_size_);
    const bool ok = OpenCodec() && DecodePacket(av_context_, av_packet_, av_frame_);
    av_frame_unref(av_frame_);
    av_packet_->data = data;
    av_packet_->size = size;
    cache_behind_ = false;
    caught_up = true;
    if (!ok) cache_prev_ = CachePrev::kUnknown;
  }
  const bool ok = decode();
  if (!ok) cache_prev_ = CachePrev::kUnknown;
  const bool add = ok && keyed && cache_prev_ != CachePrev::kUnknown && !verify_hit;
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    if (caught_up) ++c.caught_up;
    if (prepared == 1) ++c.fresh;
    if (!ok) return false;
    ++c.decoded;
    if (!keyed) ++c.unkeyed;
    if (chain_ok) {
      ++c.chain_verified;
      if (std::memcmp(raw_frame_.data(), chain_raw_.data(), pcm_bytes) != 0) {
        ++c.chain_differ;
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 16)
          REXAPU_ERROR("banjo_xma_frame_cache_chain_verify: context {}: a frame after the one-frame catch-up differs "
                       "from the full chain's", id_);
      }
    }
    if (verify_hit) {
      ++c.verified;
      if (std::memcmp(raw_frame_.data(), verify_pcm.data(), pcm_bytes) != 0) {
        ++c.differ;
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 16)
          REXAPU_ERROR("banjo_xma_frame_cache_verify: context {}: a cached frame differs from FFmpeg's decode", id_);
      }
    }
    if (add) AddNode(c, key, format, cache_prev_packet_.data(), prev_size, data, uint32_t(size), raw_frame_.data(),
                     pcm_bytes);
  }
  if (cache_prev_ != CachePrev::kUnknown) CacheKeepPrev(data, uint32_t(size), hash);
  return true;
}

int XmaContext::Setup(uint32_t id, memory::Memory* memory, uint32_t guest_ptr) {
  id_ = id;
  memory_ = memory;
  guest_ptr_ = guest_ptr;

  av_packet_ = av_packet_alloc();
  assert_not_null(av_packet_);
  av_packet_->buf = av_buffer_alloc(128 * 1024);

  av_codec_ = avcodec_find_decoder(AV_CODEC_ID_XMAFRAMES);
  if (!av_codec_) {
    REXAPU_ERROR("XmaContext {}: Codec not found", id);
    return 1;
  }

  av_context_ = avcodec_alloc_context3(av_codec_);
  if (!av_context_) {
    REXAPU_ERROR("XmaContext {}: Couldn't allocate context", id);
    return 1;
  }

  av_context_->channels = 0;
  av_context_->sample_rate = 0;

  av_frame_ = av_frame_alloc();
  if (!av_frame_) {
    REXAPU_ERROR("XmaContext {}: Couldn't allocate frame", id);
    return 1;
  }

  return 0;
}

void XmaContext::NoteProduction(bool produced, uint8_t reason, const XMA_CONTEXT_DATA& data) {
  static std::atomic<uint32_t> lines{0};
  if (!produced) {
    if (!in_silence_) {
      in_silence_ = true;
      silence_from_ = std::chrono::steady_clock::now();
      passed_silence_ = 0;
    }
    ++passed_silence_;
    silence_reason_ = reason;
    return;
  }
  if (!in_silence_) {
    return;
  }
  in_silence_ = false;
  const auto now = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(now - silence_from_).count();
  if (ms >= 50.0 && lines.fetch_add(1, std::memory_order_relaxed) < 200) {
    REXLOG_INFO("[xma] silence: context {} spent {:.0f} ms without producing and plays again ({} empty passes, "
                "last reason {}: 1 flush only, 2 no input, 3 no progress, 4 error; inputs {}{}, current buffer {}, "
                "loops {})",
                id_, ms, passed_silence_, silence_reason_, uint32_t(data.input_buffer_0_valid),
                uint32_t(data.input_buffer_1_valid), uint32_t(data.current_buffer), uint32_t(data.loop_count));
  }
}

namespace {
constexpr uint32_t kEnabledWords = 10;
std::atomic<uint32_t> g_enabled_bits[kEnabledWords];
}

uint32_t XmaEnabledWord(uint32_t word) {
  return word < kEnabledWords ? g_enabled_bits[word].load(std::memory_order_acquire) : 0u;
}

void XmaContext::set_is_enabled(bool is_enabled) {
  is_enabled_.store(is_enabled, std::memory_order_seq_cst);
  if (is_enabled)
    SetEnabledBit();
  else
    ClearEnabledBit();
}

void XmaContext::SetEnabledBit() {
  if (id_ < kEnabledWords * 32) g_enabled_bits[id_ >> 5].fetch_or(1u << (id_ & 31), std::memory_order_seq_cst);
}

void XmaContext::ClearEnabledBit() {
  if (id_ >= kEnabledWords * 32) return;
  g_enabled_bits[id_ >> 5].fetch_and(~(1u << (id_ & 31)), std::memory_order_seq_cst);
  if (is_enabled_.load(std::memory_order_seq_cst)) SetEnabledBit();
}

bool XmaContext::Work() {
  if (!is_allocated() || !is_enabled()) {
    return false;
  }

  std::lock_guard<std::mutex> lock(lock_);
  if (!is_allocated()) {
    return false;
  }
  if (!is_enabled_.exchange(false, std::memory_order_seq_cst)) {
    return false;
  }
  ClearEnabledBit();

  auto context_ptr = memory()->TranslateVirtual(guest_ptr());
  XMA_CONTEXT_DATA data(context_ptr);
  const XMA_CONTEXT_DATA initial_data = data;

  if (trace_stored_known_ && REXCVAR_GET(audio_xma_loop_trace) > 0) {
    const uint8_t inputs = uint8_t(data.input_buffer_0_valid | (data.input_buffer_1_valid << 1));
    if ((inputs & ~trace_stored_inputs_) && TraceOn()) {
      REXAPU_INFO("XMA trace: context {} input re-submitted: valid {}{} (left {}{}), buffer {}, read bit {}, packets "
                  "{}/{}, loop start {} end {} count {}, output valid {}",
                  id(), uint32_t(data.input_buffer_0_valid), uint32_t(data.input_buffer_1_valid),
                  trace_stored_inputs_ & 1, trace_stored_inputs_ >> 1, uint32_t(data.current_buffer),
                  uint32_t(data.input_buffer_read_offset), uint32_t(data.input_buffer_0_packet_count),
                  uint32_t(data.input_buffer_1_packet_count), uint32_t(data.loop_start), uint32_t(data.loop_end),
                  uint32_t(data.loop_count), uint32_t(data.output_buffer_valid));
    }
    if (data.output_buffer_valid && !trace_stored_output_ && TraceOn()) {
      REXAPU_INFO("XMA trace: context {} output re-validated (read {} write {} of {} blocks), inputs {}{}", id(),
                  uint32_t(data.output_buffer_read_offset), uint32_t(data.output_buffer_write_offset),
                  uint32_t(data.output_buffer_block_count), uint32_t(data.input_buffer_0_valid),
                  uint32_t(data.input_buffer_1_valid));
    }
  }

  if (!data.output_buffer_valid) {
    NoteStored(context_ptr);
    return true;
  }

  if (!data.output_buffer_block_count ||
      data.output_buffer_read_offset >= data.output_buffer_block_count ||
      data.output_buffer_write_offset >= data.output_buffer_block_count) {
    data.error_status = 4;
    data.output_buffer_valid = 0;
    StoreContextMerged(data, initial_data, context_ptr);
    NoteStored(context_ptr);
    return true;
  }

  memory::RingBuffer output_rb = PrepareOutputRingBuffer(&data);
  uint32_t output_bytes_written = 0;

  if (data.IsConsumeOnlyContext()) {
    if (current_frame_remaining_subframes_ == 0) {
      return true;
    }
    while (current_frame_remaining_subframes_) {
      const uint32_t written = Consume(&output_rb, &data);
      if (!written) {
        break;
      }
      output_bytes_written += written;
    }
    data.output_buffer_write_offset = output_rb.write_offset() / kOutputBytesPerBlock;
    if (output_bytes_written && output_rb.empty()) {
      data.output_buffer_valid = 0;
    }
    StoreContextMerged(data, initial_data, context_ptr);
    NoteStored(context_ptr);
    NoteProduction(output_bytes_written != 0, 1, data);
    return true;
  }

  const uint32_t effective_sdc = std::max(static_cast<uint32_t>(1), data.subframe_decode_count);
  const int32_t minimum_subframe_decode_count =
      static_cast<int32_t>(effective_sdc) + data.output_buffer_padding;

  if (minimum_subframe_decode_count > remaining_subframe_blocks_in_output_buffer_) {
    StoreContextMerged(data, initial_data, context_ptr);
    NoteStored(context_ptr);
    NoteProduction(true, 0, data);
    return true;
  }

  uint8_t silence_reason = 0;
  uint32_t zero_output_iters = 0;
  while (remaining_subframe_blocks_in_output_buffer_ >= minimum_subframe_decode_count) {
    const uint32_t previous_offset = data.input_buffer_read_offset;
    const uint32_t previous_buffer = data.current_buffer;
    const auto previous_valid = data.input_buffer_0_valid | (data.input_buffer_1_valid << 1);
    const uint32_t previous_loop_count = data.loop_count;
    const uint8_t previous_subframes = current_frame_remaining_subframes_;
    Decode(&data);
    const uint32_t written = Consume(&output_rb, &data);
    output_bytes_written += written;
    if (written != 0) {
      zero_output_iters = 0;
    } else if (++zero_output_iters >= 256) {
      data.error_status = 4;
      silence_reason = 4;
      break;
    }

    if ((!data.IsAnyInputBufferValid() && !current_frame_remaining_subframes_) ||
        data.error_status == 4) {
      silence_reason = data.error_status == 4 ? 4 : 2;
      break;
    }
    if (!written && previous_offset == data.input_buffer_read_offset &&
        previous_buffer == data.current_buffer &&
        previous_valid == (data.input_buffer_0_valid | (data.input_buffer_1_valid << 1)) &&
        previous_loop_count == data.loop_count &&
        previous_subframes == current_frame_remaining_subframes_) {
      silence_reason = 3;
      break;
    }
  }

  data.output_buffer_write_offset = output_rb.write_offset() / kOutputBytesPerBlock;

  if (output_bytes_written && output_rb.empty()) {
    data.output_buffer_valid = 0;
  } else if (REXCVAR_GET(audio_xma_output_done_when_drained) && !output_bytes_written && output_rb.empty() &&
             !data.IsAnyInputBufferValid() && !current_frame_remaining_subframes_) {
    data.output_buffer_valid = 0;
    if (TraceOn()) {
      REXAPU_INFO("XMA trace: context {} output drained with no input left: output marked done (loop count {})",
                  id(), uint32_t(data.loop_count));
    }
  }

  StoreContextMerged(data, initial_data, context_ptr);
  NoteStored(context_ptr);
  NoteProduction(output_bytes_written != 0, silence_reason, data);
  return true;
}

bool XmaContext::TraceOn() {
  const int32_t trace = REXCVAR_GET(audio_xma_loop_trace);
  if (trace <= 0 || trace_lines_ >= uint32_t(trace)) {
    return false;
  }
  ++trace_lines_;
  return true;
}

void XmaContext::NoteStored(const uint8_t* context_ptr) {
  if (REXCVAR_GET(audio_xma_loop_trace) <= 0) {
    return;
  }
  const XMA_CONTEXT_DATA stored(context_ptr);
  trace_stored_inputs_ = uint8_t(stored.input_buffer_0_valid | (stored.input_buffer_1_valid << 1));
  trace_stored_output_ = stored.output_buffer_valid;
  trace_stored_known_ = true;
}

REXCVAR_DEFINE_BOOL(audio_xma_kick_without_lock, false, "Audio",
                    "XMA: a kick (XMAEnableContext) sets the context's flag without its lock, so the game's audio thread "
                    "does not wait for a decode in progress (blur-nx batch 4). Read at the first kick");
void XmaContext::Enable() {
  static const bool without_lock = REXCVAR_GET(audio_xma_kick_without_lock);
  if (without_lock) {
    set_is_enabled(true);
    return;
  }
  std::lock_guard<std::mutex> lock(lock_);
  set_is_enabled(true);
}

bool XmaContext::Block(bool poll) {
  if (!lock_.try_lock()) {
    if (poll) {
      return false;
    }
    lock_.lock();
  }
  lock_.unlock();
  return true;
}

void XmaContext::Clear() {
  std::lock_guard<std::mutex> lock(lock_);
  REXAPU_NOISY_DEBUG("XmaContext: reset context {}", id());

  auto context_ptr = memory()->TranslateVirtual(guest_ptr());
  XMA_CONTEXT_DATA data(context_ptr);
  if (TraceOn()) {
    REXAPU_INFO("XMA trace: context {} cleared by the game (inputs {}{}, output valid {}, loop count {})", id(),
                uint32_t(data.input_buffer_0_valid), uint32_t(data.input_buffer_1_valid),
                uint32_t(data.output_buffer_valid), uint32_t(data.loop_count));
  }
  ClearLocked(&data);
  data.Store(context_ptr);
  NoteStored(context_ptr);
}

void XmaContext::ClearLocked(XMA_CONTEXT_DATA* data) {
  data->input_buffer_0_valid = 0;
  data->input_buffer_1_valid = 0;
  data->output_buffer_valid = 0;

  data->input_buffer_read_offset = kBitsPerPacketHeader;
  data->output_buffer_read_offset = 0;
  data->output_buffer_write_offset = 0;

  ResetDecoderState();
}

void XmaContext::ResetDecoderState() {
  ResetDumpXma(id());
  codec_rate_ = 0;
  codec_channels_ = 0;
  raw_frame_.fill(0);
  in_silence_ = false;
  current_frame_remaining_subframes_ = 0;
  loop_frame_output_limit_ = 0;
  loop_start_skip_pending_ = false;
  if (xmo_) xmo_->positioned = false;
}

void XmaContext::Disable() {
  std::lock_guard<std::mutex> lock(lock_);
  set_is_enabled(false);
}

void XmaContext::Release() {
  std::lock_guard<std::mutex> lock(lock_);
  assert_true(is_allocated());

  set_is_allocated(false);
  ResetDecoderState();
  auto context_ptr = memory()->TranslateVirtual(guest_ptr());
  if (TraceOn()) {
    const XMA_CONTEXT_DATA data(context_ptr);
    REXAPU_INFO("XMA trace: context {} released by the game (inputs {}{}, output valid {}, loop count {})", id(),
                uint32_t(data.input_buffer_0_valid), uint32_t(data.input_buffer_1_valid),
                uint32_t(data.output_buffer_valid), uint32_t(data.loop_count));
  }
  std::memset(context_ptr, 0, sizeof(XMA_CONTEXT_DATA));
  NoteStored(context_ptr);
}

void XmaContext::SwapInputBuffer(XMA_CONTEXT_DATA* data) {
  if (data->current_buffer == 0) {
    data->input_buffer_0_valid = 0;
  } else {
    data->input_buffer_1_valid = 0;
  }
  data->current_buffer ^= 1;
  data->input_buffer_read_offset = kBitsPerPacketHeader;
}

void XmaContext::UpdateLoopStatus(XMA_CONTEXT_DATA* data) {
  if (data->loop_count == 0 || data->loop_end < kBitsPerPacketHeader) {
    return;
  }

  const uint32_t loop_start = std::max(kBitsPerPacketHeader, data->loop_start);

  if (data->input_buffer_read_offset != data->loop_end) {
    return;
  }

  data->input_buffer_read_offset = loop_start;
  loop_start_skip_pending_ = true;

  if (data->loop_count < 255) {
    data->loop_count--;
  }
}

int XmaContext::GetSampleRate(int id) {
  return kIdToSampleRate[std::min(id, 3)];
}

int16_t XmaContext::GetPacketNumber(size_t size, size_t bit_offset) {
  if (bit_offset < kBitsPerPacketHeader) {
    assert_always();
    return -1;
  }
  if (bit_offset >= (size << 3)) {
    assert_always();
    return -1;
  }
  size_t byte_offset = bit_offset >> 3;
  size_t packet_number = byte_offset / kBytesPerPacket;
  return static_cast<int16_t>(packet_number);
}

uint32_t XmaContext::GetCurrentInputBufferSize(XMA_CONTEXT_DATA* data) {
  return data->GetCurrentInputBufferPacketCount() * kBytesPerPacket;
}

uint8_t* XmaContext::GetCurrentInputBuffer(XMA_CONTEXT_DATA* data) {
  return memory()->TranslatePhysical(data->GetCurrentInputBufferAddress());
}

uint32_t XmaContext::GetAmountOfBitsToRead(uint32_t remaining_stream_bits, uint32_t frame_size) {
  return std::min(remaining_stream_bits, frame_size);
}

const uint8_t* XmaContext::GetNextPacket(XMA_CONTEXT_DATA* data, uint32_t next_packet_index,
                                         uint32_t current_input_packet_count) {
  uint8_t buffer_index = data->current_buffer;
  if (next_packet_index >= current_input_packet_count) {
    buffer_index ^= 1;
    next_packet_index -= current_input_packet_count;
  }

  if (!data->IsInputBufferValid(buffer_index) ||
      next_packet_index >= data->GetInputBufferPacketCount(buffer_index)) {
    return nullptr;
  }

  const uint32_t next_buffer_address = data->GetInputBufferAddress(buffer_index);
  if (!next_buffer_address) {
    REXAPU_ERROR("XmaContext {}: Buffer marked valid but has null pointer!", id());
    return nullptr;
  }

  return memory()->TranslatePhysical(next_buffer_address) + next_packet_index * kBytesPerPacket;
}

uint32_t XmaContext::GetNextPacketReadOffset(uint8_t* buffer, uint32_t next_packet_index,
                                             uint32_t current_input_packet_count) {
  while (next_packet_index < current_input_packet_count) {
    uint8_t* next_packet = buffer + (next_packet_index * kBytesPerPacket);
    const uint32_t packet_frame_offset = xma::GetPacketFrameOffset(next_packet);

    if (packet_frame_offset < kBitsPerPacket) {
      return (next_packet_index * kBitsPerPacket) + packet_frame_offset;
    }
    next_packet_index++;
  }

  return UINT32_MAX;
}

void XmaContext::AdvanceInputPacket(XMA_CONTEXT_DATA* data, uint32_t next_packet_index) {
  for (unsigned buffer = 0; buffer < 2; ++buffer) {
    if (!data->IsCurrentInputBufferValid()) {
      return;
    }
    const uint32_t count = data->GetCurrentInputBufferPacketCount();
    if (!data->GetCurrentInputBufferAddress()) {
      data->error_status = 4;
      return;
    }
    if (next_packet_index < count) {
      const uint32_t offset = GetNextPacketReadOffset(
          GetCurrentInputBuffer(data), next_packet_index, count);
      if (offset != UINT32_MAX) {
        data->input_buffer_read_offset = offset;
        return;
      }
      next_packet_index = 0;
    } else {
      next_packet_index -= count;
    }
    SwapInputBuffer(data);
  }
}

memory::RingBuffer XmaContext::PrepareOutputRingBuffer(XMA_CONTEXT_DATA* data) {
  const uint32_t output_capacity = data->output_buffer_block_count * kOutputBytesPerBlock;
  const uint32_t output_read_offset = data->output_buffer_read_offset * kOutputBytesPerBlock;
  const uint32_t output_write_offset = data->output_buffer_write_offset * kOutputBytesPerBlock;

  if (output_capacity > kOutputMaxSizeBytes) {
    REXAPU_WARN(
        "XmaContext {}: Output buffer exceeds expected size! "
        "(Actual: {} Max: {})",
        id(), output_capacity, kOutputMaxSizeBytes);
  }

  uint8_t* output_buffer = memory()->TranslatePhysical(data->output_buffer_ptr);

  memory::RingBuffer output_rb(output_buffer, output_capacity);
  output_rb.set_read_offset(output_read_offset);
  output_rb.set_write_offset(output_write_offset);
  remaining_subframe_blocks_in_output_buffer_ =
      static_cast<int32_t>(output_rb.write_count()) / kOutputBytesPerBlock;

  return output_rb;
}

kPacketInfo XmaContext::GetPacketInfo(uint8_t* packet, uint32_t frame_offset) {
  kPacketInfo packet_info = {};

  const uint32_t first_frame_offset = xma::GetPacketFrameOffset(packet);
  BitStream stream(packet, kBitsPerPacket);
  stream.SetOffset(first_frame_offset);

  if (frame_offset < first_frame_offset) {
    packet_info.current_frame_ = 0;
    packet_info.current_frame_size_ = first_frame_offset - frame_offset;
  }

  bool terminated = false;
  while (true) {
    if (stream.BitsRemaining() < kBitsPerFrameHeader) {
      if (stream.BitsRemaining() &&
          (!xma::IsPacketXma2Type(packet) ||
           packet_info.frame_count_ < xma::GetPacketFrameCount(packet))) {
        if (stream.offset_bits() == frame_offset) {
          packet_info.current_frame_ = packet_info.frame_count_;
        }
        packet_info.frame_count_++;
      }
      break;
    }

    const uint64_t frame_size = stream.Peek(kBitsPerFrameHeader);
    if (frame_size == 0 || frame_size == xma::kMaxFrameLength) {
      terminated = true;
      break;
    }

    if (stream.offset_bits() == frame_offset) {
      packet_info.current_frame_ = packet_info.frame_count_;
      packet_info.current_frame_size_ = static_cast<uint32_t>(frame_size);
    }

    packet_info.frame_count_++;

    if (frame_size > stream.BitsRemaining()) {
      break;
    }

    stream.Advance(frame_size - 1);

    if (stream.Read(1) == 0) {
      terminated = true;
      break;
    }
  }

  if (!terminated && xma::IsPacketXma2Type(packet)) {
    const uint8_t xma2_frame_count = xma::GetPacketFrameCount(packet);
    if (xma2_frame_count > packet_info.frame_count_) {
      if (packet_info.current_frame_size_ == 0) {
        packet_info.current_frame_ = packet_info.frame_count_;
      }
      packet_info.frame_count_ = xma2_frame_count;
    }
  }
  return packet_info;
}

void XmaContext::StoreContextMerged(const XMA_CONTEXT_DATA& data,
                                    const XMA_CONTEXT_DATA& initial_data, uint8_t* context_ptr) {
  if (ContextWordUpdates()) {
    PublishDecodeProgress(context_ptr, initial_data, data);
    return;
  }
  XMA_CONTEXT_DATA fresh(context_ptr);

  static const bool loop_count_guest_kept = REXCVAR_GET(xma_loop_count_guest_kept);
  if (!loop_count_guest_kept || data.loop_count != initial_data.loop_count)
    fresh.loop_count = data.loop_count;
  fresh.output_buffer_write_offset = data.output_buffer_write_offset;
  if (initial_data.input_buffer_0_valid && !data.input_buffer_0_valid) {
    fresh.input_buffer_0_valid = 0;
  }
  if (initial_data.input_buffer_1_valid && !data.input_buffer_1_valid) {
    fresh.input_buffer_1_valid = 0;
  }

  if (initial_data.output_buffer_valid && !data.output_buffer_valid) {
    fresh.output_buffer_valid = 0;
  }

  fresh.input_buffer_read_offset = data.input_buffer_read_offset;
  fresh.error_status = data.error_status;
  fresh.current_buffer = data.current_buffer;

  fresh.Store(context_ptr);
}

uint32_t XmaContext::Consume(memory::RingBuffer* output_rb, const XMA_CONTEXT_DATA* data) {
  if (!current_frame_remaining_subframes_) {
    return 0;
  }

  if (loop_frame_output_limit_ > 0) {
    const uint8_t total_subframes = (kBytesPerFrameChannel / kOutputBytesPerBlock)
                                    << data->is_stereo;
    const uint8_t consumed = total_subframes - current_frame_remaining_subframes_;
    if (consumed >= loop_frame_output_limit_) {
      remaining_subframe_blocks_in_output_buffer_ -= data->output_buffer_padding;
      current_frame_remaining_subframes_ = 0;
      loop_frame_output_limit_ = 0;
      return 0;
    }
  }

  const uint8_t effective_sdc = std::max(static_cast<uint32_t>(1), data->subframe_decode_count);
  int8_t subframes_to_write = std::min(static_cast<int8_t>(current_frame_remaining_subframes_),
                                       static_cast<int8_t>(effective_sdc));

  if (loop_frame_output_limit_ > 0) {
    const uint8_t total_subframes = (kBytesPerFrameChannel / kOutputBytesPerBlock)
                                    << data->is_stereo;
    const uint8_t consumed = total_subframes - current_frame_remaining_subframes_;
    const int8_t remaining_until_limit = static_cast<int8_t>(loop_frame_output_limit_ - consumed);
    if (subframes_to_write > remaining_until_limit) {
      subframes_to_write = remaining_until_limit;
    }
  }

  if (remaining_subframe_blocks_in_output_buffer_ < subframes_to_write ||
      output_rb->write_count() < uint32_t(subframes_to_write) * kOutputBytesPerBlock) {
    return 0;
  }

  const int8_t raw_frame_read_offset =
      ((kBytesPerFrameChannel / kOutputBytesPerBlock) << data->is_stereo) -
      current_frame_remaining_subframes_;

  const uint32_t written = static_cast<uint32_t>(output_rb->Write(
      raw_frame_.data() + (kOutputBytesPerBlock * raw_frame_read_offset),
      subframes_to_write * kOutputBytesPerBlock));
  DumpXma(id(), 1, GetSampleRate(data->sample_rate), data->is_stereo ? 2 : 1,
            raw_frame_.data() + (kOutputBytesPerBlock * raw_frame_read_offset), written);

  const int8_t headroom = (current_frame_remaining_subframes_ - subframes_to_write == 0)
                              ? data->output_buffer_padding
                              : 0;

  remaining_subframe_blocks_in_output_buffer_ -= subframes_to_write + headroom;
  current_frame_remaining_subframes_ -= subframes_to_write;
  return written;
}

int XmaContext::PrepareDecoder(int sample_rate, bool is_two_channel) {
  sample_rate = GetSampleRate(sample_rate);

  const int channels = is_two_channel ? 2 : 1;
  if (codec_rate_ != sample_rate || codec_channels_ != channels) {
    REXAPU_NOISY_DEBUG("XmaContext {}: Codec reinit: rate {} -> {}, channels {} -> {}", id(), codec_rate_,
                       sample_rate, codec_channels_, channels);
    codec_rate_ = sample_rate;
    codec_channels_ = channels;
    codec_stale_ = true;
    static const bool lazy = REXCVAR_GET(banjo_xma_frame_cache) && REXCVAR_GET(banjo_xma_codec_lazy_open);
    if (!lazy && !OpenCodec()) return -1;
    return 1;
  }
  return 0;
}

bool XmaContext::OpenCodec() {
  if (!codec_stale_) return true;
  avcodec_free_context(&av_context_);
  av_context_ = avcodec_alloc_context3(av_codec_);
  if (!av_context_) {
    REXAPU_ERROR("XmaContext {}: Couldn't allocate context", id());
    codec_rate_ = codec_channels_ = 0;
    return false;
  }
  av_context_->sample_rate = codec_rate_;
  av_context_->channels = codec_channels_;
  av_context_->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
  if (avcodec_open2(av_context_, av_codec_, NULL) < 0) {
    REXAPU_ERROR("XmaContext: Failed to reopen FFmpeg context");
    codec_rate_ = codec_channels_ = 0;
    return false;
  }
  codec_stale_ = false;
  Cache().opens.fetch_add(1, std::memory_order_relaxed);
  return true;
}

void XmaContext::PreparePacket(uint32_t frame_size, uint32_t frame_padding) {
  av_packet_->data = xma_frame_.data();
  av_packet_->size = static_cast<int>(1 + ((frame_padding + frame_size) / 8) +
                                      (((frame_padding + frame_size) % 8) ? 1 : 0));

  auto padding_end = av_packet_->size * 8 - (8 + frame_padding + frame_size);
  assert_true(padding_end < 8);
  xma_frame_[0] = ((frame_padding & 7) << 5) | ((padding_end & 7) << 2);
}

bool XmaContext::DecodePacket(AVCodecContext* av_context, const AVPacket* av_packet,
                              AVFrame*& av_frame) {
  if (av_frame->buf[0] || av_frame->nb_side_data || av_frame->side_data || av_frame->extended_buf ||
      av_frame->nb_extended_buf || av_frame->private_ref || av_frame->extended_data != av_frame->data) [[unlikely]] {
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
      const uint32_t* w = reinterpret_cast<const uint32_t*>(av_frame);
      std::string words;
      for (size_t i = 0; i < sizeof(AVFrame) / 4 && i < 128; ++i) words += fmt::format("{:08X} ", w[i]);
      REXAPU_ERROR("XmaContext {}: its FFmpeg frame was written by something else between decodes (buf[0] {}, "
                   "side data {} x{}, extended buf {} x{}, private ref {}, extended data {} for {}); a fresh frame "
                   "decodes. Its words: {}",
                   id(), fmt::ptr(av_frame->buf[0]), fmt::ptr(av_frame->side_data), av_frame->nb_side_data,
                   fmt::ptr(av_frame->extended_buf), av_frame->nb_extended_buf, fmt::ptr(av_frame->private_ref),
                   fmt::ptr(av_frame->extended_data), fmt::ptr(av_frame->data), words);
    }
    AVFrame* fresh = av_frame_alloc();
    if (!fresh) return false;
    av_frame = fresh;
  }
  auto ret = avcodec_send_packet(av_context, av_packet);
  if (ret < 0) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(ret, errbuf, sizeof(errbuf));
    REXAPU_ERROR("XmaContext {}: Error sending packet for decoding: {} ({})", id(), errbuf, ret);
    return false;
  }
  ret = avcodec_receive_frame(av_context, av_frame);

  if (ret == AVERROR(EAGAIN)) {
    return false;
  }
  if (ret < 0) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(ret, errbuf, sizeof(errbuf));
    REXAPU_ERROR("XmaContext {}: Error during decoding: {} ({})", id(), errbuf, ret);
    return false;
  }
  return true;
}

void XmaContext::Decode(XMA_CONTEXT_DATA* data) {
  SCOPE_profile_cpu_f("apu");

  if (!data->IsAnyInputBufferValid()) {
    return;
  }

  if (current_frame_remaining_subframes_ > 0) {
    return;
  }

  if (!data->IsCurrentInputBufferValid()) {
    SwapInputBuffer(data);
    if (!data->IsCurrentInputBufferValid()) {
      return;
    }
  }

  uint8_t* current_input_buffer = GetCurrentInputBuffer(data);

  bool input_second_half = false;

  bool is_loop_end_frame = false;
  if (data->loop_count > 0 && data->loop_end >= kBitsPerPacketHeader) {
    is_loop_end_frame = (data->input_buffer_read_offset == data->loop_end);
  }

  if (!data->output_buffer_block_count) {
    REXAPU_ERROR("XmaContext {}: Error - Received 0 for output_buffer_block_count!", id());
    return;
  }

  if (data->input_buffer_read_offset < kBitsPerPacketHeader) {
    data->input_buffer_read_offset = kBitsPerPacketHeader;
  }

  const uint32_t current_input_size = GetCurrentInputBufferSize(data);
  const uint32_t current_input_packet_count = current_input_size / kBytesPerPacket;

  static const bool past_end_swaps = REXCVAR_GET(xma_offset_past_end_swaps);
  if (past_end_swaps && data->input_buffer_read_offset >= size_t{current_input_size} * 8) {
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
      REXAPU_WARN("XmaContext {}: read offset {} at or past the end of input buffer {} ({} bytes): on to the other one", id(),
                  static_cast<uint32_t>(data->input_buffer_read_offset), static_cast<uint32_t>(data->current_buffer),
                  current_input_size);
    }
    SwapInputBuffer(data);
    return;
  }

  const int16_t packet_index = GetPacketNumber(current_input_size, data->input_buffer_read_offset);

  if (packet_index == -1) {
    REXAPU_ERROR("XmaContext {}: Invalid packet index. Input read offset: {}", id(),
                 static_cast<uint32_t>(data->input_buffer_read_offset));
    data->error_status = 4;
    return;
  }

  uint8_t* packet = current_input_buffer + (packet_index * kBytesPerPacket);
  const uint32_t packet_first_frame_offset = xma::GetPacketFrameOffset(packet);
  uint32_t relative_offset = data->input_buffer_read_offset % kBitsPerPacket;

  if (relative_offset < packet_first_frame_offset) {
    data->input_buffer_read_offset = (packet_index * kBitsPerPacket) + packet_first_frame_offset;
    relative_offset = packet_first_frame_offset;
  }

  const uint8_t skip_count = xma::GetPacketSkipCount(packet);

  if (skip_count == 0xFF) {
    if (LoopWholeBuffer(data, packet_index + 1, current_input_packet_count)) {
      return;
    }
    AdvanceInputPacket(data, packet_index + 1);
    return;
  }

  kPacketInfo packet_info = GetPacketInfo(packet, relative_offset);
  const uint32_t packet_to_skip = skip_count + 1;
  const uint32_t next_packet_index = packet_index + packet_to_skip;

  if (packet_info.current_frame_size_ == 0) {
    const uint8_t* next_packet = GetNextPacket(data, next_packet_index, current_input_packet_count);
    if (!next_packet) {
      if (kBitsPerPacket - relative_offset < kBitsPerFrameHeader &&
          next_packet_index >= current_input_packet_count &&
          !data->IsInputBufferValid(data->current_buffer ^ 1)) {
        return;
      }
      SwapInputBuffer(data);
      return;
    }
    std::memcpy(input_buffer_.data(), packet + kBytesPerPacketHeader, kBytesPerPacketData);
    std::memcpy(input_buffer_.data() + kBytesPerPacketData, next_packet + kBytesPerPacketHeader,
                kBytesPerPacketData);
    input_second_half = true;

    BitStream combined(input_buffer_.data(), (kBitsPerPacket - kBitsPerPacketHeader) * 2);
    combined.SetOffset(relative_offset - kBitsPerPacketHeader);

    uint64_t frame_size = combined.Peek(kBitsPerFrameHeader);
    if (frame_size == 0 || frame_size == xma::kMaxFrameLength) {
      if (frame_size == xma::kMaxFrameLength &&
          kBitsPerPacket - relative_offset >= kBitsPerFrameHeader) {
        data->error_status = 4;
        return;
      }
      if (!LoopWholeBuffer(data, next_packet_index, current_input_packet_count)) {
        AdvanceInputPacket(data, next_packet_index);
      }
      return;
    }
    packet_info.current_frame_size_ = static_cast<uint32_t>(frame_size);
  }

  BitStream stream(current_input_buffer, (packet_index + 1) * kBitsPerPacket);
  stream.SetOffset(data->input_buffer_read_offset);

  const uint64_t bits_to_copy = GetAmountOfBitsToRead(static_cast<uint32_t>(stream.BitsRemaining()),
                                                      packet_info.current_frame_size_);

  if (bits_to_copy == 0) {
    REXAPU_ERROR("XmaContext {}: There are no bits to copy!", id());
    if (!LoopWholeBuffer(data, next_packet_index, current_input_packet_count)) {
      AdvanceInputPacket(data, next_packet_index);
    }
    return;
  }

  if (packet_info.isLastFrameInPacket()) {
    if (stream.BitsRemaining() < packet_info.current_frame_size_) {
      const uint8_t* next_packet =
          GetNextPacket(data, next_packet_index, current_input_packet_count);
      if (!next_packet) {
        if (next_packet_index >= current_input_packet_count &&
            !data->IsInputBufferValid(data->current_buffer ^ 1)) {
          return;
        }
        data->error_status = 4;
        return;
      }
      std::memcpy(input_buffer_.data() + kBytesPerPacketData, next_packet + kBytesPerPacketHeader,
                  kBytesPerPacketData);
      input_second_half = true;
    }
  }

  std::memcpy(input_buffer_.data(), packet + kBytesPerPacketHeader, kBytesPerPacketData);
  if (!input_second_half)
    std::memset(input_buffer_.data() + kBytesPerPacketData, 0, kBytesPerPacketData);

  stream = BitStream(input_buffer_.data(), (kBitsPerPacket - kBitsPerPacketHeader) * 2);
  stream.SetOffset(relative_offset - kBitsPerPacketHeader);

  {
    const uint32_t frame_bits = ((relative_offset - kBitsPerPacketHeader) & 7) + packet_info.current_frame_size_;
    const size_t data_bytes = (frame_bits + 7) / 8;
    const size_t head = std::min<size_t>(data_bytes, 8);
    std::memset(xma_frame_.data() + 1, 0, head);
    const size_t tail_begin = 1 + (data_bytes > 8 ? data_bytes - 8 : 0);
    const size_t tail_end = std::min<size_t>(xma_frame_.size(), 1 + data_bytes + AV_INPUT_BUFFER_PADDING_SIZE);
    if (tail_end > tail_begin) std::memset(xma_frame_.data() + tail_begin, 0, tail_end - tail_begin);
  }

  const uint32_t padding_start =
      static_cast<uint8_t>(stream.Copy(xma_frame_.data() + 1, packet_info.current_frame_size_));

  bool decoded = false;
  if (DecodeXmoFrame(packet, relative_offset, bool(data->is_stereo)) > 0) {
    decoded = true;
  } else {
  const int prepared = PrepareDecoder(data->sample_rate, bool(data->is_stereo));
  if (prepared < 0) {
    data->error_status = 4;
    return;
  }
  PreparePacket(packet_info.current_frame_size_, padding_start);
  decoded = DecodeFrame(prepared, GetSampleRate(data->sample_rate), bool(data->is_stereo));
  if (codec_open_failed_) {
    codec_open_failed_ = false;
    data->error_status = 4;
    return;
  }
  }
  if (decoded) {
    DumpXma(id(), 0, GetSampleRate(data->sample_rate), data->is_stereo ? 2 : 1, raw_frame_.data(),
              size_t(kBytesPerFrameChannel) << data->is_stereo);

    current_frame_remaining_subframes_ = 4 << data->is_stereo;
    loop_frame_output_limit_ =
        is_loop_end_frame ? static_cast<uint8_t>((data->loop_subframe_end + 1) << data->is_stereo)
                          : 0;
    const uint8_t decoded_start_skip =
        loop_start_skip_pending_ ? static_cast<uint8_t>(data->loop_subframe_skip << data->is_stereo)
                                 : 0;
    loop_start_skip_pending_ = false;
    current_frame_remaining_subframes_ -=
        std::min(decoded_start_skip, current_frame_remaining_subframes_);
  }

  if (const int32_t trace = REXCVAR_GET(audio_xma_loop_trace); trace > 0 && trace_lines_ < uint32_t(trace)) {
    const uint32_t offset = data->input_buffer_read_offset;
    trace_same_offset_ = offset == trace_last_offset_ ? trace_same_offset_ + 1 : 0;
    trace_last_offset_ = offset;
    if (is_loop_end_frame || trace_same_offset_ == 4) {
      ++trace_lines_;
      REXAPU_INFO(
          "XMA trace: context {} {} at bit {} (packet {} of {}, buffer {}, valid {}{}): loop start {} end {} count {} "
          "subframe end {} skip {}; frame {} bits, last in packet {}; {} Hz {}; output blocks {} read {} write {}",
          id(), is_loop_end_frame ? "loop end" : "same frame 5 times", offset, packet_index,
          current_input_packet_count, uint32_t(data->current_buffer), uint32_t(data->input_buffer_0_valid),
          uint32_t(data->input_buffer_1_valid), uint32_t(data->loop_start), uint32_t(data->loop_end),
          uint32_t(data->loop_count), uint32_t(data->loop_subframe_end), uint32_t(data->loop_subframe_skip),
          packet_info.current_frame_size_, packet_info.isLastFrameInPacket(), GetSampleRate(data->sample_rate),
          data->is_stereo ? "stereo" : "mono", uint32_t(data->output_buffer_block_count),
          uint32_t(data->output_buffer_read_offset), uint32_t(data->output_buffer_write_offset));
    }
  }

  if (is_loop_end_frame) {
    UpdateLoopStatus(data);
    return;
  }

  const uint32_t next_bit =
      data->input_buffer_read_offset + static_cast<uint32_t>(bits_to_copy);
  const uint32_t packet_end_bit = (static_cast<uint32_t>(packet_index) + 1) * kBitsPerPacket;
  if (!packet_info.isLastFrameInPacket() && next_bit < packet_end_bit) {
    data->input_buffer_read_offset = next_bit;
    return;
  }

  if (LoopWholeBuffer(data, next_packet_index, current_input_packet_count)) {
    return;
  }
  AdvanceInputPacket(data, next_packet_index);
}

bool XmaContext::LoopWholeBuffer(XMA_CONTEXT_DATA* data, uint32_t next_packet_index,
                                 uint32_t current_input_packet_count) {
  if (next_packet_index < current_input_packet_count || data->IsInputBufferValid(data->current_buffer ^ 1)) {
    return false;
  }
  if (data->loop_count == 0 || data->loop_end >= kBitsPerPacketHeader ||
      !REXCVAR_GET(audio_xma_whole_buffer_loop)) {
    if (TraceOn()) {
      REXAPU_INFO("XMA trace: context {} input ends ({} packets, buffer {}; loop start {} end {} count {}): released",
                  id(), current_input_packet_count, uint32_t(data->current_buffer), uint32_t(data->loop_start),
                  uint32_t(data->loop_end), uint32_t(data->loop_count));
    }
    return false;
  }
  uint32_t start = GetNextPacketReadOffset(GetCurrentInputBuffer(data), 0, current_input_packet_count);
  if (start == UINT32_MAX) {
    return false;
  }
  if (data->loop_start >= start && data->loop_start < current_input_packet_count * kBitsPerPacket) {
    start = data->loop_start;
  }
  data->input_buffer_read_offset = start;
  loop_start_skip_pending_ = true;
  if (data->loop_count < 255) {
    data->loop_count--;
  }
  if (const int32_t trace = REXCVAR_GET(audio_xma_loop_trace); trace > 0 && trace_lines_ < uint32_t(trace)) {
    ++trace_lines_;
    REXAPU_INFO("XMA trace: context {} loops its whole buffer ({} packets): back to bit {}, count {}", id(),
                current_input_packet_count, start, uint32_t(data->loop_count));
  }
  return true;
}

void XmaContext::ConvertFrame(const uint8_t** samples, bool is_two_channel,
                              uint8_t* output_buffer) {
  constexpr float scale = (1 << 15) - 1;
  auto out = reinterpret_cast<int16_t*>(output_buffer);

#if REX_ARCH_AMD64
  static_assert(kSamplesPerFrame % 8 == 0);
  const auto in_channel_0 = reinterpret_cast<const float*>(samples[0]);
  const __m128 scale_mm = _mm_set1_ps(scale);
  if (is_two_channel) {
    const auto in_channel_1 = reinterpret_cast<const float*>(samples[1]);
    const __m128i shufmask = _mm_set_epi8(14, 15, 6, 7, 12, 13, 4, 5, 10, 11, 2, 3, 8, 9, 0, 1);
    for (uint32_t i = 0; i < kSamplesPerFrame; i += 4) {
      __m128 in_mm0 = _mm_loadu_ps(&in_channel_0[i]);
      __m128 in_mm1 = _mm_loadu_ps(&in_channel_1[i]);
      in_mm0 = _mm_mul_ps(in_mm0, scale_mm);
      in_mm1 = _mm_mul_ps(in_mm1, scale_mm);
      __m128i out_mm0 = _mm_cvtps_epi32(in_mm0);
      __m128i out_mm1 = _mm_cvtps_epi32(in_mm1);
      __m128i out_mm = _mm_packs_epi32(out_mm0, out_mm1);
      out_mm = _mm_shuffle_epi8(out_mm, shufmask);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(&out[i * 2]), out_mm);
    }
  } else {
    const __m128i shufmask = _mm_set_epi8(14, 15, 12, 13, 10, 11, 8, 9, 6, 7, 4, 5, 2, 3, 0, 1);
    for (uint32_t i = 0; i < kSamplesPerFrame; i += 8) {
      __m128 in_mm0 = _mm_loadu_ps(&in_channel_0[i]);
      __m128 in_mm1 = _mm_loadu_ps(&in_channel_0[i + 4]);
      in_mm0 = _mm_mul_ps(in_mm0, scale_mm);
      in_mm1 = _mm_mul_ps(in_mm1, scale_mm);
      __m128i out_mm0 = _mm_cvtps_epi32(in_mm0);
      __m128i out_mm1 = _mm_cvtps_epi32(in_mm1);
      __m128i out_mm = _mm_packs_epi32(out_mm0, out_mm1);
      out_mm = _mm_shuffle_epi8(out_mm, shufmask);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(&out[i]), out_mm);
    }
  }
#elif defined(__aarch64__)
  static_assert(kSamplesPerFrame % 4 == 0);
  const float32x4_t lo = vdupq_n_f32(-1.0f);
  const float32x4_t hi = vdupq_n_f32(1.0f);
  const float32x4_t scale_v = vdupq_n_f32(scale);
  const auto convert4 = [&](const float* in) {
    float32x4_t x = vld1q_f32(in);
    x = vbslq_f32(vcgtq_f32(x, lo), x, lo);
    x = vbslq_f32(vcltq_f32(x, hi), x, hi);
    return vmovn_s32(vcvtq_s32_f32(vmulq_f32(x, scale_v)));
  };
  const auto in_channel_0 = reinterpret_cast<const float*>(samples[0]);
  if (is_two_channel) {
    const auto in_channel_1 = reinterpret_cast<const float*>(samples[1]);
    for (uint32_t i = 0; i < kSamplesPerFrame; i += 4) {
      const int16x4x2_t z = vzip_s16(convert4(&in_channel_0[i]), convert4(&in_channel_1[i]));
      const int16x8_t both = vcombine_s16(z.val[0], z.val[1]);
      vst1q_u8(reinterpret_cast<uint8_t*>(&out[i * 2]), vrev16q_u8(vreinterpretq_u8_s16(both)));
    }
  } else {
    for (uint32_t i = 0; i < kSamplesPerFrame; i += 4) {
      vst1_u8(reinterpret_cast<uint8_t*>(&out[i]),
              vrev16_u8(vreinterpret_u8_s16(convert4(&in_channel_0[i]))));
    }
  }
#else
  uint32_t o = 0;
  for (uint32_t i = 0; i < kSamplesPerFrame; i++) {
    for (uint32_t j = 0; j <= uint32_t(is_two_channel); j++) {
      auto in = reinterpret_cast<const float*>(samples[j]);

      float scaled_sample = rex::clamp_float(in[i], -1.0f, 1.0f) * scale;

      auto sample = static_cast<int16_t>(scaled_sample);
      out[o++] = rex::byte_swap(sample);
    }
  }
#endif
}

}
