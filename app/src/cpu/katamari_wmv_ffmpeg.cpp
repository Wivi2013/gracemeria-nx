#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>
#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if RENUT_NXVIDEO
#include <switch.h>

#include "nxvideo.h"
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
}

REXCVAR_DEFINE_INT32(katamari_wmv_ffmpeg, 1, "Katamari/Media",
                     "The movies' WMV3 video: 0 the game's decoder (guest code), 1 FFmpeg on the host, 2 both, compared "
                     "([wmv] log lines; the game's picture is shown)")
    .range(0, 2);
REXCVAR_DEFINE_INT32(katamari_movie_nvdec, 1, "Katamari/Media",
                     "The movies on the Switch's hardware decoder (NVDEC, through nxvideo): 0 none (software), 1 the "
                     "H.265 movies the installer made, 2 the game's WMV3 movies too")
    .range(0, 2);
REXCVAR_DEFINE_INT32(katamari_movie_decode_priority, 0x2C, "Katamari/Media",
                     "The thread's priority while it waits for an H.265 frame on NVDEC (0x1C-0x3B, lower runs first; "
                     "the game's threads 0x3B, the audio threads 0x2A-0x2D); 0 = the thread's own")
    .range(0, 0x3B);
REXCVAR_DEFINE_BOOL(katamari_movie_max_clock, true, "Katamari/Media",
                    "While an H.265 movie plays on NVDEC: NVDEC at the clock nvtegra's DFS starts from (its maximum) "
                    "and the VIC at its maximum. false: DFS's own clock (it slows the movies down in this game)");
REXCVAR_DEFINE_BOOL(katamari_movie_vic_copy, true, "Katamari/Media",
                    "H.265 movies on NVDEC: the picture copied out of NVDEC's surface by the VIC into an aligned NV12 "
                    "picture, the same bytes as the CPU's copy (false: FFmpeg's own picture, copied by the CPU: 18 ms a "
                    "frame in the game)");
REXCVAR_DEFINE_BOOL(katamari_movie_verify, false, "Katamari/Media",
                    "H.265 movies on NVDEC: every 30th VIC picture compared with FFmpeg's CPU copy of it (the log's "
                    "nxvideo line; each comparison costs a CPU copy, about 18 ms: a test, not for playing)");
REXCVAR_DEFINE_STRING(katamari_movie_verify_dump, "", "Katamari/Media",
                      "With katamari_movie_verify: a folder the first compared pair of pictures is written to "
                      "(I420), e.g. sdmc:/switch/renut-nx/logs");

REX_EXTERN(__imp__sub_82594988);
REX_EXTERN(__imp__sub_825949E8);
REX_EXTERN(__imp__sub_82594880);
REX_EXTERN(__imp__sub_825948D8);
REX_EXTERN(__imp__sub_825945C0);
REX_EXTERN(__imp__sub_82565A90);
REX_EXTERN(__imp__sub_825944E8);

namespace {

uint32_t Ld32(const uint8_t *base, uint32_t va) {
  uint32_t v;
  std::memcpy(&v, base + va, 4);
  return __builtin_bswap32(v);
}
uint16_t Ld16(const uint8_t *base, uint32_t va) {
  uint16_t v;
  std::memcpy(&v, base + va, 2);
  return __builtin_bswap16(v);
}
uint64_t Ld64(const uint8_t *base, uint32_t va) {
  uint64_t v;
  std::memcpy(&v, base + va, 8);
  return __builtin_bswap64(v);
}
void St32(uint8_t *base, uint32_t va, uint32_t v) {
  if (!va)
    return;
  v = __builtin_bswap32(v);
  std::memcpy(base + va, &v, 4);
  rex::memory::MarkStoreCardsAt(base, va, 4);
}
void St64(uint8_t *base, uint32_t va, uint64_t v) {
  if (!va)
    return;
  v = __builtin_bswap64(v);
  std::memcpy(base + va, &v, 8);
  rex::memory::MarkStoreCardsAt(base, va, 8);
}

constexpr uint32_t kV = 32;
constexpr uint32_t kWidth = 32;
constexpr uint32_t kHeight = 36;
constexpr uint32_t kPts = 72;
constexpr uint32_t kSequence = 84;
constexpr uint32_t kSequenceLen = 88;
constexpr uint32_t kFrameSize = 108;
constexpr uint32_t kStatusOk = 0, kStatusNoMoreOutput = 9;

struct Movie {
  std::mutex mutex;
  AVCodecContext *avctx = nullptr;
  AVPacket *packet = nullptr;
  AVFrame *frame = nullptr;
  bool have = false;
  std::vector<uint8_t> bytes;
  std::vector<uint8_t> captured;
  uint64_t frames = 0, decoded = 0, failed = 0, damaged = 0, compared = 0;
  double decode_ms = 0.0, copy_ms = 0.0;
  double nxv_ms = 0.0;
  uint64_t timed = 0;
  std::chrono::steady_clock::time_point since{};
  uint32_t width = 0, height = 0;
  bool checked = false;
  bool hevc = false;
  bool nxv_used = false;
#if RENUT_NXVIDEO
  NxvDecoder *nxv = nullptr;
  NxvPicture pic{};
#endif
};

bool LooksHevc(const std::vector<uint8_t> &b) {
  size_t i = 0;
  if (b.size() >= 6 && b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1)
    i = 4;
  else if (b.size() >= 5 && b[0] == 0 && b[1] == 0 && b[2] == 1)
    i = 3;
  else
    return false;
  const uint8_t type = (b[i] >> 1) & 0x3F;
  return (b[i] & 0x80) == 0 && type >= 32 && type <= 35 && b[i + 1] == 1;
}

std::mutex g_movies_mutex;
std::unordered_map<uint32_t, Movie *> g_movies;

Movie &MovieFor(uint32_t c) {
  std::lock_guard lock(g_movies_mutex);
  Movie *&m = g_movies[c];
  if (!m)
    m = new Movie();
  return *m;
}

void CloseDecoder(Movie &m) {
#if RENUT_NXVIDEO
  if (m.nxv)
    nxv_close(m.nxv);
  m.nxv = nullptr;
#endif
  m.checked = m.hevc = m.nxv_used = false;
  if (m.frame)
    av_frame_free(&m.frame);
  if (m.packet)
    av_packet_free(&m.packet);
  if (m.avctx)
    avcodec_free_context(&m.avctx);
  m.have = false;
}

bool OpenDecoder(Movie &m, const uint8_t *base, uint32_t v) {
  if (m.avctx)
    return true;
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_WMV3);
  if (!codec) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true))
      REXLOG_WARN("[wmv] FFmpeg has no WMV3 decoder in this build: the game's decoder plays the movies");
    return false;
  }
  m.avctx = avcodec_alloc_context3(codec);
  m.width = Ld32(base, v + kWidth);
  m.height = Ld32(base, v + kHeight);
  m.avctx->width = int(m.width);
  m.avctx->height = int(m.height);
  m.avctx->coded_width = int(m.width);
  m.avctx->coded_height = int(m.height);
  m.avctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
  m.avctx->thread_count = 1;
  const uint32_t seq = Ld32(base, v + kSequence), seq_len = Ld16(base, v + kSequenceLen);
  if (seq && seq_len && seq_len < 64) {
    m.avctx->extradata = static_cast<uint8_t *>(av_mallocz(seq_len + AV_INPUT_BUFFER_PADDING_SIZE));
    std::memcpy(m.avctx->extradata, base + seq, seq_len);
    m.avctx->extradata_size = int(seq_len);
  }
  if (avcodec_open2(m.avctx, codec, nullptr) < 0) {
    REXLOG_WARN("[wmv] FFmpeg's WMV3 decoder did not open ({}x{}, sequence header of {} bytes)", m.width, m.height,
                seq_len);
    avcodec_free_context(&m.avctx);
    return false;
  }
  m.packet = av_packet_alloc();
  m.frame = av_frame_alloc();
  std::string hex;
  for (uint32_t i = 0; i < seq_len && i < 8; ++i)
    hex += fmt::format("{:02X} ", base[seq + i]);
  REXLOG_INFO("[wmv] FFmpeg's WMV3 decoder for a {}x{} movie (sequence header {}; katamari_wmv_ffmpeg {})", m.width,
              m.height, hex, REXCVAR_GET(katamari_wmv_ffmpeg));
  return true;
}

bool NxvDecode(Movie &m, const uint8_t *base, uint32_t v, const std::vector<uint8_t> &bytes) {
  if (!m.checked) {
    m.checked = true;
    m.hevc = LooksHevc(bytes);
    const int nvdec = REXCVAR_GET(katamari_movie_nvdec);
    m.nxv_used = m.hevc || nvdec >= 2;
#if RENUT_NXVIDEO
    if (m.nxv_used) {
      m.width = Ld32(base, v + kWidth);
      m.height = Ld32(base, v + kHeight);
      const uint32_t seq = Ld32(base, v + kSequence), seq_len = Ld16(base, v + kSequenceLen);
      const bool wmv3 = !m.hevc;
      char why[160] = {};
      nxv_options(REXCVAR_GET(katamari_movie_max_clock) ? 1 : 0, REXCVAR_GET(katamari_movie_vic_copy) ? 1 : 0,
                  REXCVAR_GET(katamari_movie_verify) ? 1 : 0, REXCVAR_GET(katamari_movie_verify_dump).c_str());
      m.nxv = nxv_open(m.hevc ? NXV_HEVC : NXV_WMV3, wmv3 && seq && seq_len < 64 ? base + seq : nullptr,
                       wmv3 ? int(seq_len) : 0, int(m.width), int(m.height), m.hevc ? nvdec >= 1 : 1, why, sizeof(why));
      REXLOG_INFO("[wmv] {}: {}", m.hevc ? "an H.265 movie" : "a WMV3 movie on nxvideo", m.nxv ? why : "did not open");
      if (!m.nxv && !m.hevc)
        m.nxv_used = false;
    }
#else
    if (m.hevc)
      REXLOG_WARN("[wmv] an H.265 movie, and this build has no H.265 decoder (nxvideo is the Switch's): not shown");
    m.nxv_used = m.hevc;
#endif
  }
  if (!m.nxv_used)
    return false;
#if RENUT_NXVIDEO
  const int boost = REXCVAR_GET(katamari_movie_decode_priority);
  s32 own = 0;
  const bool raised = boost > 0 && R_SUCCEEDED(svcGetThreadPriority(&own, CUR_THREAD_HANDLE)) && own > boost &&
                      R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, u32(boost)));
  const auto t0 = std::chrono::steady_clock::now();
  const int r = m.nxv ? nxv_decode(m.nxv, bytes.data(), int(bytes.size()), &m.pic) : -1;
  m.nxv_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (raised)
    svcSetThreadPriority(CUR_THREAD_HANDLE, u32(own));
  m.have = r == 1;
#else
  m.have = false;
#endif
  if (m.have)
    ++m.decoded;
  else if (++m.failed <= 8)
    REXLOG_WARN("[wmv] nxvideo gave no picture for frame {} ({} bytes)", m.frames, bytes.size());
  return true;
}

void Decode(Movie &m, const uint8_t *base, uint32_t v, const std::vector<uint8_t> &bytes) {
  m.have = false;
  ++m.frames;
  if (!bytes.empty() && NxvDecode(m, base, v, bytes))
    return;
  if (bytes.empty() || !OpenDecoder(m, base, v)) {
    ++m.failed;
    return;
  }
  av_packet_unref(m.packet);
  if (av_new_packet(m.packet, int(bytes.size())) < 0)
    return;
  std::memcpy(m.packet->data, bytes.data(), bytes.size());
  if (avcodec_send_packet(m.avctx, m.packet) >= 0)
    m.have = avcodec_receive_frame(m.avctx, m.frame) >= 0;
  if (!m.have) {
    if (++m.failed <= 8)
      REXLOG_WARN("[wmv] FFmpeg gave no picture for frame {} ({} bytes)", m.frames, bytes.size());
    return;
  }
  ++m.decoded;
  if (m.frame->decode_error_flags || (m.frame->flags & AV_FRAME_FLAG_CORRUPT))
    ++m.damaged;
}

void TakeFrame(PPCContext &ctx, uint8_t *base, uint32_t c, std::vector<uint8_t> &bytes) {
  bytes.clear();
  const uint32_t r1 = ctx.r1.u32;
  const uint32_t frame = r1 - 128;
  const uint32_t p_out = frame + 80, n_out = frame + 84, end_out = frame + 88;
  for (int i = 0; i < 4096; ++i) {
    ctx.r1.u64 = frame;
    ctx.r3.u64 = c;
    ctx.r4.u64 = 0;
    ctx.r5.u64 = p_out;
    ctx.r6.u64 = 4;
    ctx.r7.u64 = n_out;
    ctx.r8.u64 = end_out;
    __imp__sub_825945C0(ctx, base);
    const uint32_t status = ctx.r3.u32;
    const uint32_t p = Ld32(base, p_out), n = Ld32(base, n_out), not_end = Ld32(base, end_out);
    if (p && n)
      bytes.insert(bytes.end(), base + p, base + p + n);
    if ((status != 0 && status != 10) || !n || !not_end)
      break;
  }
  ctx.r1.u64 = r1;
}

void WriteI420(Movie &m, uint8_t *base, uint32_t buf, uint32_t w, uint32_t h) {
  const AVFrame *f = m.frame;
  const uint32_t fw = std::min<uint32_t>(w, uint32_t(f->width)), fh = std::min<uint32_t>(h, uint32_t(f->height));
  const uint32_t planes[3] = {buf, buf + w * h, buf + w * h + (w / 2) * (h / 2)};
  for (int k = 0; k < 3; ++k) {
    const uint32_t pw = k ? fw / 2 : fw, ph = k ? fh / 2 : fh, pitch = k ? w / 2 : w;
    for (uint32_t y = 0; y < ph; ++y)
      std::memcpy(base + planes[k] + y * pitch, f->data[k] + size_t(y) * size_t(f->linesize[k]), pw);
  }
  rex::memory::MarkStoreCardsAt(base, buf, w * h * 3 / 2);
}

#if RENUT_NXVIDEO
void WriteI420Nxv(const NxvPicture &p, uint8_t *base, uint32_t buf, uint32_t w, uint32_t h) {
  const uint32_t fw = std::min<uint32_t>(w, uint32_t(p.width)), fh = std::min<uint32_t>(h, uint32_t(p.height));
  const uint32_t y_plane = buf, u_plane = buf + w * h, v_plane = buf + w * h + (w / 2) * (h / 2);
  for (uint32_t y = 0; y < fh; ++y)
    std::memcpy(base + y_plane + y * w, p.data[0] + size_t(y) * size_t(p.linesize[0]), fw);
  if (p.nv12) {
    for (uint32_t y = 0; y < fh / 2; ++y) {
      const uint8_t *uv = p.data[1] + size_t(y) * size_t(p.linesize[1]);
      uint8_t *u = base + u_plane + y * (w / 2), *vv = base + v_plane + y * (w / 2);
      for (uint32_t x = 0; x < fw / 2; ++x) {
        u[x] = uv[2 * x];
        vv[x] = uv[2 * x + 1];
      }
    }
  } else {
    for (uint32_t y = 0; y < fh / 2; ++y) {
      std::memcpy(base + u_plane + y * (w / 2), p.data[1] + size_t(y) * size_t(p.linesize[1]), fw / 2);
      std::memcpy(base + v_plane + y * (w / 2), p.data[2] + size_t(y) * size_t(p.linesize[2]), fw / 2);
    }
  }
  rex::memory::MarkStoreCardsAt(base, buf, w * h * 3 / 2);
}
#endif

#if RENUT_NXVIDEO
void NxvLine(Movie &m, uint32_t c) {
  if (!m.nxv) return;
  NxvStats st;
  nxv_stats(m.nxv, &st);
  if (!st.frames) return;
  const double n = double(st.frames);
  REXLOG_INFO("[wmv] {:08X}: nxvideo a frame ({}): send {:.2f} ms, receive {:.2f} ms, transfer {:.2f} ms; NVDEC {} MHz "
              "(DFS's start {} MHz, put back {} times), VIC {} MHz; copied out by the VIC {}, by the CPU {}{}",
              c, st.frames, st.send_ms / n, st.receive_ms / n, st.transfer_ms / n, st.nvdec_hz / 1000000,
              st.nvdec_max_hz / 1000000, st.restores, st.vic_hz / 1000000, st.vic_frames, st.cpu_frames,
              st.checked ? fmt::format("; verify: {} pictures compared with the CPU's copy, {} {} ({} samples)",
                                       st.checked, st.checked_differ, st.checked_differ ? "DIFFERENT" : "different",
                                       st.checked_samples)
                         : std::string());
}
#endif

void TimeLine(Movie &m, uint32_t c, double decode_ms, double copy_ms) {
  const auto now = std::chrono::steady_clock::now();
  m.decode_ms += decode_ms;
  m.copy_ms += copy_ms;
  ++m.timed;
  if (m.since.time_since_epoch().count() == 0)
    m.since = now;
  if (now - m.since >= std::chrono::seconds(10)) {
    REXLOG_INFO("[wmv] {:08X}: {} frames by FFmpeg in {:.1f} s ({}x{}): {:.2f} ms decoding ({:.2f} of it in nxvideo) "
                "and {:.2f} ms copying a frame; {} decoded, {} not, {} damaged so far",
                c, m.timed, std::chrono::duration<double>(now - m.since).count(), m.width, m.height,
                m.decode_ms / double(m.timed), m.nxv_ms / double(m.timed), m.copy_ms / double(m.timed), m.decoded,
                m.failed, m.damaged);
    m.decode_ms = m.copy_ms = m.nxv_ms = 0.0;
#if RENUT_NXVIDEO
    NxvLine(m, c);
#endif
    m.timed = 0;
    m.since = now;
  }
}

thread_local Movie *t_capture = nullptr;

}

REX_HOOK_RAW(sub_82594988) {
  const int mode = REXCVAR_GET(katamari_wmv_ffmpeg);
  if (mode == 0) {
    __imp__sub_82594988(ctx, base);
    return;
  }
  const uint32_t c = ctx.r3.u32, pcb = ctx.r4.u32;
  const uint32_t v = Ld32(base, c + kV);
  Movie &m = MovieFor(c);
  std::lock_guard lock(m.mutex);
  static std::atomic<bool> said{false};
  if (!said.exchange(true))
    REXLOG_INFO("[wmv] the movies' video: {} (katamari_wmv_ffmpeg {})",
                mode == 1 ? "FFmpeg on the host" : "the game's decoder and FFmpeg, compared", mode);
  if (mode == 2) {
    m.captured.clear();
    t_capture = &m;
    __imp__sub_82594988(ctx, base);
    t_capture = nullptr;
    const uint32_t result = ctx.r3.u32;
    Decode(m, base, v, m.captured);
    ctx.r3.u64 = result;
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  TakeFrame(ctx, base, c, m.bytes);
  if (m.bytes.empty()) {
    ctx.r3.u64 = c;
    ctx.r4.u64 = pcb;
    __imp__sub_82594988(ctx, base);
    return;
  }
  Decode(m, base, v, m.bytes);
  const auto t1 = std::chrono::steady_clock::now();
  St32(base, pcb, m.have ? Ld32(base, v + kFrameSize) : 0);
  ctx.r3.u64 = m.have ? kStatusOk : kStatusNoMoreOutput;
  __imp__sub_825944E8(ctx, base);
  if (m.have)
    TimeLine(m, c, std::chrono::duration<double, std::milli>(t1 - t0).count(), 0.0);
}

REX_HOOK_RAW(sub_825949E8) {
  const int mode = REXCVAR_GET(katamari_wmv_ffmpeg);
  if (mode == 0) {
    __imp__sub_825949E8(ctx, base);
    return;
  }
  const uint32_t c = ctx.r3.u32, buf = ctx.r4.u32, size = ctx.r5.u32, pcb = ctx.r6.u32, p7 = ctx.r7.u32,
                 pts = ctx.r8.u32, flag = ctx.r9.u32;
  const uint32_t v = Ld32(base, c + kV);
  Movie &m = MovieFor(c);
  std::lock_guard lock(m.mutex);
  const uint32_t w = Ld32(base, v + kWidth), h = Ld32(base, v + kHeight);
  if (mode == 2) {
    __imp__sub_825949E8(ctx, base);
    const uint32_t result = ctx.r3.u32;
    if (m.have && m.compared < 40 && Ld32(base, pcb) != 0) {
      ++m.compared;
      const AVFrame *f = m.frame;
      const uint32_t planes[3] = {buf, buf + w * h, buf + w * h + (w / 2) * (h / 2)};
      std::string line;
      uint64_t differing = 0;
      for (int k = 0; k < 3; ++k) {
        const uint32_t pw = k ? w / 2 : w, ph = k ? h / 2 : h, pitch = pw;
        uint64_t sum = 0, n = 0;
        uint32_t worst = 0;
        for (uint32_t y = 0; y < ph && y < uint32_t(k ? f->height / 2 : f->height); ++y)
          for (uint32_t x = 0; x < pw && x < uint32_t(k ? f->width / 2 : f->width); ++x) {
            const uint8_t a = base[planes[k] + y * pitch + x], b = f->data[k][size_t(y) * size_t(f->linesize[k]) + x];
            const uint32_t d = a > b ? a - b : b - a;
            sum += d;
            differing += d != 0;
            worst = std::max(worst, d);
            ++n;
          }
        line += fmt::format(" {} mean {:.3f} worst {}", "YUV"[k], n ? double(sum) / double(n) : 0.0, worst);
      }
      REXLOG_INFO("[wmv] {:08X} frame {} (type {}) {}x{}: game vs FFmpeg:{}; {} samples differ", c, m.frames,
                  av_get_picture_type_char(f->pict_type), w, h, line, differing);
    }
    m.have = false;
    ctx.r3.u64 = result;
    return;
  }
  const uint32_t frame_size = Ld32(base, v + kFrameSize);
  if (frame_size > size || (h & 1)) {
    ctx.r3.u64 = 0x80500006u;
    return;
  }
  uint32_t status = kStatusNoMoreOutput;
  if (m.nxv_used) {
#if RENUT_NXVIDEO
    if (m.have) {
      const auto t0 = std::chrono::steady_clock::now();
      WriteI420Nxv(m.pic, base, buf, w, h);
      m.copy_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      St32(base, pcb, frame_size);
      status = kStatusOk;
    } else
#endif
    {
      St32(base, pcb, 0);
    }
    St32(base, p7, 0);
  } else if (m.have && m.frame->format == AV_PIX_FMT_YUV420P) {
    const auto t0 = std::chrono::steady_clock::now();
    WriteI420(m, base, buf, w, h);
    m.copy_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    St32(base, pcb, frame_size);
    St32(base, p7, 0);
    status = kStatusOk;
  } else {
    if (m.have && m.frame->format != AV_PIX_FMT_YUV420P) {
      static std::atomic<int> said{0};
      if (said.fetch_add(1) < 4)
        REXLOG_WARN("[wmv] FFmpeg's picture is in pixel format {}, not YUV420P: not shown", int(m.frame->format));
    }
    St32(base, pcb, 0);
    St32(base, p7, 0);
  }
  m.have = false;
  St64(base, pts, Ld64(base, v + kPts));
  St32(base, flag, 1);
  ctx.r3.u64 = status;
  __imp__sub_825944E8(ctx, base);
}

REX_HOOK_RAW(sub_82594880) {
  const uint32_t c = ctx.r3.u32;
  {
    Movie &m = MovieFor(c);
    std::lock_guard lock(m.mutex);
    if (m.avctx)
      avcodec_flush_buffers(m.avctx);
#if RENUT_NXVIDEO
    if (m.nxv)
      nxv_flush(m.nxv);
#endif
    m.have = false;
  }
  __imp__sub_82594880(ctx, base);
}

REX_HOOK_RAW(sub_825948D8) {
  const uint32_t c = ctx.r3.u32;
  {
    Movie &m = MovieFor(c);
    std::lock_guard lock(m.mutex);
    if ((m.avctx || m.nxv_used) && (m.frames || m.failed)) {
#if RENUT_NXVIDEO
      const char *by = m.nxv_used ? (m.nxv && nxv_is_hw(m.nxv) ? "NVDEC" : "nxvideo (software)") : "FFmpeg";
#else
      const char *by = m.nxv_used ? "nothing (no H.265 decoder)" : "FFmpeg";
#endif
      REXLOG_INFO("[wmv] {:08X}: movie closed{}: {} frames, {} decoded by {}, {} not, {} damaged", c,
                  m.hevc ? " (H.265)" : "", m.frames, m.decoded, by, m.failed, m.damaged);
#if RENUT_NXVIDEO
      NxvLine(m, c);
#endif
    }
    CloseDecoder(m);
    m.frames = m.decoded = m.failed = m.damaged = m.compared = 0;
    m.timed = 0;
    m.since = {};
  }
  __imp__sub_825948D8(ctx, base);
}

REX_HOOK_RAW(sub_82565A90) {
  Movie *m = t_capture;
  const uint32_t pp = ctx.r4.u32, pn = ctx.r5.u32;
  __imp__sub_82565A90(ctx, base);
  if (m && int32_t(ctx.r3.u32) >= 0 && pp && pn) {
    const uint32_t p = Ld32(base, pp), n = Ld32(base, pn);
    if (p && n && n < (16u << 20))
      m->captured.insert(m->captured.end(), base + p, base + p + n);
  }
}
