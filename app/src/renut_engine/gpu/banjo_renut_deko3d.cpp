#include "renut_engine/gpu/banjo_renut_deko3d.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <unistd.h>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/latched_switch.h>
#include <rex/logging.h>
#include <zstd.h>

#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"
#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/shaders/shader_cache.h"

REXCVAR_DEFINE_BOOL(banjo_deko3d_compile_lend_draw_only, true, "Banjo/Renut",
                    "deko3d: a blocking shader compile raises the uam thread to the waiting thread's priority only when "
                    "that thread draws (the game stops for it); a background waiter (the pipeline prebuild worker) "
                    "lends nothing (Theft4-NX: its 0x3B lent to 13 s compiles starved a game thread on the same core, "
                    "freezes of 1-8 s). false: every blocking compile lends, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_discard_clears, true, "Banjo/Renut",
                    "deko3d: a render target renut has just made is cleared (colour 0, depth 1) instead of keeping what "
                    "its memory held: a reused target's old tiles showed through Watch Dogs' and Far Cry 4's menus as "
                    "stripes on the console. false: left as it was, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_warp_scratch_kb, 128, "Banjo/Renut",
                     "deko3d: each GPU warp's scratch memory, KiB (32-1024), fixed at start; a shader that needs more is "
                     "not loaded and the log says so. 128 (about 16 MB in all); a port with bigger shaders raises it "
                     "(Watch Dogs: 256)")
    .range(32, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_uam_max_glsl_kb, 0, "Banjo/Renut",
                     "deko3d: a run-time shader compile of more than this many KiB of GLSL is refused (its draws get no "
                     "pipeline, as for a failed compile) instead of risking the memory uam needs for it (Watch Dogs' "
                     "600 KiB vertex shader ran the process out of memory). 0: no limit (the default)")
    .range(0, 1 << 20)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_compile_recheck, true, "Banjo/Renut",
                    "deko3d (port 564, fnv-nx): a shader compile a thread waits for is stored in the DKSH cache as the "
                    "compiler finishes it, and the compiler looks there before each such compile, so the same cache "
                    "miss asked twice at once (a draw and the prebuild) compiles once. The same code. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_deko3d_vtx_slot_bound, false, "Banjo/Enhancements",
                    "deko3d (from asura-nx): a vertex element on slot 16 or above (the zero stream) is made a constant "
                    "attribute instead of pointing at buffer 16, which deko3d never sets up. false: as before. Read at "
                    "start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_present_uncompressed, true, "SSASR/GPU",
                    "deko3d renderer: the swapchain's images made without hardware compression, so the present needs no "
                    "decompression pass (same pixels). false: compressed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SsasrPresentUncompressedOn() { return REXCVAR_GET(ssasr_present_uncompressed); }
REXCVAR_DEFINE_INT32(renut_lsfg_compute_jobs, 512, "Renut",
                     "deko3d: the compute jobs the GPU queue keeps room for (LSFG runs 100 a generated frame; too few "
                     "can hang the console). 128: deko3d's own default, as before. Read at start")
    .range(128, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_present_compute, false, "SSASR/GPU",
                    "deko3d renderer: the scan-out through the game's gamma table by the compute engine, the table in "
                    "shared memory (same pixels, A/B 337; measured 0.045 ms slower on the console, so off). false: the "
                    "pixel shader's fetches, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_present_compute_check, false, "SSASR/GPU",
                    "Diagnostic: every 10 s the compute scan-out compared with the pixel shader's, byte for byte")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SsasrPresentComputeOn() { return REXCVAR_GET(ssasr_present_compute); }
bool SsasrPresentComputeCheckOn() { return REXCVAR_GET(ssasr_present_compute_check); }

REXCVAR_DEFINE_INT32(banjo_deko3d_swap_interval, 1, "Banjo/Enhancements",
                     "deko3d: the display refreshes each image is held for with vsync on, 1-4 (fnxf_xiii's frame "
                     "interval: 2 shows a 30 fps game evenly at 60 Hz, paced by the display itself). 1: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(eot_deko3d_command_slack, true, "Banjo/Enhancements",
                    "deko3d is told 256 bytes less than each block of command memory holds: its vertex buffer bind "
                    "writes up to 60 bytes more than it reserves. false: the whole block, as before (port 774)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(eot_deko3d_bindless_tracked, true, "Banjo/Enhancements",
                    "The skipped waits and texture cache drops (sasrt_gpu_texture_drop_tracked, _target_wait_tracked, "
                    "_read_wait_tracked) know the images that the renderer's own passes sample. false: only the game's "
                    "draws' textures, as before (port 776)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(eot_deko3d_emptied_slot_size, true, "Banjo/Enhancements",
                    "An emptied texture slot has the size 0, as a query of it gives. false: the size of the texture that "
                    "was there, as before (port 777)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_deko3d_vtx_state_dedupe, false, "Banjo/Enhancements",
                    "deko3d (from asura-nx): vertex attribute and buffer state sent only when it differs from what the "
                    "list bound, with the strides each draw binds. false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_blend_words_needed, true, "Banjo/Enhancements",
                    "deko3d (from dmc_devil-nx): a blend state's per-target registers written again only for targets "
                    "whose alpha destination factor differs from the colour one (deko3d 0.5.0's FuncAlphaDst fault). "
                    "The same state. false: every target's again, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_srgb_register_kept, true, "Banjo/Enhancements",
                    "deko3d (from dmc_devil-nx): the framebuffer sRGB register written at a framebuffer bind only when "
                    "it changes within the command list. The same state. false: at every bind, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_dksh_unlocked_reads, true, "Banjo/Enhancements",
                    "deko3d (the idea from VibePorter's Dunwall, its backport 45): a DKSH cache record is read through "
                    "the thread's own read-only handle of the cache file, with the cache's lock held only to find the "
                    "record, so the render thread and the pipeline workers stop waiting on each other's SD reads. "
                    "The same bytes. false: read under the lock through the one handle, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(lp3_dksh_store_unlocked, true, "Banjo/Enhancements",
                    "deko3d (lp3-nx, its test 20's 4-6 s stalls): a new DKSH cache record is written with the cache's "
                    "index lock free (the write and flush under a lock of the file's own) and synced to the SD card "
                    "once a second by a thread, instead of every record written and synced under the one lock that "
                    "every cache lookup takes (the render thread waited for the card). The same records. false: as "
                    "before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_log_writer, true, "Banjo/Enhancements",
                    "deko3d.log's progress lines (memory blocks, compile threads, swapchain) written and flushed by a "
                    "thread of their own instead of the thread that said them (failures still at once). false: every "
                    "line written and flushed where it is said, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_cache_index, true, "Banjo/Enhancements",
                    "The DKSH cache's index file (deko3d_shaders.bin.idx): the start reads the records' keys, offsets "
                    "and sizes from it in one read and walks only the records added since (false: the whole cache is "
                    "walked at every start, in 4 MB pieces)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_log_misses, false, "Banjo/Diagnostics",
                    "deko3d renderer: every shader variant a draw got the generic one for (neither loaded nor in "
                    "deko3d_shaders.bin) is logged once to deko3d.log as a \"run-time variant\" line, for "
                    "tools/deko3d_variant_cache.py --runtime-log: the variants a cache made from the pipeline lists lacks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(s4ep2_deko3d_log_every_compile, false, "Banjo/Diagnostics",
                    "deko3d renderer: every shader compile's \"uam: compile\" line with the heap's and the process's free "
                    "memory, not the first 4 (a console crash inside malloc during a compile, S4ep2-XBLA-nx). A line "
                    "per compile. false: the first 4, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_copy_run_barriers, false, "Banjo/Enhancements",
                    "deko3d: no barrier between back-to-back buffer copies once a full one has run (the copy engine "
                    "was taken to run them one at a time; each full barrier is 2 GPU submission entries). Off by "
                    "default: with it on, Blur's console races drew rainbow colour fringes (port 250). "
                    "false: a barrier before every copy, as before port 161")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_deko3d_diag_trace, false, "SASRT/Diagnostics",
                    "deko3d renderer, a measurement (the second GPU round of 2026-11-08): every 600th frame's command "
                    "stream logged as tokens ([deko3d trace] lines: barriers with their causes, draws, dispatches, target "
                    "binds, clears, depth decompressions, copies), to find work that changes nothing");
REXCVAR_DEFINE_BOOL(sasrt_deko3d_diag_barriers, false, "SASRT/Diagnostics",
                    "deko3d renderer, a measurement: the barriers emitted counted by what they wait for and why (the "
                    "layouts and stages of every call merged into them); the 10 s deko3d line then lists the commonest "
                    "causes since the start");
REXCVAR_DEFINE_BOOL(lo_deko3d_descriptor_cache, true, "Banjo/Enhancements",
                    "deko3d renderer (from LostOdysseyRecomp): a sampled image descriptor is made once per texture view "
                    "and copied at later writes of that view, instead of being made again every time. Same descriptors")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(lo_deko3d_relaxed_descriptor_counters, true, "Banjo/Enhancements",
                    "deko3d renderer (from LostOdysseyRecomp): a descriptor write's count and epoch use relaxed atomic "
                    "increments, so the write does not wait for its store into the uncached descriptor memory to drain. "
                    "false: the ordered increments as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(s4ep2_prepare_shaders_list, "", "Banjo/Renut",
                      "deko3d renderer: a file next to the NRO (tools/deko3d_variant_cache.py --export-variants) whose "
                      "every shader variant is read from deko3d_shaders.bin or compiled before the game draws, behind a "
                      "progress screen; the rest still compile when first drawn. Empty: none, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

extern const uint8_t g_deko3dGlslPackage[] __attribute__((weak));
extern const size_t g_deko3dGlslPackageSize __attribute__((weak));

REXCVAR_DECLARE(std::string, log_level);

namespace banjo::renut_gpu::deko3d {

namespace {

#pragma pack(push, 1)
struct PackageHeader {
  char magic[4];
  uint32_t version, count, dictSize, tableOffset, dataOffset, reserved[2];
};
struct PackageEntry {
  uint64_t hash;
  uint32_t offset, compressedSize, size, stage;
  uint32_t boolMask[8];
};
#pragma pack(pop)
static_assert(sizeof(PackageEntry) == 56, "tools/deko3d_shader_package.py's entry");

struct Package {
  std::once_flag once;
  bool ok = false;
  const PackageHeader *header = nullptr;
  const PackageEntry *entries = nullptr;
  const uint8_t *data = nullptr;
  ZSTD_DDict *dict = nullptr;
  std::mutex mutex;
  ZSTD_DCtx *dctx = nullptr;
};
Package g_package;

REXCVAR_DEFINE_BOOL(gracemeria_prefer_embedded_glsl, true, "Gracemeria/Graphics",
                    "Prefer the optimized shaders embedded in the NRO to an external version 1 package. "
                    "False uses the external package first for comparisons.")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

bool InstalledPackageOk();

Package &Open() {
  std::call_once(g_package.once, [] {
    Package &p = g_package;
    static std::vector<uint8_t> beside;
    const uint8_t *base = nullptr;
    size_t size = 0;
    const bool embedded_available =
        &g_deko3dGlslPackageSize != nullptr && g_deko3dGlslPackageSize >= sizeof(PackageHeader);
    if (!embedded_available || !REXCVAR_GET(gracemeria_prefer_embedded_glsl)) {
      if (FILE *f = std::fopen(NextToShaders("deko3d_glsl.bin").string().c_str(), "rb")) {
        PackageHeader h{};
        std::fseek(f, 0, SEEK_END);
        const long length = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (length >= long(sizeof(h)) && std::fread(&h, sizeof(h), 1, f) == 1 &&
            std::memcmp(h.magic, "BDKG", 4) == 0 && h.version == 1) {
          beside.resize(size_t(length));
          std::fseek(f, 0, SEEK_SET);
          if (std::fread(beside.data(), 1, beside.size(), f) == beside.size()) {
            base = beside.data();
            size = beside.size();
          }
        }
        std::fclose(f);
      }
    }
    if (!base && embedded_available) {
      base = g_deko3dGlslPackage;
      size = g_deko3dGlslPackageSize;
    }
    if (!base) {
      if (InstalledPackageOk())
        REXLOG_INFO("[deko3d] no version 1 GLSL package: the installed package (version 2) has the game shaders");
      else
        REXLOG_ERROR("[deko3d] no GLSL package (deko3d_glsl.bin beside the NRO, or built in): no game shaders");
      return;
    }
    p.header = reinterpret_cast<const PackageHeader *>(base);
    if (std::memcmp(p.header->magic, "BDKG", 4) != 0 || p.header->version != 1) {
      REXLOG_ERROR("[deko3d] the GLSL package is not one this build reads");
      return;
    }
    p.entries = reinterpret_cast<const PackageEntry *>(base + p.header->tableOffset);
    p.data = base + p.header->dataOffset;
    p.dict = p.header->dictSize ? ZSTD_createDDict(base + sizeof(PackageHeader), p.header->dictSize) : nullptr;
    p.dctx = ZSTD_createDCtx();
    p.ok = (p.dict || !p.header->dictSize) && p.dctx;
    REXLOG_INFO("[deko3d] GLSL package: {} shaders, {} KB ({})", p.header->count, size >> 10,
                base == beside.data() ? "external" : "embedded");
  });
  return g_package;
}

const PackageEntry *FindIn(const PackageEntry *begin, const PackageEntry *end, uint64_t hash) {
  const PackageEntry *it = std::lower_bound(begin, end, hash, [](const PackageEntry &e, uint64_t h) { return e.hash < h; });
  return (it != end && it->hash == hash) ? it : nullptr;
}

const PackageEntry *Find(Package &p, uint64_t hash) {
  if (!p.ok)
    return nullptr;
  return FindIn(p.entries, p.entries + p.header->count, hash);
}

constexpr char kInstalledTag[16] = "renut7-bnxglsl1";

struct InstalledInfo {
  uint32_t specConstantsMask, vertexFetchMemoryMask, textureFetchMask;
  uint32_t memExportConstants[8], floatConstants[8];
  uint32_t vertexInputOffset, vertexInputCount, literalOffset, literalCount, shaderFlags;
};
static_assert(sizeof(InstalledInfo) == 96, "banjo-nx-installer's lib/package.js");
static_assert(sizeof(ShaderVertexInput) == 8 && sizeof(ShaderLiteral) == 20, "banjo-nx-installer's lib/package.js");

struct InstalledPackage {
  std::once_flag once;
  bool ok = false;
  FILE *file = nullptr;
  uint32_t data_offset = 0;
  std::vector<PackageEntry> entries;
  std::vector<InstalledInfo> info;
  std::vector<ShaderVertexInput> inputs;
  std::vector<ShaderLiteral> literals;
  std::mutex mutex;
  ZSTD_DCtx *dctx = nullptr;
  std::vector<uint8_t> data;
  ZSTD_DDict *ddict = nullptr;
};
InstalledPackage g_installed;

template <typename T>
bool ReadAt(FILE *f, long at, std::vector<T> &out, size_t count) {
  out.resize(count);
  return std::fseek(f, at, SEEK_SET) == 0 && (count == 0 || std::fread(out.data(), sizeof(T), count, f) == count);
}

InstalledPackage &OpenInstalled() {
  std::call_once(g_installed.once, [] {
    InstalledPackage &p = g_installed;
    const std::string path = NextToShaders("deko3d_glsl.bin").string();
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
      REXLOG_INFO("[deko3d] no installed GLSL package ({}): the NRO's own shaders only", path);
      return;
    }
    std::fseek(f, 0, SEEK_END);
    const long length = std::ftell(f);
    PackageHeader h{};
    char tag[16] = {};
    uint32_t counts[2] = {};
    const auto fail = [&](const char *why) {
      REXLOG_ERROR("[deko3d] installed GLSL package {}: {}; not used (run the installer of this release again)", path, why);
      std::fclose(f);
      p.entries.clear();
      p.info.clear();
      p.inputs.clear();
      p.literals.clear();
    };
    if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(&h, sizeof(h), 1, f) != 1 || std::memcmp(h.magic, "BDKG", 4) != 0)
      return fail("not a package");
    if (h.version == 1) {
      std::fclose(f);
      return;
    }
    if (h.version != 2)
      return fail("not a version 2 package");
    if (h.dictSize && (32ull + h.dictSize > h.tableOffset || h.dictSize > (4u << 20)))
      return fail("its dictionary is not sound");
    const uint64_t info_offset = h.reserved[0], info_size = h.reserved[1];
    if (uint64_t(h.tableOffset) + 56ull * h.count > uint64_t(length) || h.dataOffset > uint64_t(length) ||
        info_offset + info_size > uint64_t(length) || info_size < 24 + 96ull * h.count)
      return fail("cut short");
    if (std::fseek(f, long(info_offset), SEEK_SET) != 0 || std::fread(tag, 1, sizeof(tag), f) != sizeof(tag) ||
        std::fread(counts, sizeof(uint32_t), 2, f) != 2)
      return fail("unreadable");
    if (std::memcmp(tag, kInstalledTag, sizeof(tag)) != 0)
      return fail(fmt::format("made for another build (\"{}\", this NRO reads \"{}\")",
                              std::string_view(tag, strnlen(tag, sizeof(tag))), kInstalledTag).c_str());
    if (24 + 96ull * h.count + 8ull * counts[0] + 20ull * counts[1] != info_size)
      return fail("its sizes disagree");
    const long info_at = long(info_offset) + 24;
    if (!ReadAt(f, long(h.tableOffset), p.entries, h.count) || !ReadAt(f, info_at, p.info, h.count) ||
        !ReadAt(f, info_at + long(96 * h.count), p.inputs, counts[0]) ||
        !ReadAt(f, info_at + long(96 * h.count + 8ull * counts[0]), p.literals, counts[1]))
      return fail("unreadable");
    for (size_t i = 0; i < p.entries.size(); ++i) {
      const PackageEntry &e = p.entries[i];
      const InstalledInfo &n = p.info[i];
      if ((i && p.entries[i - 1].hash >= e.hash) || uint64_t(h.dataOffset) + e.offset + e.compressedSize > uint64_t(length) ||
          e.size > (16u << 20) || uint64_t(n.vertexInputOffset) + n.vertexInputCount > counts[0] ||
          uint64_t(n.literalOffset) + n.literalCount > counts[1])
        return fail(fmt::format("entry {} is not sound", i).c_str());
    }
    p.data_offset = h.dataOffset;
    p.dctx = ZSTD_createDCtx();
    if (h.dictSize) {
      std::vector<uint8_t> dictionary;
      if (!ReadAt(f, 32, dictionary, h.dictSize) || !ReadAt(f, long(h.dataOffset), p.data, size_t(length - h.dataOffset)))
        return fail("unreadable");
      p.ddict = ZSTD_createDDict(dictionary.data(), dictionary.size());
      std::fclose(f);
      p.ok = p.dctx != nullptr && p.ddict != nullptr;
      REXLOG_INFO("[deko3d] installed GLSL package {}: {} shaders, {} MB in memory (compressed with a dictionary: no "
                  "card reads while the game runs)", path, h.count, p.data.size() >> 20);
      return;
    }
    p.file = f;
    p.ok = p.dctx != nullptr;
    REXLOG_INFO("[deko3d] installed GLSL package {}: {} shaders, {} MB (raw frames: each shader read from the card when "
                "it is made; tools/deko3d_glsl_compress.py makes the in-memory form)", path, h.count, length >> 20);
  });
  return g_installed;
}

bool InstalledPackageOk() { return OpenInstalled().ok; }

const PackageEntry *Find(InstalledPackage &p, uint64_t hash) {
  if (!p.ok)
    return nullptr;
  return FindIn(p.entries.data(), p.entries.data() + p.entries.size(), hash);
}

constexpr char kCacheTag[16] = "uam110-sw8-bnx7";

constexpr uint32_t kDkshMagic = 0x48534B44u;
constexpr uint32_t kZstdMagic = 0xFD2FB528u;
constexpr uint32_t kCacheMaxDict = 4u << 20;

bool RecordMagicOk(uint32_t magic, uint32_t size) {
  return (magic == kDkshMagic && size >= 64) || (magic == kZstdMagic && size >= 16);
}

struct DkshCache {
  std::mutex mutex;
  std::mutex file_mutex;
  std::unordered_set<uint64_t> storing;
  std::atomic<bool> dirty{false};
  std::atomic<bool> sync_started{false};
  std::atomic<uint64_t> syncs{0}, sync_max_ns{0}, sync_total_ns{0};
  FILE *file = nullptr;
  std::unordered_map<uint64_t, std::pair<long, uint32_t>> index;
  long end = 0;
  long records_at = 24;
  bool read_only = false;
  uint64_t added = 0, hits = 0, misses = 0;
  uint64_t unpacked = 0, unpacked_bytes = 0, unpack_ns = 0;
  ZSTD_DDict *dict = nullptr;
  ZSTD_DCtx *dctx = nullptr;
  std::vector<uint8_t> frame;
  std::string path;
};
DkshCache g_cache;

struct DkshReader {
  FILE *file = nullptr;
  bool refused = false;
  ZSTD_DCtx *dctx = nullptr;
  std::vector<uint8_t> frame;
  ~DkshReader() {
    if (file)
      std::fclose(file);
    if (dctx)
      ZSTD_freeDCtx(dctx);
  }
};
thread_local DkshReader t_dksh_reader;
std::atomic<uint64_t> g_dksh_unlocked_reads{0}, g_dksh_locked_reads{0};
struct DkshUnpacked {
  uint64_t bytes = 0, ns = 0;
};

bool DkshUnlockedReadsOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_dksh_unlocked_reads)); });
}

bool DkshStoreUnlockedOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(lp3_dksh_store_unlocked)); });
}

void SyncDkshCacheFile(DkshCache &c) {
  int fd = -1;
  {
    std::lock_guard<std::mutex> lock(c.file_mutex);
    if (!c.file)
      return;
    fd = fileno(c.file);
  }
  if (fd < 0)
    return;
  const auto t0 = std::chrono::steady_clock::now();
  fsync(fd);
  const uint64_t took =
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  c.syncs.fetch_add(1, std::memory_order_relaxed);
  c.sync_total_ns.fetch_add(took, std::memory_order_relaxed);
  uint64_t cur = c.sync_max_ns.load(std::memory_order_relaxed);
  while (took > cur && !c.sync_max_ns.compare_exchange_weak(cur, took, std::memory_order_relaxed)) {
  }
}

void DkshCacheSyncMain(DkshCache *c) {
  ::banjo::renut_gpu::OnBackgroundThreadStart("DKSH cache sync");
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (c->dirty.exchange(false, std::memory_order_acq_rel))
      SyncDkshCacheFile(*c);
  }
}

bool ReadDkshUnlocked(const std::string &path, long offset, std::vector<uint8_t> &dksh, ZSTD_DDict *dict,
                      DkshUnpacked &unpacked) {
  DkshReader &r = t_dksh_reader;
  if (r.refused || path.empty())
    return false;
  if (!r.file) {
    r.file = std::fopen(path.c_str(), "rb");
    if (!r.file) {
      r.refused = true;
      static std::atomic<bool> logged{false};
      if (!logged.exchange(true))
        REXLOG_WARN("[deko3d] DKSH cache {}: a second read handle could not be opened; reads stay under the cache's "
                    "lock (renut_dksh_unlocked_reads)",
                    path);
      return false;
    }
    std::setvbuf(r.file, nullptr, _IONBF, 0);
  }
  uint32_t magic = 0;
  if (dksh.size() < sizeof(magic) || std::fseek(r.file, offset, SEEK_SET) != 0 ||
      std::fread(dksh.data(), 1, dksh.size(), r.file) != dksh.size())
    return false;
  std::memcpy(&magic, dksh.data(), sizeof(magic));
  if (magic == kDkshMagic)
    return true;
  if (magic != kZstdMagic || !dict)
    return false;
  if (!r.dctx && !(r.dctx = ZSTD_createDCtx()))
    return false;
  const auto t0 = std::chrono::steady_clock::now();
  r.frame.swap(dksh);
  const unsigned long long n = ZSTD_getFrameContentSize(r.frame.data(), r.frame.size());
  if (n == ZSTD_CONTENTSIZE_UNKNOWN || n == ZSTD_CONTENTSIZE_ERROR || n < 64 || n > (16u << 20)) {
    r.frame.swap(dksh);
    return false;
  }
  dksh.resize(size_t(n));
  const size_t got = ZSTD_decompress_usingDDict(r.dctx, dksh.data(), dksh.size(), r.frame.data(), r.frame.size(), dict);
  if (ZSTD_isError(got) || got != n || (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic != kDkshMagic)) {
    dksh.resize(r.frame.size());
    std::memcpy(dksh.data(), r.frame.data(), r.frame.size());
    return false;
  }
  unpacked.bytes = n;
  unpacked.ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  return true;
}

struct CacheIndexHead {
  char magic[4];
  uint32_t version;
  char tag[16];
  uint64_t length;
  uint64_t count;
  uint64_t first_key, last_key;
  uint64_t first_at, last_at;
  uint32_t first_size, last_size;
};
struct CacheIndexRecord {
  uint64_t key;
  uint64_t at_size;
};
static_assert(sizeof(CacheIndexRecord) == 16, "16-byte index records");
constexpr uint64_t kIndexAtMask = 0xFFFFFFFFFFull;

bool ReadCacheHead(FILE *f, long at, long length, uint64_t &key, uint32_t &size) {
  uint32_t magic = 0;
  return at >= 0 && at + 16 <= length && std::fseek(f, at, SEEK_SET) == 0 && std::fread(&key, 8, 1, f) == 1 &&
         std::fread(&size, 4, 1, f) == 1 && std::fread(&magic, 4, 1, f) == 1 && size <= (16u << 20) &&
         at + 12 + long(size) <= length && RecordMagicOk(magic, size);
}

long ReadCacheIndex(DkshCache &c, long length) {
  FILE *f = std::fopen((c.path + ".idx").c_str(), "rb");
  if (!f)
    return -1;
  CacheIndexHead h{};
  bool ok = std::fread(&h, sizeof(h), 1, f) == 1 && std::memcmp(h.magic, "BDKI", 4) == 0 && h.version == 1 &&
            std::memcmp(h.tag, kCacheTag, sizeof(kCacheTag)) == 0 && long(h.length) <= length && h.count > 0 &&
            h.count < (16u << 20);
  std::vector<CacheIndexRecord> records;
  if (ok) {
    records.resize(size_t(h.count));
    ok = std::fread(records.data(), sizeof(CacheIndexRecord), records.size(), f) == records.size();
  }
  std::fclose(f);
  uint64_t key = 0;
  uint32_t size = 0;
  if (!ok || !ReadCacheHead(c.file, long(h.first_at) - 12, length, key, size) || key != h.first_key ||
      size != h.first_size || !ReadCacheHead(c.file, long(h.last_at) - 12, length, key, size) || key != h.last_key ||
      size != h.last_size || long(h.last_at) + long(size) != long(h.length))
    return -1;
  c.index.reserve(records.size() + 4096);
  for (const CacheIndexRecord &r : records)
    c.index[r.key] = {long(r.at_size & kIndexAtMask), uint32_t(r.at_size >> 40)};
  return long(h.length);
}

long WalkCacheRecords(DkshCache &c, long at, long length) {
  constexpr size_t kPiece = 4u << 20;
  std::vector<uint8_t> buf(kPiece);
  long buf_at = -1;
  size_t buf_len = 0;
  while (at + 16 <= length) {
    if (buf_at < 0 || at < buf_at || at + 16 > buf_at + long(buf_len)) {
      if (std::fseek(c.file, at, SEEK_SET) != 0)
        break;
      buf_at = at;
      buf_len = std::fread(buf.data(), 1, std::min<size_t>(kPiece, size_t(length - at)), c.file);
      if (buf_len < 16)
        break;
    }
    const uint8_t *p = buf.data() + (at - buf_at);
    uint64_t key;
    uint32_t size, magic;
    std::memcpy(&key, p, 8);
    std::memcpy(&size, p + 8, 4);
    std::memcpy(&magic, p + 12, 4);
    if (size > (16u << 20) || at + 12 + long(size) > length || !RecordMagicOk(magic, size))
      break;
    c.index[key] = {at + 12, size};
    at += 12 + long(size);
  }
  return at;
}

void WriteCacheIndex(const DkshCache &c) {
  if (c.index.empty())
    return;
  std::vector<CacheIndexRecord> records;
  records.reserve(c.index.size());
  for (const auto &[key, v] : c.index)
    records.push_back({key, uint64_t(v.first) | (uint64_t(v.second) << 40)});
  std::sort(records.begin(), records.end(), [](const CacheIndexRecord &a, const CacheIndexRecord &b) {
    return (a.at_size & kIndexAtMask) < (b.at_size & kIndexAtMask);
  });
  CacheIndexHead h{};
  std::memcpy(h.magic, "BDKI", 4);
  h.version = 1;
  std::memcpy(h.tag, kCacheTag, sizeof(kCacheTag));
  h.length = uint64_t(c.end);
  h.count = records.size();
  h.first_key = records.front().key;
  h.first_at = records.front().at_size & kIndexAtMask;
  h.first_size = uint32_t(records.front().at_size >> 40);
  h.last_key = records.back().key;
  h.last_at = records.back().at_size & kIndexAtMask;
  h.last_size = uint32_t(records.back().at_size >> 40);
  const std::string path = c.path + ".idx", tmp = path + ".new";
  FILE *f = std::fopen(tmp.c_str(), "wb");
  if (!f)
    return;
  const bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1 &&
                  std::fwrite(records.data(), sizeof(CacheIndexRecord), records.size(), f) == records.size();
  if (std::fclose(f) == 0 && ok) {
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) == 0)
      return;
  }
  std::remove(tmp.c_str());
}

void LoadCache() {
  DkshCache &c = g_cache;
  const unsigned flags = Deko3DUamFlags(), flags2 = Deko3DUamFlags2();
  c.path = NextToShaders(flags == 1471u && !flags2
                                ? std::string("deko3d_shaders.bin")
                                : "deko3d_shaders_f" + std::to_string(flags) +
                                      (flags2 ? "_x" + std::to_string(flags2) : std::string()) + ".bin").string();
  c.file = std::fopen(c.path.c_str(), "r+b");
  bool fresh = c.file == nullptr;
  if (c.file) {
    char head[24] = {};
    uint32_t version = 0, dict_size = 0;
    bool head_ok = std::fread(head, 1, sizeof(head), c.file) == sizeof(head) && std::memcmp(head, "BDKC", 4) == 0 &&
                   std::memcmp(head + 8, kCacheTag, sizeof(kCacheTag)) == 0;
    if (head_ok) {
      std::memcpy(&version, head + 4, 4);
      head_ok = version == 1 || version == 2;
    }
    if (head_ok && version == 2) {
      std::vector<uint8_t> dict;
      head_ok = std::fread(&dict_size, 4, 1, c.file) == 1 && dict_size >= 8 && dict_size <= kCacheMaxDict;
      if (head_ok) {
        dict.resize(dict_size);
        head_ok = std::fread(dict.data(), 1, dict.size(), c.file) == dict.size();
      }
      if (head_ok) {
        c.dict = ZSTD_createDDict(dict.data(), dict.size());
        c.dctx = ZSTD_createDCtx();
        head_ok = c.dict && c.dctx;
        c.records_at = long(sizeof(head)) + 4 + long(dict_size);
      }
    }
    if (!head_ok) {
      REXLOG_INFO("[deko3d] DKSH cache {}: another compiler's or unreadable; starting it over", c.path);
      std::fclose(c.file);
      c.file = nullptr;
      fresh = true;
    }
    else {
      std::fseek(c.file, 0, SEEK_END);
      const long length = std::ftell(c.file);
      const auto t0 = std::chrono::steady_clock::now();
      const bool use_index = REXCVAR_GET(banjo_deko3d_cache_index);
      const long indexed = use_index ? ReadCacheIndex(c, length) : -1;
      const size_t from_index = c.index.size();
      long at = indexed > 0 ? indexed : c.records_at;
      at = WalkCacheRecords(c, at, length);
      c.end = at;
      const bool walked = at != (indexed > 0 ? indexed : c.records_at);
      if (at != length) {
        REXLOG_WARN("[deko3d] DKSH cache {}: {} bytes after the last whole record ({} of them) dropped", c.path,
                    length - at, c.index.size());
        std::fflush(c.file);
        if (ftruncate(fileno(c.file), at) != 0)
          REXLOG_WARN("[deko3d] DKSH cache {}: could not be cut; new records overwrite the rest", c.path);
      }
      if (use_index && (walked || indexed < 0))
        WriteCacheIndex(c);
      REXLOG_INFO("[deko3d] DKSH cache {}: read in {} ms ({} records from its index{}, {} walked{})", c.path,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(),
                  from_index, use_index ? (indexed < 0 ? ": none or not this cache's" : "") : ": off",
                  c.index.size() - from_index, use_index && (walked || indexed < 0) ? "; the index written" : "");
    }
  }
  if (fresh) {
    c.file = std::fopen(c.path.c_str(), "w+b");
    if (c.file) {
      char head[24] = {'B', 'D', 'K', 'C', 1, 0, 0, 0};
      std::memcpy(head + 8, kCacheTag, sizeof(kCacheTag));
      std::fwrite(head, 1, sizeof(head), c.file);
      std::fflush(c.file);
      c.end = sizeof(head);
    }
  }
  REXLOG_INFO("[deko3d] DKSH cache {}: {} variants{}{}", c.path, c.index.size(), c.file ? "" : " (cannot write it)",
              c.dict ? fmt::format(" (version 2: a {}-byte dictionary; its frames are unpacked as they are read)",
                                   c.records_at - 28)
                     : std::string());
}

}

bool PackageAvailable() { return OpenInstalled().ok || Open().ok; }

bool InstalledShaderTable(std::vector<ShaderCacheEntry> &entries, std::vector<ShaderVertexInput> &inputs,
                          std::vector<ShaderLiteral> &literals) {
  InstalledPackage &p = OpenInstalled();
  if (!p.ok)
    return false;
  entries.resize(p.entries.size());
  for (size_t i = 0; i < p.entries.size(); ++i) {
    const InstalledInfo &n = p.info[i];
    ShaderCacheEntry &e = entries[i];
    e = {};
    e.hash = p.entries[i].hash;
    e.specConstantsMask = n.specConstantsMask;
    e.vertexFetchMemoryMask = n.vertexFetchMemoryMask;
    e.textureFetchMask = n.textureFetchMask;
    std::memcpy(e.memExportConstants, n.memExportConstants, sizeof(e.memExportConstants));
    std::memcpy(e.floatConstants, n.floatConstants, sizeof(e.floatConstants));
    e.vertexInputOffset = n.vertexInputOffset;
    e.vertexInputCount = n.vertexInputCount;
    e.literalOffset = n.literalOffset;
    e.literalCount = n.literalCount;
    e.shaderFlags = n.shaderFlags;
  }
  inputs = p.inputs;
  literals = p.literals;
  return true;
}

#if defined(PLUME_DEKO3D)

REXCVAR_DEFINE_INT32(street12_target_preload_mb, 0, "Street12/Performance",
                     "MB of render target blocks made ahead at the start from deko3d_targets.txt (the largest set a "
                     "session had alive at once), for the first match's start; needs sasrt_target_block_cache_mb. 0: none "
                     "(and the file not written, nothing noted)")
    .range(0, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

static uint64_t g_target_preload_known = 0;
static std::vector<uint32_t> g_target_preload;

static void PreloadTargetBlocks() {
  const int mb = REXCVAR_GET(street12_target_preload_mb);
  if (mb <= 0)
    return;
  plume::Deko3DTrackTargetPeak(true);
  const std::string path = NextToExecutable("deko3d_targets.txt").string();
  std::vector<uint32_t> sizes;
  uint64_t bytes = 0;
  if (FILE *f = std::fopen(path.c_str(), "r")) {
    unsigned long v = 0;
    while (sizes.size() < 256 && std::fscanf(f, "%lu", &v) == 1)
      if (v >= (1ul << 20) && v <= (64ul << 20)) {
        sizes.push_back(uint32_t(v));
        bytes += v;
      }
    std::fclose(f);
  }
  g_target_preload_known = bytes;
  if (sizes.empty()) {
    REXLOG_INFO("[deko3d] no render target sizes in {}: the first match makes its blocks as it starts", path);
    return;
  }
  REXLOG_INFO("[deko3d] {} render target blocks ({} MB) listed in {}; up to {} MB made ahead once the device is made",
              sizes.size(), bytes >> 20, path, mb);
  g_target_preload = std::move(sizes);
}

static void SaveTargetPeak() {
  if (REXCVAR_GET(street12_target_preload_mb) <= 0)
    return;
  if (!g_target_preload.empty() &&
      plume::Deko3DPreloadTargetBlocks(g_target_preload, uint64_t(REXCVAR_GET(street12_target_preload_mb)) << 20))
    std::vector<uint32_t>().swap(g_target_preload);
  std::vector<uint32_t> sizes;
  uint64_t bytes = 0;
  if (!plume::Deko3DTargetPeakSizes(sizes, bytes) || bytes <= g_target_preload_known)
    return;
  g_target_preload_known = bytes;
  const std::string path = NextToExecutable("deko3d_targets.txt").string();
  if (FILE *f = std::fopen(path.c_str(), "w")) {
    for (uint32_t s : sizes)
      std::fprintf(f, "%u\n", s);
    std::fclose(f);
    REXLOG_INFO("[deko3d] {}: {} render target blocks ({} MB), the most alive at once so far", path, sizes.size(),
                bytes >> 20);
  }
}

static std::string UnpackGlsl(uint64_t hash, uint32_t &stage, bool &in_memory) {
  InstalledPackage &f = OpenInstalled();
  Package &p = Open();
  const PackageEntry *installed = Find(f, hash);
  const PackageEntry *e = installed ? installed : Find(p, hash);
  in_memory = false;
  if (!e) {
    static int logged = 0;
    if ((f.ok || p.ok) && logged++ < 16)
      REXLOG_ERROR("[deko3d] shader {:016X} is in no GLSL package", hash);
    return {};
  }
  stage = e->stage;
  std::string text(e->size, '\0');
  if (installed && f.ddict) {
    std::lock_guard<std::mutex> lock(f.mutex);
    const size_t n = ZSTD_decompress_usingDDict(f.dctx, text.data(), e->size, f.data.data() + e->offset,
                                                e->compressedSize, f.ddict);
    if (ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the installed GLSL did not unpack ({})", hash,
                   ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
    in_memory = true;
  } else if (installed) {
    std::lock_guard<std::mutex> lock(f.mutex);
    std::vector<uint8_t> frame(e->compressedSize);
    const bool read = std::fseek(f.file, long(f.data_offset + e->offset), SEEK_SET) == 0 &&
                      std::fread(frame.data(), 1, frame.size(), f.file) == frame.size();
    const size_t n = read ? ZSTD_decompressDCtx(f.dctx, text.data(), e->size, frame.data(), frame.size()) : 0;
    if (!read || ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the installed GLSL did not read ({})", hash,
                   !read ? "card" : ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
  } else {
    std::lock_guard<std::mutex> lock(p.mutex);
    const size_t n = p.dict ? ZSTD_decompress_usingDDict(p.dctx, text.data(), e->size, p.data + e->offset,
                                                         e->compressedSize, p.dict)
                            : ZSTD_decompressDCtx(p.dctx, text.data(), e->size, p.data + e->offset, e->compressedSize);
    if (ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the GLSL did not unpack ({})", hash,
                   ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
    in_memory = true;
  }
  return text;
}

std::unique_ptr<plume::RenderShader> CreateGameShader(plume::RenderDevice *device, uint64_t hash) {
  if (!device)
    return nullptr;
  uint32_t stage = 0;
  bool in_memory = false;
  const std::string glsl = UnpackGlsl(hash, stage, in_memory);
  if (glsl.empty())
    return nullptr;
  std::vector<uint8_t> blob(sizeof(plume::Deko3DShaderBlob) + glsl.size());
  plume::Deko3DShaderBlob header;
  header.stage = stage;
  header.glslSize = uint32_t(glsl.size());
  header.dkshSize = 0;
  std::memcpy(blob.data(), &header, sizeof(header));
  std::memcpy(blob.data() + sizeof(header), glsl.data(), glsl.size());
  auto shader = device->createShader(blob.data(), blob.size(), "main", plume::RenderShaderFormat::DEKO3D);
  if (shader) {
    shader->setName(fmt::format("{}_{:016X}", stage == 4 ? "ps" : "vs", hash));
    if (in_memory) {
      plume::Deko3DShaderSetGlslLoader(shader.get(), [hash] {
        uint32_t st = 0;
        bool mem = false;
        return UnpackGlsl(hash, st, mem);
      });
    }
  }
  return shader;
}

class DiagLogWriter {
 public:
  static DiagLogWriter &Instance() {
    static DiagLogWriter w;
    return w;
  }
  void Open(FILE *file) { file_ = file; }
  void Queue(const char *line) {
    bool start = false;
    {
      std::lock_guard lock(queue_mutex_);
      queue_.emplace_back(line);
      start = !started_;
      started_ = true;
    }
    if (start)
      banjo::renut_gpu::StartLongLivedThread([] { Instance().Loop(); }, 32 * 1024);
    cv_.notify_one();
  }
  void WriteNow(const char *line) {
    std::vector<std::string> lines;
    {
      std::lock_guard lock(queue_mutex_);
      lines.swap(queue_);
    }
    std::lock_guard lock(file_mutex_);
    if (!file_)
      return;
    for (const std::string &l : lines)
      std::fprintf(file_, "%s\n", l.c_str());
    std::fprintf(file_, "%s\n", line);
    std::fflush(file_);
  }

 private:
  void Loop() {
    for (;;) {
      std::vector<std::string> lines;
      {
        std::unique_lock lock(queue_mutex_);
        cv_.wait(lock, [this] { return !queue_.empty(); });
        lines.swap(queue_);
      }
      std::lock_guard lock(file_mutex_);
      if (!file_)
        continue;
      for (const std::string &l : lines)
        std::fprintf(file_, "%s\n", l.c_str());
      std::fflush(file_);
    }
  }
  std::mutex queue_mutex_, file_mutex_;
  std::condition_variable cv_;
  std::vector<std::string> queue_;
  bool started_ = false;
  FILE *file_ = nullptr;
};

bool Deko3DProgressLine(const char *message) {
  static constexpr const char *kProgress[] = {
      "device: creating", "image heap:", "buffer arena:", "device ready:", "memory block:", "blocks:", "uam thread:",
      "uam: compile", "uam: run-time variant", "uam background thread:", "uam queue:", "shader code: block",
      "trace ", "self-test", "swapchain:", "present ", "nvservices: a GPU submission",
  };
  for (const char *prefix : kProgress)
    if (std::strncmp(message, prefix, std::strlen(prefix)) == 0)
      return true;
  return false;
}

void InstallShaderCache() {
  static FILE *diag = REXCVAR_GET(log_level) == "off"
                          ? nullptr
                          : std::fopen(NextToExecutable("deko3d.log").string().c_str(), "w");
  static std::mutex diag_mutex;
  static const bool writer = REXCVAR_GET(banjo_deko3d_log_writer);
  DiagLogWriter::Instance().Open(diag);
  plume::SetDeko3DLogCallback([](const char *message) {
    REXLOG_INFO("[deko3d] {}", message);
    if (writer) {
      if (Deko3DProgressLine(message))
        DiagLogWriter::Instance().Queue(message);
      else
        DiagLogWriter::Instance().WriteNow(message);
      return;
    }
    std::lock_guard<std::mutex> lock(diag_mutex);
    if (diag) {
      std::fprintf(diag, "%s\n", message);
      std::fflush(diag);
    }
  });
  plume::Deko3DOptions options;
  options.swapchainCompression = !SsasrPresentUncompressedOn();
  options.maxComputeJobs = uint32_t(std::clamp(int(REXCVAR_GET(renut_lsfg_compute_jobs)), 128, 4096));
  options.swapchainLoadStore = SsasrPresentComputeOn();
  options.depthCompression = Deko3DDepthCompressionOn();
  options.zcull = Deko3DZcullOn();
  options.msaaPositions = Deko3DMsaaPositionsOn();
  options.alphaToCoverageDither = Deko3DA2cDitherOn();
  options.stripRestart = Deko3DStripRestartOn();
  options.vsOutputs = Deko3DVsOutputsOn();
  options.uamFlags = Deko3DUamFlags();
  options.uamFlags2 = Deko3DUamFlags2();
  options.logMisses = REXCVAR_GET(banjo_deko3d_log_misses);
  options.logEveryCompile = REXCVAR_GET(s4ep2_deko3d_log_every_compile);
  options.mergeBarriers = Deko3DBarrierMergeOn();
  options.leanBarriers = Deko3DBarrierLeanOn();
  options.copyRunBarriers = REXCVAR_GET(banjo_deko3d_copy_run_barriers);
  options.swapInterval = uint32_t(std::clamp<int32_t>(REXCVAR_GET(banjo_deko3d_swap_interval), 1, 4));
  options.asyncVariants = Deko3DAsyncVariantsOn();
  options.compileCore = Deko3DCompileCore();
  options.placeCompileThread = Deko3DCompileThreadPlacer();
  options.compilePriority = Deko3DCompilePriority();
  options.compileLendDrawOnly = REXCVAR_GET(banjo_deko3d_compile_lend_draw_only);
  options.backgroundCompileShare = Deko3DBackgroundCompileShare();
  options.compileWaitBoost = Deko3DCompileWaitBoostOn();
  options.fastFirstCompile = Deko3DFastFirstCompileOn();
  options.discardClears = REXCVAR_GET(banjo_deko3d_discard_clears);
  options.compileRecheck = REXCVAR_GET(banjo_deko3d_compile_recheck);
  options.warpScratchKB = uint32_t(std::clamp<int32_t>(REXCVAR_GET(banjo_deko3d_warp_scratch_kb), 32, 1024));
  options.uamMaxGlslKB = uint32_t(std::max<int32_t>(REXCVAR_GET(banjo_deko3d_uam_max_glsl_kb), 0));
  options.asyncCacheReads = Deko3DAsyncCacheReadsOn();
  options.vtxSlotBound = REXCVAR_GET(asura_deko3d_vtx_slot_bound);
  options.userClipEnable = Deko3DUserClipEnable();
  options.depthResolve = Deko3DDepthResolveOn();
  options.depthResolveLazy = Deko3DDepthResolveLazyOn();
  options.diagBarriers = REXCVAR_GET(sasrt_deko3d_diag_barriers);
  options.descriptorCache = REXCVAR_GET(lo_deko3d_descriptor_cache);
  options.relaxedDescriptorCounters = REXCVAR_GET(lo_deko3d_relaxed_descriptor_counters);
  options.vtxStateChecked = REXCVAR_GET(asura_deko3d_vtx_state_dedupe);
  options.commandSlack = REXCVAR_GET(eot_deko3d_command_slack);
  options.bindlessTracked = REXCVAR_GET(eot_deko3d_bindless_tracked);
  options.emptiedSlotSize = REXCVAR_GET(eot_deko3d_emptied_slot_size);
  options.blendWordsNeeded = REXCVAR_GET(dmc_deko3d_blend_words_needed);
  options.srgbRegisterKept = REXCVAR_GET(dmc_deko3d_srgb_register_kept);
  options.nameThread = &banjo::renut_gpu::NameHostThread;
  plume::Deko3DSetOptions(options);
  REXLOG_INFO("[deko3d] barriers: merge {}, lean {}, copy runs without barriers {}, diagnostic {}", options.mergeBarriers,
              options.leanBarriers, options.copyRunBarriers, options.diagBarriers);
  sasrt::gpu_round::ApplyPlume();
  plume::Deko3DSetMemoryPressureCallback(+[] { ::renut::gpu::ReleaseSpareBuffersNow(); });
  plume::Deko3DSetGpuRegion(Deko3DGpuRegionOn());
  plume::Deko3DSetVertexBufferDedupe(Deko3DVtxDedupeOn());
  plume::Deko3DSetTextureSkip(Deko3DTextureSkipOn());
  plume::Deko3DSetProvisionalCount(Deko3DProvisionalCountOn());
  LoadCache();
  PreloadTargetBlocks();
  plume::SetDeko3DShaderCacheContains([](uint64_t key) {
    DkshCache &c = g_cache;
    std::lock_guard<std::mutex> lock(c.mutex);
    return c.file != nullptr && c.index.count(key) != 0;
  });
  plume::SetDeko3DShaderCache(
      [](uint64_t key, std::vector<uint8_t> &dksh) {
        DkshCache &c = g_cache;
        if (DkshUnlockedReadsOn()) {
          long offset = 0;
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            auto it = c.index.find(key);
            if (it == c.index.end() || !c.file) {
              c.misses++;
              return false;
            }
            offset = it->second.first;
            dksh.resize(it->second.second);
          }
          DkshUnpacked unpacked;
          if (ReadDkshUnlocked(c.path, offset, dksh, c.dict, unpacked)) {
            const uint64_t n = g_dksh_unlocked_reads.fetch_add(1, std::memory_order_relaxed) + 1;
            std::lock_guard<std::mutex> lock(c.mutex);
            c.hits++;
            if (unpacked.bytes) {
              c.unpacked++;
              c.unpacked_bytes += unpacked.bytes;
              c.unpack_ns += unpacked.ns;
            }
            if (n == 1 || ((n & (n - 1)) == 0 && n >= 1024))
              REXLOG_INFO("[deko3d] DKSH cache reads without its lock (renut_dksh_unlocked_reads): {}, {} under it",
                          n, g_dksh_locked_reads.load(std::memory_order_relaxed));
            return true;
          }
          g_dksh_locked_reads.fetch_add(1, std::memory_order_relaxed);
        }
        std::lock_guard<std::mutex> lock(c.mutex);
        auto it = c.index.find(key);
        if (it == c.index.end() || !c.file) {
          c.misses++;
          return false;
        }
        dksh.resize(it->second.second);
        uint32_t magic = 0;
        bool read = false;
        {
          std::lock_guard<std::mutex> file_lock(c.file_mutex);
          read = std::fseek(c.file, it->second.first, SEEK_SET) == 0 &&
                 std::fread(dksh.data(), 1, dksh.size(), c.file) == dksh.size();
        }
        if (!read ||
            (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic != kDkshMagic && magic != kZstdMagic)) {
          c.misses++;
          c.index.erase(it);
          return false;
        }
        if (magic == kZstdMagic) {
          const auto t0 = std::chrono::steady_clock::now();
          c.frame.swap(dksh);
          const unsigned long long n = ZSTD_getFrameContentSize(c.frame.data(), c.frame.size());
          bool ok = c.dict && c.dctx && n != ZSTD_CONTENTSIZE_UNKNOWN && n != ZSTD_CONTENTSIZE_ERROR && n >= 64 &&
                    n <= (16u << 20);
          if (ok) {
            dksh.resize(size_t(n));
            const size_t got = ZSTD_decompress_usingDDict(c.dctx, dksh.data(), dksh.size(), c.frame.data(),
                                                          c.frame.size(), c.dict);
            ok = !ZSTD_isError(got) && got == n && (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic == kDkshMagic);
          }
          if (!ok) {
            REXLOG_WARN("[deko3d] DKSH cache {}: record {:016X} did not unpack; compiled again", c.path, key);
            c.misses++;
            c.index.erase(it);
            return false;
          }
          c.unpacked++;
          c.unpacked_bytes += n;
          c.unpack_ns += uint64_t(
              std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
        c.hits++;
        return true;
      },
      [](uint64_t key, const std::vector<uint8_t> &dksh) {
        DkshCache &c = g_cache;
        if (DkshStoreUnlockedOn()) {
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            if (!c.file || c.read_only || c.index.count(key) || dksh.size() < 64 || !c.storing.insert(key).second)
              return;
          }
          const uint32_t size = uint32_t(dksh.size());
          std::vector<uint8_t> record(12 + dksh.size());
          std::memcpy(record.data(), &key, sizeof(key));
          std::memcpy(record.data() + 8, &size, sizeof(size));
          std::memcpy(record.data() + 12, dksh.data(), dksh.size());
          long at = 0;
          bool written = false;
          {
            std::lock_guard<std::mutex> file_lock(c.file_mutex);
            at = c.end;
            written = std::fseek(c.file, at, SEEK_SET) == 0 &&
                      std::fwrite(record.data(), 1, record.size(), c.file) == record.size() && std::fflush(c.file) == 0;
            if (written)
              c.end += long(record.size());
          }
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            c.storing.erase(key);
            if (written) {
              c.index[key] = {at + 12, size};
              c.added++;
            } else if (!c.read_only) {
              REXLOG_WARN("[deko3d] DKSH cache {}: a record could not be written; no more are", c.path);
              c.read_only = true;
            }
          }
          if (written) {
            c.dirty.store(true, std::memory_order_release);
            if (!c.sync_started.exchange(true, std::memory_order_acq_rel))
              new std::thread(DkshCacheSyncMain, &c);
          }
          return;
        }
        std::lock_guard<std::mutex> lock(c.mutex);
        if (!c.file || c.read_only || c.index.count(key) || dksh.size() < 64)
          return;
        const uint32_t size = uint32_t(dksh.size());
        std::vector<uint8_t> record(12 + dksh.size());
        std::memcpy(record.data(), &key, sizeof(key));
        std::memcpy(record.data() + 8, &size, sizeof(size));
        std::memcpy(record.data() + 12, dksh.data(), dksh.size());
        std::lock_guard<std::mutex> file_lock(c.file_mutex);
        if (std::fseek(c.file, c.end, SEEK_SET) == 0 &&
            std::fwrite(record.data(), 1, record.size(), c.file) == record.size() && std::fflush(c.file) == 0) {
          c.index[key] = {c.end + 12, size};
          c.end += long(record.size());
          c.added++;
          fsync(fileno(c.file));
        }
        else {
          REXLOG_WARN("[deko3d] DKSH cache {}: a record could not be written; no more are", c.path);
          c.read_only = true;
        }
      });
}

void TraceFrameBoundary() {
  if (::renut::gpu::gpu_profile::FrameDiagActive())
    return;
  static const bool on = REXCVAR_GET(sasrt_deko3d_diag_trace);
  if (!on)
    return;
  static uint64_t frame = 0;
  ++frame;
  if (plume::g_deko3dTrace) {
    plume::g_deko3dTrace = false;
    const std::string text = plume::Deko3DTraceTake();
    REXLOG_INFO("[deko3d trace] frame {} ({} characters; B barrier P/F/X + causes r read c copy C colour d depth o other "
                "b buffer k compute m merged + i texture cache, D draw, X dispatch, T colour:depth bind, Cc/Cd clear, Z "
                "depth decompression, K copy engine, I descriptor invalidation, E list end):",
                frame - 1, text.size());
    for (size_t at = 0; at < text.size(); at += 3000)
      REXLOG_INFO("[deko3d trace] {}", text.substr(at, 3000));
  } else if (frame % 600 == 0) {
    plume::Deko3DTraceTake();
    plume::g_deko3dTrace = true;
  }
}

std::string BarrierCauses() {
  if (!REXCVAR_GET(sasrt_deko3d_diag_barriers))
    return {};
  const plume::Deko3DStats &st = plume::GetDeko3DStats();
  std::vector<std::pair<uint64_t, uint32_t>> all;
  for (uint32_t m = 0; m < 3; ++m)
    for (uint32_t w = 0; w < 256; ++w)
      if (const uint64_t n = st.barrierWhy[m][w].load(std::memory_order_relaxed))
        all.emplace_back(n, (m << 8) | w);
  std::sort(all.rbegin(), all.rend());
  static const char *const kModes[3] = {"primitives", "fragments", "full"};
  static const char *const kWhy[8] = {"read", "copy", "colour", "depth", "other", "buffer", "compute", "merged"};
  std::string text = "; barrier causes (sasrt_deko3d_diag_barriers):";
  for (size_t i = 0; i < all.size() && i < 16; ++i) {
    text += fmt::format(" {} {}", all[i].first, kModes[all[i].second >> 8]);
    const uint32_t w = all[i].second & 255;
    if (!w)
      text += " (none)";
    for (uint32_t b = 0; b < 8; ++b)
      if ((w >> b) & 1)
        text += fmt::format("{}{}", (w & ((1u << b) - 1)) ? "+" : " ", kWhy[b]);
    text += ',';
  }
  auto n = [](const std::atomic<uint64_t> &c) { return c.load(std::memory_order_relaxed); };
  text += fmt::format(" census: {} descriptor invalidations, {} code invalidations, {} framebuffer binds ({} depth "
                      "target changes), {} lists, {} dispatches, {} clears",
                      n(st.diagDescInvalidates), n(st.diagCodeInvalidates), n(st.diagFramebufferBinds),
                      n(st.diagDepthChanges), n(st.diagListEnds), n(st.diagDispatches), n(st.diagClears));
  return text;
}

std::string ReportBody(const plume::Deko3DStats &st, uint64_t compiles);

}
namespace renut::gpu {
uint64_t SsasrRoundUrgentBuilds();
}
namespace banjo::renut_gpu::deko3d {

std::string Report() {
  SaveTargetPeak();
  const plume::Deko3DStats &st = plume::GetDeko3DStats();
  return ReportBody(st, st.shaderCompiles) +
         fmt::format("; specialised pipelines a draw asked for, their variants compiled at once "
                     "(ssasr_gpu_round_urgent): {}",
                     renut::gpu::SsasrRoundUrgentBuilds()) +
         BarrierCauses();
}

std::string ReportBody(const plume::Deko3DStats &st, uint64_t compiles) {
  std::string r = fmt::format("deko3d: {} draws ({} through the address window), {} pipeline binds ({} state binds), bound "
                     "textures {} read, {} skipped (A/B 39); uam {} compiles (avg {:.0f} ms, {} failed; "
                     "{} stages given the generic variant meanwhile, {} compiled and {} read from the cache in the background, {} "
                     "swapped in; blocking: {} a draw "
                     "waited for ({:.0f} ms in all, boost mode {} times for {:.0f} ms), {} the prebuild waited for; "
                     "background rests {:.1f} s), "
                     "DKSH cache {} hits, {} added, {} unpacked ({} MB in {:.0f} ms), {} syncs (max {:.0f} ms); memory: images {} MB, buffers {} MB, code {} KB, commands {} KB; "
                     "barriers: {} primitives, {} fragments, {} full ({} invalidating textures); copy and 2D engines: {} "
                     "buffer copies, {} texture uploads, {} readbacks, {} image copies, {} resolves, {} blits; multisampled pipelines {} ({} with alpha to coverage, {} given the standard sample positions: banjo_deko3d_msaa_positions); indexed strips drawn with primitive restart {} (banjo_deko3d_strip_restart); compiles a draw waited for made in one pass {} (banjo_deko3d_fast_first_compile)",
                     st.draws.load(), st.windowDraws.load(), st.pipelineBinds.load(), st.stateBinds.load(),
                     st.textureRuns.load(), st.textureSkips.load(), compiles,
                     compiles ? double(st.shaderCompileNs.load()) / 1e6 / double(compiles) : 0.0,
                     st.shaderCompileFailures.load(), st.variantFallbacks.load(), st.variantBackground.load() - st.variantCacheReadsBackground.load(),
                     st.variantCacheReadsBackground.load(),
                     st.variantUpgrades.load(), st.compileWaits.load(), double(st.compileWaitNs.load()) / 1e6,
                     st.compileBoosts.load(), double(st.compileBoostNs.load()) / 1e6, st.compileBackgroundWaits.load(),
                     double(st.backgroundRestNs.load()) / 1e9, g_cache.hits, g_cache.added, g_cache.unpacked, g_cache.unpacked_bytes >> 20,
                     double(g_cache.unpack_ns) / 1e6, g_cache.syncs.load(), double(g_cache.sync_max_ns.load()) / 1e6,
                     st.imageBytes.load() >> 20,
                     st.bufferBytes.load() >> 20, st.codeBytes.load() >> 10, st.commandBytes.load() >> 10,
                     st.barriersPrimitives.load(), st.barriersFragments.load(), st.barriersFull.load(),
                     st.barriersImageInvalidate.load(), st.copyBuffer.load(), st.copyUpload.load(), st.copyReadback.load(),
                     st.copyImage.load(), st.copyResolve.load(), st.copyBlit.load(), st.msaaPipelines.load(),
                     st.msaaAlphaToCoverage.load(), st.msaaPositioned.load(), st.stripRestartDraws.load(),
                     st.fastCompiles.load());
  if (Deko3DDepthResolveOn())
    r += fmt::format("; depth decompresses (sasrt_deko3d_depth_resolve): {} where the target was bound, {} left for "
                     "later, {} done later for a read", st.depthResolvesBound.load(), st.depthResolvesDeferred.load(),
                     st.depthResolvesLater.load());
  r += fmt::format("; descriptor writes {} ({} from the cache: lo_deko3d_descriptor_cache)", st.descriptorWrites.load(),
                   st.descriptorCacheHits.load());
  r += fmt::format("; provisional pipeline binds {} ({} drawn with a generic variant still)", st.provisionalBinds.load(),
                   st.provisionalWaiting.load());
  if (const uint64_t rechecks = st.compileRecheckHits.load())
    r += fmt::format("; compiles read from the cache, another job's (banjo_deko3d_compile_recheck): {}", rechecks);
  return r;
}

void PrepareListedVariants() {
  static std::atomic<bool> ran{false};
  if (ran.exchange(true))
    return;
  const std::string name = REXCVAR_GET(s4ep2_prepare_shaders_list);
  if (name.empty())
    return;
  ShaderPrepProgress &prog = ShaderPrep();
  const std::string path = NextToShaders(name).string();
  std::ifstream in(path);
  if (!in) {
    REXLOG_INFO("[shader prep] no {}: no shaders prepared before the game (they compile as they are first drawn)", path);
    return;
  }
  struct Line {
    uint64_t hash = 0;
    std::vector<plume::RenderSpecConstant> constants;
  };
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    if (text.size() < 19 || (text.compare(0, 3, "vs_") != 0 && text.compare(0, 3, "ps_") != 0))
      continue;
    Line l;
    l.hash = std::strtoull(text.substr(3, 16).c_str(), nullptr, 16);
    size_t at = text.find(' ', 19);
    while (at != std::string::npos && at + 1 < text.size()) {
      const size_t eq = text.find('=', at + 1);
      if (eq == std::string::npos)
        break;
      const size_t end = text.find(',', eq + 1);
      const uint32_t id = uint32_t(std::strtoul(text.substr(at + 1, eq - at - 1).c_str(), nullptr, 10));
      const uint32_t value = uint32_t(
          std::strtoul(text.substr(eq + 1, end == std::string::npos ? std::string::npos : end - eq - 1).c_str(), nullptr,
                       10));
      l.constants.emplace_back(id, value);
      at = end;
    }
    lines.push_back(std::move(l));
  }
  plume::RenderDevice *device = nullptr;
  for (int i = 0; i < 100 && !(device = ::renut::gpu::Video::Device()); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  if (!device || lines.empty()) {
    REXLOG_WARN("[shader prep] {} lines in {}, device {}: nothing prepared", lines.size(), path,
                device ? "ready" : "missing");
    return;
  }
  prog.total.store(uint32_t(lines.size()));
  prog.active.store(true);
  const auto start = std::chrono::steady_clock::now();
  std::unordered_map<uint64_t, std::unique_ptr<plume::RenderShader>> shaders;
  for (const Line &l : lines) {
    auto it = shaders.find(l.hash);
    if (it == shaders.end())
      it = shaders.emplace(l.hash, CreateGameShader(device, l.hash)).first;
    bool compiled = false;
    const bool ok = it->second && plume::Deko3DPrepareVariant(device, it->second.get(), l.constants.data(),
                                                              uint32_t(l.constants.size()), &compiled);
    if (!ok)
      prog.failed.fetch_add(1);
    if (compiled)
      prog.compiled.fetch_add(1);
    prog.done.fetch_add(1);
  }
  SaveShaderCache();
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  REXLOG_INFO("[shader prep] prepared before the game: {} variants of {} shaders in {:.1f} s; {} compiled on the "
              "console (the rest from deko3d_shaders.bin), {} failed (s4ep2_prepare_shaders_list {})",
              lines.size(), shaders.size(), seconds, prog.compiled.load(), prog.failed.load(), name);
  prog.active.store(false);
}

#else

void PrepareListedVariants() {}
std::unique_ptr<plume::RenderShader> CreateGameShader(plume::RenderDevice *, uint64_t) { return nullptr; }
void InstallShaderCache() {}
std::string Report() { return {}; }

#endif

ShaderPrepProgress &ShaderPrep() {
  static ShaderPrepProgress p;
  return p;
}

bool BoolSpecMask(uint64_t hash, uint32_t mask[8]) {
  const PackageEntry *e = Find(OpenInstalled(), hash);
  if (!e)
    e = Find(Open(), hash);
  if (!e)
    return false;
  std::memcpy(mask, e->boolMask, sizeof(e->boolMask));
  return true;
}

void SaveShaderCache() {
  std::lock_guard<std::mutex> lock(g_cache.mutex);
  std::lock_guard<std::mutex> file_lock(g_cache.file_mutex);
  if (g_cache.file) {
    std::fflush(g_cache.file);
    fsync(fileno(g_cache.file));
  }
}

}
