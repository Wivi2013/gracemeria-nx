/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay & Rien Gupta, 2026 - Adapted for ReXGlue runtime (POSIX + macOS)
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <new>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/platform/env.h>
#include <rex/string.h>

#if defined(__SWITCH__)
#include <switch.h>
#include "guest_memory_switch.h"
#endif

REXCVAR_DEFINE_BOOL(filesystem_quick_listing, true, "Filesystem",
                    "Switch: a save or profile folder, and the content enumeration's folders, listed in one directory "
                    "read (names, types and sizes; each file's times read from the disk the first time they are asked "
                    "for). false: a stat per entry, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(filesystem_bounce_piece_mb, 4, "Filesystem",
                     "tw2de_nx: the Switch's file reads and writes go through a host buffer in pieces of this many MB "
                     "(1-16; 4 by default, 1 as before). Each piece is a request to the file system service (about 2.3 ms of fixed "
                     "cost on the console, tw2de_nx): 1 MB pieces cut a large read's speed by about a seventh, 4 MB "
                     "(masseffect_io_chunk_mb's size, which the reads are split into anyway) by none. Each reading thread "
                     "keeps a buffer of this size")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(filesystem_shared_handles, true, "Filesystem",
                    "Switch: every guest handle on a file outside the game's own (saves, profiles) shares one Horizon "
                    "descriptor, reopened read-write for the first writer: Horizon refuses a write open while another "
                    "open exists (The Sims 3's saves failed). false = a descriptor per handle, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(deadpool_listfiles_stat_type, true, "Filesystem",
                    "deadpool-nx: a folder listing checks stat's result and tells folders by stat's mode (d_type only "
                    "when stat fails: it can be DT_UNKNOWN, or DT_LNK for a link to a folder). false: d_type alone, and "
                    "a failed stat's fields used as they are, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(filesystem_bounce_guest_only, true, "Filesystem",
                    "tw2de_nx: only a buffer in the guest's memory goes through the host buffer (the file system refuses "
                    "guest memory as a transfer buffer); a host buffer (the read cache's, the renderer's) is read and "
                    "written directly, one copy less. false = every buffer through it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#include <dirent.h>
#include <ftw.h>
#include <libgen.h>
#include <pwd.h>

#if defined(__APPLE__) || defined(__SWITCH__)
using rex_off64_t = off_t;
#define rex_fseeko64 fseeko
#define rex_ftello64 ftello
#define rex_ftruncate64 ftruncate
#else
using rex_off64_t = off64_t;
#define rex_fseeko64 fseeko64
#define rex_ftello64 ftello64
#define rex_ftruncate64 ftruncate64
#endif

namespace rex {

std::string path_to_utf8(const std::filesystem::path& path) {
  return path.string();
}

std::u16string path_to_utf16(const std::filesystem::path& path) {
  return rex::string::to_utf16(path.string());
}

std::filesystem::path to_path(const std::string_view source) {
  return source;
}

std::filesystem::path to_path(const std::u16string_view source) {
  return rex::string::to_utf8(source);
}

namespace filesystem {

#if defined(__SWITCH__)
extern "C" int __system_argc;
extern "C" char** __system_argv;
#endif

std::filesystem::path GetExecutablePath() {
#if defined(__APPLE__)
  uint32_t executable_path_size = 0;
  _NSGetExecutablePath(nullptr, &executable_path_size);
  if (!executable_path_size) {
    return {};
  }

  std::string executable_path(executable_path_size, '\0');
  if (_NSGetExecutablePath(executable_path.data(), &executable_path_size) != 0) {
    return {};
  }

  if (!executable_path.empty() && executable_path.back() == '\0') {
    executable_path.pop_back();
  }

  std::error_code ec;
  std::filesystem::path canonical_path = std::filesystem::weakly_canonical(executable_path, ec);
  return ec ? std::filesystem::path(executable_path) : canonical_path;
#elif defined(__SWITCH__)
  if (__system_argc > 0 && __system_argv && __system_argv[0] && __system_argv[0][0]) {
    std::string path = __system_argv[0];
    constexpr std::string_view kSdmc = "sdmc:/";
    if (std::string_view(path).starts_with(kSdmc)) {
      std::string rooted = path.substr(kSdmc.size() - 1);
      struct stat st;
      if (stat(rooted.c_str(), &st) == 0) {
        return std::filesystem::path(rooted);
      }
    }
    return std::filesystem::path(path);
  }
#if defined(REX_SWITCH_FALLBACK_EXE)
  {
    struct stat st;
    if (stat(REX_SWITCH_FALLBACK_EXE, &st) == 0) {
      return std::filesystem::path(REX_SWITCH_FALLBACK_EXE);
    }
  }
#endif
  return {};
#else
  char buff[FILENAME_MAX] = "";
  readlink("/proc/self/exe", buff, FILENAME_MAX);
  std::string s(buff);
  return s;
#endif
}

std::filesystem::path GetExecutableFolder() {
  return GetExecutablePath().parent_path();
}

std::filesystem::path GetUserFolder() {
#if defined(__SWITCH__)
  auto exe_dir = GetExecutableFolder();
  return exe_dir.empty() ? std::filesystem::path("/switch") : exe_dir;
#else
  if (auto xdg = rex::platform::env::get("XDG_DATA_HOME")) {
    return std::filesystem::path(*xdg);
  }

  if (auto home = rex::platform::env::get("HOME")) {
    return std::filesystem::path(*home) / ".local" / "share";
  }

  struct passwd pw1;
  struct passwd* pw;
  char buf[4096];
  getpwuid_r(getuid(), &pw1, buf, sizeof(buf), &pw);
  assert(&pw1 == pw);
  return std::filesystem::path(pw->pw_dir) / ".local" / "share";
#endif
}

FILE* OpenFile(const std::filesystem::path& path, const std::string_view mode) {
  return fopen(path.c_str(), std::string(mode).c_str());
}

bool Seek(FILE* file, int64_t offset, int origin) {
  return rex_fseeko64(file, rex_off64_t(offset), origin) == 0;
}

int64_t Tell(FILE* file) {
  return int64_t(rex_ftello64(file));
}

bool TruncateStdioFile(FILE* file, uint64_t length) {
  if (fflush(file)) {
    return false;
  }
  int64_t position = Tell(file);
  if (position < 0) {
    return false;
  }
  if (rex_ftruncate64(fileno(file), rex_off64_t(length))) {
    return false;
  }
  if (uint64_t(position) > length) {
    if (!Seek(file, 0, SEEK_END)) {
      return false;
    }
  }
  return true;
}

static int removeCallback(const char* fpath, const struct stat* sb, int typeflag,
                          struct FTW* ftwbuf) {
  int rv = remove(fpath);
  return rv;
}

static uint64_t convertUnixtimeToWinFiletime(time_t unixtime) {
  uint64_t filetime = filetime = (unixtime * 10000000) + 116444736000000000;
  return filetime;
}

bool CreateEmptyFile(const std::filesystem::path& path) {
  int file = creat(path.c_str(), 0774);
  if (file >= 0) {
    close(file);
    return true;
  }
  return false;
}

#if defined(__SWITCH__)
struct SharedHostFile {
  std::string key;
  int fd = -1;
  bool writable = false;
  uint32_t references = 0;
  std::mutex mutex;
};

static std::mutex g_shared_files_mutex;
static std::unordered_map<std::string, std::unique_ptr<SharedHostFile>> g_shared_files;
static std::vector<std::string> g_read_only_roots;

void SetReadOnlyGameRoot(const std::filesystem::path& root) {
  std::string text = root.string();
  if (!text.empty() && text.back() != '/')
    text += '/';
  g_read_only_roots.push_back(text);
}

static bool UnderReadOnlyRoot(const std::string& key) {
  for (const std::string& root : g_read_only_roots)
    if (key.rfind(root, 0) == 0)
      return true;
  return false;
}

static bool MakeSharedFileWritable(SharedHostFile& shared) {
  std::lock_guard<std::mutex> lock(shared.mutex);
  if (shared.writable) return true;
  close(shared.fd);
  shared.fd = open(shared.key.c_str(), O_RDWR);
  if (shared.fd == -1) {
    REXFS_ERROR("Could not reopen '{}' for writing: errno {}", shared.key, errno);
    shared.fd = open(shared.key.c_str(), O_RDONLY);
    return false;
  }
  shared.writable = true;
  return true;
}

static bool StatSharedFile(const std::filesystem::path& path, struct stat* st) {
  std::lock_guard<std::mutex> registry(g_shared_files_mutex);
  const auto it = g_shared_files.find(path.string());
  if (it == g_shared_files.end()) return false;
  std::lock_guard<std::mutex> lock(it->second->mutex);
  std::memset(st, 0, sizeof(*st));
  if (fstat(it->second->fd, st) != 0) return false;
  st->st_mode = (st->st_mode & ~S_IFMT) | S_IFREG;
  return true;
}

bool TruncateOpenFile(const std::filesystem::path& path) {
  std::lock_guard<std::mutex> registry(g_shared_files_mutex);
  const auto it = g_shared_files.find(path.string());
  if (it == g_shared_files.end()) return false;
  SharedHostFile& shared = *it->second;
  if (!MakeSharedFileWritable(shared)) return false;
  std::lock_guard<std::mutex> lock(shared.mutex);
  return ftruncate(shared.fd, 0) == 0;
}
#else
void SetReadOnlyGameRoot(const std::filesystem::path&) {}
#endif

class PosixFileHandle : public FileHandle {
 public:
  PosixFileHandle(std::filesystem::path path, int handle)
      : FileHandle(std::move(path)), handle_(handle) {}
#if defined(__SWITCH__)
  PosixFileHandle(std::filesystem::path path, SharedHostFile* shared)
      : FileHandle(std::move(path)), shared_(shared), handle_(-1) {}
#endif
  ~PosixFileHandle() override {
#if defined(__SWITCH__)
    if (shared_) {
      std::lock_guard<std::mutex> registry(g_shared_files_mutex);
      if (--shared_->references == 0) {
        close(shared_->fd);
        g_shared_files.erase(shared_->key);
      }
      return;
    }
#endif
    close(handle_);
    handle_ = -1;
  }
#if defined(__SWITCH__)
  static size_t PieceBytes() {
    static const size_t piece = size_t(std::clamp(REXCVAR_GET(filesystem_bounce_piece_mb), 1, 16)) << 20;
    return piece;
  }
  static constexpr size_t kBounceMin = size_t(64) << 10;
  static constexpr size_t kReserveBytes = size_t(256) << 10;
  static uint8_t* Reserve() {
    alignas(64) static uint8_t reserve[kReserveBytes];
    return reserve;
  }
  static std::mutex& ReserveMutex() {
    static std::mutex m;
    return m;
  }
  struct BounceLease {
    uint8_t* data = nullptr;
    size_t size = 0;
    std::unique_lock<std::mutex> reserve_lock;
  };
  static BounceLease Bounce() {
    static thread_local std::unique_ptr<uint8_t[]> bounce;
    static thread_local size_t bounce_size = 0;
    if (!bounce) {
      for (size_t n = PieceBytes(); n >= kBounceMin; n >>= 1) {
        bounce.reset(new (std::nothrow) uint8_t[n]);
        if (bounce) {
          bounce_size = n;
          if (n != PieceBytes())
            REXLOG_WARN("filesystem: a thread's host buffer is {} KB ({} MB could not be had in one piece)", n >> 10,
                        PieceBytes() >> 20);
          break;
        }
      }
    }
    BounceLease lease;
    if (bounce) {
      lease.data = bounce.get();
      lease.size = bounce_size;
    } else {
      static std::atomic<uint32_t> reserve_uses{0};
      if (reserve_uses.fetch_add(1, std::memory_order_relaxed) < 8)
        REXLOG_WARN("filesystem: no host buffer could be had (not even {} KB): the {} KB reserve serves this transfer",
                    kBounceMin >> 10, kReserveBytes >> 10);
      lease.reserve_lock = std::unique_lock<std::mutex>(ReserveMutex());
      lease.data = Reserve();
      lease.size = kReserveBytes;
    }
    return lease;
  }
  static bool DirectOk(const void* p, size_t n) {
    static const bool guest_only = REXCVAR_GET(filesystem_bounce_guest_only);
    if (!guest_only || !n)
      return false;
    const uint8_t* base = RexGmBase();
    const uint8_t* q = static_cast<const uint8_t*>(p);
    return base && !(q + n > base && q < base + RexGmSize());
  }
  bool Read(size_t file_offset, void* buffer, size_t buffer_length,
            size_t* out_bytes_read) override {
    if (DirectOk(buffer, buffer_length)) {
      const ssize_t got = PRead(buffer, buffer_length, off_t(file_offset));
      if (got < 0) {
        *out_bytes_read = 0;
        return false;
      }
      *out_bytes_read = size_t(got);
      return true;
    }
    BounceLease lease = Bounce();
    const size_t kPiece = lease.size;
    uint8_t* const bounce = lease.data;
    auto* out = static_cast<uint8_t*>(buffer);
    size_t total = 0;
    while (total < buffer_length) {
      const size_t piece = std::min(kPiece, buffer_length - total);
      const ssize_t got = PRead(bounce, piece, off_t(file_offset + total));
      if (got < 0) {
        if (!total) {
          *out_bytes_read = 0;
          return false;
        }
        break;
      }
      std::memcpy(out + total, bounce, size_t(got));
      total += size_t(got);
      if (size_t(got) < piece) break;
    }
    *out_bytes_read = total;
    return true;
  }
  bool Write(size_t file_offset, const void* buffer, size_t buffer_length,
             size_t* out_bytes_written) override {
    if (DirectOk(buffer, buffer_length)) {
      const ssize_t put = PWrite(buffer, buffer_length, off_t(file_offset));
      if (put < 0) {
        *out_bytes_written = 0;
        return false;
      }
      *out_bytes_written = size_t(put);
      return true;
    }
    BounceLease lease = Bounce();
    const size_t kPiece = lease.size;
    uint8_t* const bounce = lease.data;
    const auto* in = static_cast<const uint8_t*>(buffer);
    size_t total = 0;
    while (total < buffer_length) {
      const size_t piece = std::min(kPiece, buffer_length - total);
      std::memcpy(bounce, in + total, piece);
      const ssize_t put = PWrite(bounce, piece, off_t(file_offset + total));
      if (put < 0) {
        if (!total) {
          *out_bytes_written = 0;
          return false;
        }
        break;
      }
      total += size_t(put);
      if (size_t(put) < piece) break;
    }
    *out_bytes_written = total;
    return true;
  }
#else
  bool Read(size_t file_offset, void* buffer, size_t buffer_length,
            size_t* out_bytes_read) override {
    ssize_t out = pread(handle_, buffer, buffer_length, file_offset);
    if (out < 0) {
      *out_bytes_read = 0;
      return false;
    }
    *out_bytes_read = static_cast<size_t>(out);
    return true;
  }
  bool Write(size_t file_offset, const void* buffer, size_t buffer_length,
             size_t* out_bytes_written) override {
    ssize_t out = pwrite(handle_, buffer, buffer_length, file_offset);
    if (out < 0) {
      *out_bytes_written = 0;
      return false;
    }
    *out_bytes_written = static_cast<size_t>(out);
    return true;
  }
#endif
#if defined(__SWITCH__)
  bool SetLength(size_t length) override {
    if (shared_) {
      std::lock_guard<std::mutex> lock(shared_->mutex);
      return ftruncate(shared_->fd, length) >= 0;
    }
    return ftruncate(handle_, length) >= 0 ? true : false;
  }
  void Flush() override {
    if (shared_) {
      std::lock_guard<std::mutex> lock(shared_->mutex);
      fsync(shared_->fd);
      return;
    }
    fsync(handle_);
  }
#else
  bool SetLength(size_t length) override { return ftruncate(handle_, length) >= 0 ? true : false; }
  void Flush() override { fsync(handle_); }
#endif

 private:
#if defined(__SWITCH__)
  ssize_t PRead(void* to, size_t n, off_t at) {
    if (!shared_) return pread(handle_, to, n, at);
    std::lock_guard<std::mutex> lock(shared_->mutex);
    return pread(shared_->fd, to, n, at);
  }
  ssize_t PWrite(const void* from, size_t n, off_t at) {
    if (!shared_) return pwrite(handle_, from, n, at);
    std::lock_guard<std::mutex> lock(shared_->mutex);
    return pwrite(shared_->fd, from, n, at);
  }
  SharedHostFile* shared_ = nullptr;
#endif
  int handle_ = -1;
};

std::unique_ptr<FileHandle> FileHandle::OpenExisting(const std::filesystem::path& path,
                                                     uint32_t desired_access,
                                                     bool ) {
  constexpr uint32_t kReadRights =
      FileAccess::kGenericRead | FileAccess::kGenericAll | FileAccess::kFileReadData;
  constexpr uint32_t kWriteRights = FileAccess::kGenericWrite | FileAccess::kGenericAll |
                                    FileAccess::kFileWriteData | FileAccess::kFileAppendData;

  const bool want_read = (desired_access & kReadRights) != 0;
  const bool want_write = (desired_access & kWriteRights) != 0;

#if defined(__SWITCH__)
  static const bool shared_handles = REXCVAR_GET(filesystem_shared_handles);
  const std::string key = path.string();
  const bool game_file = !want_write && UnderReadOnlyRoot(key);
  if (shared_handles && !game_file) {
    std::lock_guard<std::mutex> registry(g_shared_files_mutex);
    auto found = g_shared_files.find(key);
    if (found != g_shared_files.end()) {
      if (want_write && !MakeSharedFileWritable(*found->second)) return nullptr;
    } else {
      const int fd = open(key.c_str(), want_write ? O_RDWR : O_RDONLY);
      if (fd == -1) {
        if (errno != ENOENT) REXFS_ERROR("Could not open '{}' (write {}): errno {}", key, want_write, errno);
        return nullptr;
      }
      auto shared = std::make_unique<SharedHostFile>();
      shared->key = key;
      shared->fd = fd;
      shared->writable = want_write;
      found = g_shared_files.emplace(key, std::move(shared)).first;
    }
    ++found->second->references;
    return std::make_unique<PosixFileHandle>(path, found->second.get());
  }
#endif

  int open_access = O_RDONLY;
  if (want_read && want_write) {
    open_access = O_RDWR;
  } else if (want_write) {
    open_access = O_WRONLY;
  }

  int handle = open(path.c_str(), open_access);
  if (handle == -1) {
    return nullptr;
  }
  return std::make_unique<PosixFileHandle>(path, handle);
}

bool GetInfo(const std::filesystem::path& path, FileInfo* out_info) {
  struct stat st;
#if defined(__SWITCH__)
  const bool have_info = StatSharedFile(path, &st) || stat(path.c_str(), &st) == 0;
#else
  const bool have_info = stat(path.c_str(), &st) == 0;
#endif
  if (have_info) {
    if (S_ISDIR(st.st_mode)) {
      out_info->type = FileInfo::Type::kDirectory;
      out_info->total_size = 0;
    } else {
      out_info->type = FileInfo::Type::kFile;
      out_info->total_size = st.st_size;
    }
    out_info->path = path.parent_path();
    out_info->name = path.filename();
    out_info->create_timestamp = convertUnixtimeToWinFiletime(st.st_ctime);
    out_info->access_timestamp = convertUnixtimeToWinFiletime(st.st_atime);
    out_info->write_timestamp = convertUnixtimeToWinFiletime(st.st_mtime);
    return true;
  }
  return false;
}

std::vector<FileInfo> ListFilesQuick(const std::filesystem::path& path) {
#if defined(__SWITCH__)
  static const bool on = REXCVAR_GET(filesystem_quick_listing);
  std::string p = path.string();
  if (p.rfind("sdmc:", 0) == 0)
    p.erase(0, 5);
  FsFileSystem* fs = !on || p.empty() || p[0] != '/' ? nullptr : fsdevGetDeviceFileSystem("sdmc");
  FsDir dir;
  if (fs && p.size() < FS_MAX_PATH &&
      R_SUCCEEDED(fsFsOpenDirectory(fs, p.c_str(), FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir))) {
    std::vector<FileInfo> result;
    std::vector<FsDirectoryEntry> entries(64);
    bool ok = true;
    for (;;) {
      s64 got = 0;
      if (R_FAILED(fsDirRead(&dir, &got, entries.size(), entries.data()))) {
        ok = false;
        break;
      }
      if (got <= 0)
        break;
      for (s64 i = 0; i < got && size_t(i) < entries.size(); ++i) {
        const FsDirectoryEntry& e = entries[size_t(i)];
        if (!std::strcmp(e.name, ".") || !std::strcmp(e.name, ".."))
          continue;
        FileInfo info{};
        info.name = e.name;
        info.path = path;
        info.type = e.type == FsDirEntryType_Dir ? FileInfo::Type::kDirectory : FileInfo::Type::kFile;
        info.total_size = info.type == FileInfo::Type::kFile && e.file_size > 0 ? size_t(e.file_size) : 0;
        result.push_back(std::move(info));
      }
    }
    fsDirClose(&dir);
    if (ok)
      return result;
  }
#endif
  return ListFiles(path);
}

std::vector<FileInfo> ListFiles(const std::filesystem::path& path) {
  std::vector<FileInfo> result;

  DIR* dir = opendir(path.c_str());
  if (!dir) {
    return result;
  }

  while (auto ent = readdir(dir)) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
      continue;
    }

    FileInfo info;

    info.name = ent->d_name;
    static const bool stat_type = REXCVAR_GET(deadpool_listfiles_stat_type);
    struct stat st;
    bool is_dir;
    if (stat_type) {
      st = {};
      const bool stat_ok = stat((path / info.name).c_str(), &st) == 0;
      is_dir = stat_ok ? S_ISDIR(st.st_mode) : (ent->d_type == DT_DIR);
    } else {
      stat((path / info.name).c_str(), &st);
      is_dir = ent->d_type == DT_DIR;
    }
    info.create_timestamp = convertUnixtimeToWinFiletime(st.st_ctime);
    info.access_timestamp = convertUnixtimeToWinFiletime(st.st_atime);
    info.write_timestamp = convertUnixtimeToWinFiletime(st.st_mtime);
    info.path = path;
    if (is_dir) {
      info.type = FileInfo::Type::kDirectory;
      info.total_size = 0;
    } else {
      info.type = FileInfo::Type::kFile;
      info.total_size = st.st_size;
    }
    result.push_back(info);
  }
  closedir(dir);
  return result;
}

}
}
