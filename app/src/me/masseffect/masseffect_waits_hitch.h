#pragma once

#include <atomic>
#include <cstdint>

namespace masseffect::waits {

inline std::atomic<uint64_t> g_bytes_fingerprint{0};
inline std::atomic<uint64_t> g_postponed_fingerprints{0};

inline std::atomic<uint64_t> g_ns_textures{0};
inline std::atomic<uint64_t> g_textures_uploads{0};
inline std::atomic<uint64_t> g_bytes_uploaded{0};
inline std::atomic<uint64_t> g_created_textures{0};
inline std::atomic<uint64_t> g_ns_raw_fingerprint{0};
inline std::atomic<uint64_t> g_ns_data_fingerprint{0};
inline std::atomic<uint64_t> g_ns_waiting_copies{0};
inline std::atomic<uint64_t> g_waits_copies{0};
inline std::atomic<uint64_t> g_ns_helping_copies{0};
inline std::atomic<uint64_t> g_helped_copies{0};
inline std::atomic<uint64_t> g_ns_create_textures{0};
inline std::atomic<uint64_t> g_ns_waiting_bindings{0};
inline std::atomic<uint64_t> g_bound_textures_thread{0};

}
