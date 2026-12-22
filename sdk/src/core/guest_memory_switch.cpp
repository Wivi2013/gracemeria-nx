#if defined(__SWITCH__)

#include "guest_memory_switch.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include <algorithm>
#include <memory>
#include <map>
#include <set>
#include <atomic>
#include <mutex>
#include <vector>

namespace {

constexpr size_t kPageSize  = 0x1000;
constexpr size_t kBlockSize = 0x200000;

bool g_window_blocks = true;

std::atomic<uint64_t> g_block_retries{0};

constexpr size_t AlignDown(size_t v, size_t a) { return v & ~(a - 1); }
constexpr size_t AlignUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

struct Chunk {
    size_t offset;
    size_t length;
    void*  backing;
    void*  shadow;
};

struct View {
    uint8_t* base;
    size_t   offset;
    size_t   length;
};

struct Span {
    size_t   win_off;
    uint8_t* src;
    size_t   len;
};

std::atomic<size_t> g_size_fast{0};

std::atomic<uint8_t*> g_base_fast{nullptr};

struct State {
    std::mutex mutex;
    uint8_t* base = nullptr;
    size_t   size = 0;
    VirtmemReservation* reservation = nullptr;

    std::vector<View> views;
    std::map<size_t, Chunk> chunks;
    std::map<size_t, RexGmAccess> protection;
    std::set<std::pair<size_t, size_t>> view_mapped;

    size_t   committed = 0;
    size_t   decommit_asked = 0, decommit_freed = 0;
    size_t   mapped = 0;
    uint32_t last_result = 0;
};

State& S() {
    static State s;
    return s;
}

Handle Proc() {
  const Handle h = envGetOwnProcessHandle();
  return h != INVALID_HANDLE ? h : CUR_PROCESS_HANDLE;
}

bool EagerViews() {
  static const bool eager = envGetOwnProcessHandle() == INVALID_HANDLE;
  return eager;
}

bool Intersect(size_t a, size_t al, size_t b, size_t bl, size_t* lo, size_t* hi) {
    const size_t l = a > b ? a : b;
    const size_t ea = a + al, eb = b + bl;
    const size_t h = ea < eb ? ea : eb;
    if (l >= h) return false;
    *lo = l;
    *hi = h;
    return true;
}

Chunk* ChunkAt(State& s, size_t offset) {
    auto it = s.chunks.upper_bound(offset);
    if (it == s.chunks.begin()) return nullptr;
    --it;
    Chunk& c = it->second;
    return (offset >= c.offset && offset < c.offset + c.length) ? &c : nullptr;
}

const View* ViewFor(State& s, uint64_t addr) {
    for (const View& v : s.views) {
        const uint64_t lo = reinterpret_cast<uint64_t>(v.base);
        if (addr >= lo && addr < lo + v.length) return &v;
    }
    return nullptr;
}

RexGmAccess AccessOf(State& s, size_t page_off) {
    auto it = s.protection.find(page_off);
    return it == s.protection.end() ? REX_GM_WRITE : it->second;
}

bool IsCommittedWindowAddress(State& s, uint64_t addr) {
    const View* v = ViewFor(s, addr);
    if (!v) return false;
    const size_t off = v->offset + static_cast<size_t>(addr - reinterpret_cast<uint64_t>(v->base));
    return ChunkAt(s, off) != nullptr;
}

enum class ReadOnly { kNoTry, kSi, kNo };
ReadOnly g_read_only = ReadOnly::kNoTry;

bool ProtectWithPermissions(uint8_t* page, bool read_only) {
    if (g_read_only == ReadOnly::kNo) return false;

    const Result rc = svcSetProcessMemoryPermission(
        Proc(), reinterpret_cast<u64>(page), kPageSize, read_only ? Perm_R : Perm_Rw);
    if (R_FAILED(rc)) {
        if (g_read_only == ReadOnly::kNoTry) {
            g_read_only = ReadOnly::kNo;
        }
        return false;
    }
    g_read_only = ReadOnly::kSi;
    return true;
}
std::atomic<uint64_t> g_unmap_page_fallbacks{0}, g_unmap_page_failures{0};

void UnmapRangeOrPages(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off, Proc(), reinterpret_cast<u64>(src), len))) {
        s.mapped -= len;
        return;
    }
    g_unmap_page_fallbacks.fetch_add(1, std::memory_order_relaxed);
    for (size_t p = 0; p < len; p += kPageSize) {
        if (R_SUCCEEDED(svcUnmapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize)))
            s.mapped -= kPageSize;
        else
            g_unmap_page_failures.fetch_add(1, std::memory_order_relaxed);
    }
}

void UnmapWindowRange(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (g_read_only == ReadOnly::kSi) {
        UnmapRangeOrPages(s, win_off, src, len);
        return;
    }
    const size_t end = win_off + len;
    size_t cur = win_off;
    auto it = s.protection.lower_bound(cur);
    while (cur < end) {
        if (it != s.protection.end() && it->first == cur) {
            cur += kPageSize;
            ++it;
            continue;
        }
        const size_t stop = (it != s.protection.end() && it->first < end) ? it->first : end;
        UnmapRangeOrPages(s, cur, src + (cur - win_off), stop - cur);
        cur = stop;
    }
}

bool MapWindowRangeReadOnly(State& s, size_t win_off, uint8_t* src, size_t len) {
    const Result rc =
        svcMapProcessMemory(s.base + win_off, Proc(), reinterpret_cast<u64>(src), len);
    if (R_FAILED(rc)) {
        s.last_result = rc;
        return false;
    }
    s.mapped += len;
    for (auto it = s.protection.lower_bound(win_off);
         it != s.protection.end() && it->first < win_off + len; ++it) {
        ProtectWithPermissions(s.base + it->first, true);
    }
    return true;
}

bool MapWindowRange(State& s, size_t win_off, uint8_t* src, size_t len) {
    if (g_read_only == ReadOnly::kSi) {
        return MapWindowRangeReadOnly(s, win_off, src, len);
    }
    const size_t end = win_off + len;
    size_t cur = win_off;
    auto it = s.protection.lower_bound(cur);
    while (cur < end) {
        if (it != s.protection.end() && it->first == cur) {
            cur += kPageSize;
            ++it;
            continue;
        }
        const size_t stop = (it != s.protection.end() && it->first < end) ? it->first : end;
        const Result rc = svcMapProcessMemory(s.base + cur, Proc(),
                                              reinterpret_cast<u64>(src + (cur - win_off)),
                                              stop - cur);
        if (R_FAILED(rc)) {
            s.last_result = rc;
            UnmapWindowRange(s, win_off, src, cur - win_off);
            return false;
        }
        s.mapped += stop - cur;
        cur = stop;
    }
    return true;
}

bool ViewIndexFor(State& s, uint64_t addr, size_t* out) {
    for (size_t i = 0; i < s.views.size(); i++) {
        const uint64_t lo = reinterpret_cast<uint64_t>(s.views[i].base);
        if (addr >= lo && addr < lo + s.views[i].length) { *out = i; return true; }
    }
    return false;
}

bool MapChunkIntoView(State& s, size_t view_index, const Chunk& c) {
    const View& v = s.views[view_index];
    size_t lo, hi;
    if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) return false;
    const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
    uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
    if (!MapWindowRange(s, win_off, src, hi - lo)) return false;
    s.view_mapped.insert({view_index, c.offset});
    return true;
}

std::atomic<uint64_t> g_pagewise_runs{0};
std::atomic<uint32_t> g_pagewise_first_rc{0};

bool MapChunkIntoViewPagewise(State& s, size_t view_index, const Chunk& c) {
    const View& v = s.views[view_index];
    size_t lo, hi;
    if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) return false;
    const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
    uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
    uint32_t expected = 0;
    g_pagewise_first_rc.compare_exchange_strong(expected, s.last_result ? s.last_result : 1u);
    size_t mapped = 0, skipped = 0;
    for (size_t p = 0; p < hi - lo; p += kPageSize) {
        const bool protected_page = s.protection.count(win_off + p) != 0;
        if (protected_page && g_read_only != ReadOnly::kSi) continue;
        if (R_SUCCEEDED(svcMapProcessMemory(s.base + win_off + p, Proc(), reinterpret_cast<u64>(src + p), kPageSize))) {
            s.mapped += kPageSize;
            mapped++;
            if (protected_page) ProtectWithPermissions(s.base + win_off + p, true);
        } else {
            skipped++;
        }
    }
    g_pagewise_runs.fetch_add(1, std::memory_order_relaxed);
    s.view_mapped.insert({view_index, c.offset});
    return mapped > 0 || skipped > 0;
}

void UnmapChunkFromViews(State& s, const Chunk& c) {
    for (size_t i = 0; i < s.views.size(); i++) {
        auto it = s.view_mapped.find({i, c.offset});
        if (it == s.view_mapped.end()) continue;
        const View& v = s.views[i];
        size_t lo, hi;
        if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) continue;
        const size_t win_off = static_cast<size_t>(v.base - s.base) + (lo - v.offset);
        uint8_t* src = static_cast<uint8_t*>(c.shadow) + (lo - c.offset);
        UnmapWindowRange(s, win_off, src, hi - lo);
        s.view_mapped.erase(it);
    }
}

void ReleaseChunk(const Chunk& c) {
    svcUnmapProcessCodeMemory(Proc(), reinterpret_cast<u64>(c.shadow),
                              reinterpret_cast<u64>(c.backing), c.length);
    free(c.backing);
}

}

extern "C" {

uint8_t* RexGmInit(size_t size) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.base) return s.base;

    virtmemLock();
    {
        const size_t extra = g_window_blocks ? kBlockSize : 0;
        const uintptr_t found = reinterpret_cast<uintptr_t>(virtmemFindAslr(size + extra, kBlockSize));
        if (found) s.base = reinterpret_cast<uint8_t*>(g_window_blocks ? AlignUp(found, kBlockSize) : found);
    }
    if (s.base) s.reservation = virtmemAddReservation(s.base, size);
    virtmemUnlock();

    if (!s.base || !s.reservation) {
        s.base = nullptr;
        return nullptr;
    }
    s.size = size;
    g_size_fast.store(size, std::memory_order_release);
    g_base_fast.store(s.base, std::memory_order_release);
    return s.base;
}

void RexGmShutdown(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);

    for (auto& kv : s.chunks) {
        UnmapChunkFromViews(s, kv.second);
        ReleaseChunk(kv.second);
    }
    s.chunks.clear();
    s.views.clear();
    s.protection.clear();
    s.committed = 0;
    s.mapped = 0;

    if (s.reservation) {
        virtmemLock();
        virtmemRemoveReservation(s.reservation);
        virtmemUnlock();
        s.reservation = nullptr;
    }
    s.base = nullptr;
    s.size = 0;
    g_base_fast.store(nullptr, std::memory_order_release);
    g_size_fast.store(0, std::memory_order_release);
}

uint8_t* RexGmBase(void) { return g_base_fast.load(std::memory_order_acquire); }

size_t RexGmSize(void) { return g_size_fast.load(std::memory_order_acquire); }

bool RexGmWindowToOffset(uint64_t window_address, size_t* offset_out) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;
    const View* v = ViewFor(s, window_address);
    if (!v) return false;
    if (offset_out) {
        *offset_out =
            v->offset + static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(v->base));
    }
    return true;
}

size_t RexGmCommittedBytes(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.committed;
}

size_t RexGmChunkCount(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.chunks.size();
}

size_t RexGmMappedBytes(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.mapped;
}

int RexGmProtectionMode(void) {
    switch (g_read_only) {
        case ReadOnly::kSi: return 1;
        case ReadOnly::kNo: return 2;
        default: return 0;
    }
}

uint32_t RexGmLastResult(void) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.last_result;
}

void RexGmFallbacks(uint64_t* block_retries, uint64_t* pagewise_maps, uint64_t* unmap_fallbacks,
                    uint64_t* unmap_page_failures, uint32_t* first_map_failure) {
    *block_retries = g_block_retries.load(std::memory_order_relaxed);
    *pagewise_maps = g_pagewise_runs.load(std::memory_order_relaxed);
    *unmap_fallbacks = g_unmap_page_fallbacks.load(std::memory_order_relaxed);
    *unmap_page_failures = g_unmap_page_failures.load(std::memory_order_relaxed);
    *first_map_failure = g_pagewise_first_rc.load(std::memory_order_relaxed);
}

bool RexGmAddView(uint8_t* base, size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;
    if (base < s.base || static_cast<size_t>(base - s.base) + length > s.size)
        return false;

    const View v{base, offset, length};

    s.views.push_back(v);
    if (EagerViews()) {
        const size_t vi = s.views.size() - 1;
        for (const auto& [off, c] : s.chunks) {
            size_t lo, hi;
            if (Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi))
                MapChunkIntoView(s, vi, c);
        }
    }
    return true;
}

bool RexGmCommit(size_t offset, size_t length, RexGmAccess access) {
    (void)access;
    if (length == 0) return true;

    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const size_t begin = AlignDown(offset, kBlockSize);
    const size_t end   = std::min(AlignUp(offset + length, kBlockSize), s.size);

    size_t cur = begin;
    while (cur < end) {
        if (Chunk* existing = ChunkAt(s, cur)) {
            cur = existing->offset + existing->length;
            continue;
        }

        size_t gap_end = end;
        auto sig = s.chunks.upper_bound(cur);
        if (sig != s.chunks.end() && sig->second.offset < gap_end)
            gap_end = sig->second.offset;

        const size_t sz = gap_end - cur;
        const size_t align = (sz >= kBlockSize && (cur & (kBlockSize - 1)) == 0)
                                 ? kBlockSize : kPageSize;

        void* backing = memalign(align, sz);
        if (!backing) {
            s.last_result = REX_GM_ERR_NOMEM;
            return false;
        }
        memset(backing, 0, sz);

        constexpr Result kOutOfBlocks = 0xCE01;
        void* shadow = nullptr;
        Result rc = 0;
        for (int attempt = 0;; ++attempt) {
            virtmemLock();
            shadow = virtmemFindCodeMemory(sz, align);
            rc = shadow ? svcMapProcessCodeMemory(Proc(), reinterpret_cast<u64>(shadow),
                                                  reinterpret_cast<u64>(backing), sz)
                        : 0;
            virtmemUnlock();
            if (!shadow || rc != kOutOfBlocks || attempt >= 50) break;
            g_block_retries.fetch_add(1, std::memory_order_relaxed);
            svcSleepThread(100000000);
        }

        if (!shadow) {
            free(backing);
            s.last_result = REX_GM_ERR_NOCODEVA;
            return false;
        }
        if (R_FAILED(rc)) {
            free(backing);
            s.last_result = rc;
            return false;
        }

        for (int attempt = 0;; ++attempt) {
            rc = svcSetProcessMemoryPermission(Proc(), reinterpret_cast<u64>(shadow), sz, Perm_Rw);
            if (rc != kOutOfBlocks || attempt >= 50) break;
            g_block_retries.fetch_add(1, std::memory_order_relaxed);
            svcSleepThread(100000000);
        }
        if (R_FAILED(rc)) {
            svcUnmapProcessCodeMemory(Proc(), reinterpret_cast<u64>(shadow),
                                      reinterpret_cast<u64>(backing), sz);
            free(backing);
            s.last_result = rc;
            return false;
        }

        const Chunk c{cur, sz, backing, shadow};
        s.chunks[cur] = c;
        s.committed += sz;
        if (EagerViews()) {
            for (size_t vi = 0; vi < s.views.size(); vi++) {
                size_t lo, hi;
                if (Intersect(c.offset, c.length, s.views[vi].offset, s.views[vi].length, &lo, &hi))
                    MapChunkIntoView(s, vi, c);
            }
        }

        cur = gap_end;
    }
    return true;
}

bool RexGmFaultIn(uint64_t window_address) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    size_t vi = 0;
    if (!ViewIndexFor(s, window_address, &vi)) return false;

    const size_t win_off =
        static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(s.base));
    if (s.protection.find(AlignDown(win_off, kPageSize)) != s.protection.end()) return false;

    const size_t off = s.views[vi].offset +
                       static_cast<size_t>(window_address -
                                           reinterpret_cast<uint64_t>(s.views[vi].base));
    Chunk* c = ChunkAt(s, off);
    if (!c) return false;
    if (s.view_mapped.count({vi, c->offset}) != 0) return false;
    if (MapChunkIntoView(s, vi, *c)) return true;
    return MapChunkIntoViewPagewise(s, vi, *c);
}

void RexGmDecommitFigures(size_t* committed, size_t* chunks, size_t* asked, size_t* freed) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    *committed = s.committed;
    *chunks = s.chunks.size();
    *asked = s.decommit_asked;
    *freed = s.decommit_freed;
}

bool RexGmDecommit(size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const size_t begin = AlignDown(offset, kPageSize);
    const size_t end   = AlignUp(offset + length, kPageSize);
    s.decommit_asked += end - begin;

    for (auto it = s.chunks.begin(); it != s.chunks.end();) {
        const Chunk c = it->second;
        if (c.offset >= begin && c.offset + c.length <= end) {
            UnmapChunkFromViews(s, c);
            ReleaseChunk(c);
            s.committed -= c.length;
            s.decommit_freed += c.length;
            it = s.chunks.erase(it);
        } else {
            ++it;
        }
    }
    return true;
}

bool RexGmZero(size_t offset, size_t length) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base || !length) return false;
    const size_t begin = offset, end = offset + length;
    for (auto& entry : s.chunks) {
        const Chunk& c = entry.second;
        const size_t lo = std::max(begin, c.offset);
        const size_t hi = std::min(end, c.offset + c.length);
        if (lo < hi && c.shadow) {
            memset(static_cast<uint8_t*>(c.shadow) + (lo - c.offset), 0, hi - lo);
        }
    }
    return true;
}

bool RexGmProtect(uint8_t* address, size_t length, RexGmAccess access, RexGmAccess* out_old) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const uint64_t addr  = reinterpret_cast<uint64_t>(address);
    const uint64_t wbase = reinterpret_cast<uint64_t>(s.base);
    if (addr < wbase || addr + length > wbase + s.size) return false;

    const size_t begin = AlignDown(static_cast<size_t>(addr - wbase), kPageSize);
    const size_t end   = AlignUp(static_cast<size_t>(addr - wbase) + length, kPageSize);

    if (out_old) *out_old = AccessOf(s, begin);

    if (EagerViews()) return true;

    const bool must_be = (access == REX_GM_WRITE);

    if (must_be) {
        auto it = s.protection.lower_bound(begin);
        if (it == s.protection.end() || it->first >= end) return true;
    }

    for (size_t p = begin; p < end; p += kPageSize) {
        const bool was = (AccessOf(s, p) == REX_GM_WRITE);

        if (was != must_be) {
            if (const View* v = ViewFor(s, wbase + p)) {
                const size_t off_mapping =
                    v->offset + (p - static_cast<size_t>(v->base - s.base));
                size_t vi = 0;
                Chunk* c = ChunkAt(s, off_mapping);
                const bool in_view = c != nullptr && ViewIndexFor(s, wbase + p, &vi) &&
                                      s.view_mapped.count({vi, c->offset}) != 0;
                if (in_view) {
                    const u64 src = reinterpret_cast<u64>(
                        static_cast<uint8_t*>(c->shadow) + (off_mapping - c->offset));
                    if (!ProtectWithPermissions(s.base + p, was)) {
                        const Result rc =
                            was ? svcUnmapProcessMemory(s.base + p, Proc(), src, kPageSize)
                                   : svcMapProcessMemory(s.base + p, Proc(), src, kPageSize);
                        if (R_FAILED(rc)) {
                            s.last_result = rc;
                            return false;
                        }
                        if (was) s.mapped -= kPageSize;
                        else s.mapped += kPageSize;
                    }
                }
            }
        }

        if (must_be) s.protection.erase(p);
        else s.protection[p] = access;
    }
    return true;
}

bool RexGmQueryProtect(uint8_t* address, size_t* length, RexGmAccess* out_access) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return false;

    const uint64_t addr  = reinterpret_cast<uint64_t>(address);
    const uint64_t wbase = reinterpret_cast<uint64_t>(s.base);
    if (addr < wbase || addr >= wbase + s.size) return false;

    const size_t begin = AlignDown(static_cast<size_t>(addr - wbase), kPageSize);

    if (!IsCommittedWindowAddress(s, wbase + begin)) {
        if (out_access) *out_access = REX_GM_NONE;
        if (length) *length = kPageSize;
        return true;
    }

    const RexGmAccess a = AccessOf(s, begin);
    if (out_access) *out_access = a;

    size_t max = (length && *length) ? *length : kPageSize;
    if (begin + max > s.size) max = s.size - begin;

    size_t p = begin;
    const size_t cap = begin + max;
    while (p < cap && AccessOf(s, p) == a && IsCommittedWindowAddress(s, wbase + p))
        p += kPageSize;
    if (length) *length = p - begin;
    return true;
}

void* RexGmShadowFor(uint64_t window_address) {
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.base) return nullptr;

    const View* v = ViewFor(s, window_address);
    if (!v) return nullptr;

    const size_t off_mapping =
        v->offset + static_cast<size_t>(window_address - reinterpret_cast<uint64_t>(v->base));
    Chunk* c = ChunkAt(s, off_mapping);
    if (!c) return nullptr;

    return static_cast<uint8_t*>(c->shadow) + (off_mapping - c->offset);
}

}

extern "C" char _start;

namespace {

constexpr size_t kChaseLines = 2048;

size_t LineOfPage(size_t i) { return static_cast<size_t>((u64(i + 1) * 0x9E3779B97F4A7C15ull) >> 58); }

double ChaseNs(const uintptr_t* addrs, size_t n) {
    u64 best = ~u64(0);
    u64 dep = 0;
    for (int pass = 0; pass < 9; pass++) {
        const u64 start = armGetSystemTick();
        for (size_t i = 0; i < n; i++) {
            u64 value;
            __asm__ volatile(
                "ldr %[v], [%[a], %[d]]\n"
                "and %[d], %[v], xzr\n"
                : [v] "=&r"(value), [d] "+r"(dep)
                : [a] "r"(addrs[i])
                : "memory");
        }
        const u64 ticks = armGetSystemTick() - start;
        if (pass > 0 && ticks < best) best = ticks;
    }
    return double(armTicksToNs(best)) / double(n);
}

double FetchNs(const uintptr_t* addrs, size_t n) {
    u64 best = ~u64(0);
    for (int pass = 0; pass < 9; pass++) {
        const u64 start = armGetSystemTick();
        for (size_t i = 0; i < n; i++) reinterpret_cast<void (*)()>(addrs[i])();
        const u64 ticks = armGetSystemTick() - start;
        if (pass > 0 && ticks < best) best = ticks;
    }
    return double(armTicksToNs(best)) / double(n);
}

void Shuffle(std::vector<uintptr_t>& a) {
    u64 x = 0x9E3779B97F4A7C15ull;
    for (size_t i = a.size(); i > 1; i--) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::swap(a[i - 1], a[x % i]);
    }
}

void EmitPair(void (*emit)(const char*), const char* what, double scattered, double grouped, size_t ns, size_t ng) {
    char line[160];
    snprintf(line, sizeof(line), "[tlb] %s: scattered %.1f ns, grouped %.1f ns, +%.1f ns (%zu and %zu lines)", what, scattered,
             grouped, scattered - grouped, ns, ng);
    emit(line);
}

void CodeAddresses(u64 va, u64 size, bool rets, std::vector<uintptr_t>& scattered, std::vector<uintptr_t>& grouped) {
    const size_t pages = size / kPageSize;
    const size_t stride = std::max<size_t>(1, pages / kChaseLines);
    constexpr u32 kRet = 0xD65F03C0;
    for (size_t i = 0; i < kChaseLines && i * stride < pages; i++) {
        const u64 page = va + i * stride * kPageSize;
        const u64 line = page + LineOfPage(i) * 64;
        if (!rets) {
            scattered.push_back(line);
            continue;
        }
        for (u64 at = line; at < page + kPageSize; at += 4) {
            if (*reinterpret_cast<const u32*>(at) == kRet) {
                scattered.push_back(at);
                break;
            }
        }
    }
    const u64 middle = va + (pages / 2) * kPageSize;
    const u64 end = va + size;
    if (!rets) {
        for (u64 at = middle; at + 64 <= end && grouped.size() < kChaseLines; at += 64) grouped.push_back(at);
        return;
    }
    for (u64 line = middle; line + 64 <= end && line < middle + 512 * kPageSize && grouped.size() < kChaseLines; line += 64) {
        for (u64 at = line; at < line + 64; at += 4) {
            if (*reinterpret_cast<const u32*>(at) == kRet) {
                grouped.push_back(at);
                break;
            }
        }
    }
}

}

extern "C" void RexGmSetWindowBlocks(bool on) { g_window_blocks = on; }

extern "C" void RexGmLatencyTest(void (*emit)(const char*)) {
    State& s = S();
    std::vector<uintptr_t> scattered, grouped;
    scattered.reserve(kChaseLines);
    grouped.reserve(kChaseLines);
    char line[160];
    snprintf(line, sizeof(line), "[tlb] window at 0x%llX: %s a 2 MB boundary", (unsigned long long)RexGmBase(),
             (reinterpret_cast<uintptr_t>(RexGmBase()) & (kBlockSize - 1)) ? "NOT on" : "on");
    emit(line);

    const size_t view_count = [&] {
        std::lock_guard<std::mutex> lock(s.mutex);
        return s.views.size();
    }();
    for (size_t vi = 0; vi < view_count; vi++) {
        scattered.clear();
        grouped.clear();
        double far = 0, near = 0;
        size_t view_start = 0;
        {
            std::lock_guard<std::mutex> lock(s.mutex);
            if (vi >= s.views.size()) break;
            const View& v = s.views[vi];
            view_start = static_cast<size_t>(v.base - s.base);
            for (const auto& kv : s.chunks) {
                const Chunk& c = kv.second;
                if (scattered.size() >= kChaseLines) break;
                if (!s.view_mapped.count({vi, c.offset})) continue;
                size_t lo, hi;
                if (!Intersect(c.offset, c.length, v.offset, v.length, &lo, &hi)) continue;
                const size_t win = view_start + (lo - v.offset);
                for (size_t off = 0; off + kPageSize <= hi - lo && scattered.size() < kChaseLines; off += kPageSize) {
                    if (s.protection.count(win + off)) continue;
                    const uintptr_t page = reinterpret_cast<uintptr_t>(s.base) + win + off;
                    scattered.push_back(page + LineOfPage(scattered.size()) * 64);
                    for (size_t l = 0; l < 64 && grouped.size() < kChaseLines; l++) grouped.push_back(page + l * 64);
                }
            }
            if (scattered.size() < kChaseLines / 2) continue;
            Shuffle(scattered);
            Shuffle(grouped);
            far = ChaseNs(scattered.data(), scattered.size());
            near = ChaseNs(grouped.data(), grouped.size());
        }
        char what[48];
        snprintf(what, sizeof(what), "game memory, view at +0x%zX", view_start);
        EmitPair(emit, what, far, near, scattered.size(), grouped.size());
    }

    MemoryInfo text = {}, ro = {};
    u32 page_info = 0;
    if (R_FAILED(svcQueryMemory(&text, &page_info, reinterpret_cast<u64>(&_start)))) return;
    scattered.clear();
    grouped.clear();
    CodeAddresses(text.addr, text.size, false, scattered, grouped);
    Shuffle(scattered);
    Shuffle(grouped);
    { const double f = ChaseNs(scattered.data(), scattered.size()), n = ChaseNs(grouped.data(), grouped.size());
      EmitPair(emit, "text, read", f, n, scattered.size(), grouped.size()); }
    scattered.clear();
    grouped.clear();
    CodeAddresses(text.addr, text.size, true, scattered, grouped);
    Shuffle(scattered);
    Shuffle(grouped);
    { const double f = FetchNs(scattered.data(), scattered.size()), n = FetchNs(grouped.data(), grouped.size());
      EmitPair(emit, "text, run", f, n, scattered.size(), grouped.size()); }
    if (R_SUCCEEDED(svcQueryMemory(&ro, &page_info, text.addr + text.size)) && ro.size >= 64 * kPageSize) {
        scattered.clear();
        grouped.clear();
        CodeAddresses(ro.addr, ro.size, false, scattered, grouped);
        Shuffle(scattered);
        Shuffle(grouped);
        const double f = ChaseNs(scattered.data(), scattered.size()), n = ChaseNs(grouped.data(), grouped.size());
        EmitPair(emit, "read-only data", f, n, scattered.size(), grouped.size());
        MemoryInfo rw = {};
        u64 at = ro.addr + ro.size;
        for (int k = 0; k < 3 && R_SUCCEEDED(svcQueryMemory(&rw, &page_info, at)) && rw.size &&
                        (rw.perm & Perm_Rw) != Perm_Rw;
             ++k)
            at = rw.addr + rw.size;
        if ((rw.perm & Perm_Rw) == Perm_Rw && rw.size >= 64 * kPageSize) {
            scattered.clear();
            grouped.clear();
            CodeAddresses(rw.addr, rw.size, false, scattered, grouped);
            Shuffle(scattered);
            Shuffle(grouped);
            const double f2 = ChaseNs(scattered.data(), scattered.size()), n2 = ChaseNs(grouped.data(), grouped.size());
            EmitPair(emit, "data and bss", f2, n2, scattered.size(), grouped.size());
        }
    }
    {
        const std::unique_ptr<u8[]> probe(new u8[64]);
        MemoryInfo heap = {};
        if (R_SUCCEEDED(svcQueryMemory(&heap, &page_info, reinterpret_cast<u64>(probe.get()))) &&
            (heap.perm & Perm_Rw) == Perm_Rw && heap.size >= 64 * kPageSize) {
            constexpr u64 kWindow = 64ull << 20;
            const u64 at = reinterpret_cast<u64>(probe.get());
            u64 lo = heap.addr, size = heap.size;
            if (size > kWindow) {
                lo = std::max<u64>(heap.addr, (at - std::min<u64>(at - heap.addr, kWindow / 2)) & ~u64(kPageSize - 1));
                size = std::min<u64>(kWindow, heap.addr + heap.size - lo);
            }
            scattered.clear();
            grouped.clear();
            CodeAddresses(lo, size, false, scattered, grouped);
            Shuffle(scattered);
            Shuffle(grouped);
            const double f3 = ChaseNs(scattered.data(), scattered.size()), n3 = ChaseNs(grouped.data(), grouped.size());
            char what[96];
            snprintf(what, sizeof(what), "host heap (type %u, %llu MB region, %llu MB of it)", unsigned(heap.type),
                     static_cast<unsigned long long>(heap.size >> 20), static_cast<unsigned long long>(size >> 20));
            EmitPair(emit, what, f3, n3, scattered.size(), grouped.size());
        }
    }
}

#endif
