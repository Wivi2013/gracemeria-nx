/**
 * @file        core/logging.cpp
 * @brief       Logging infrastructure implementation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <share.h>
#endif
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <spdlog/async.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <toml++/toml.hpp>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/platform/env.h>
#include <rex/sys_counters.h>
#include <rex/thread.h>

#if REX_PLATFORM_SWITCH
#include "threading_switch.h"
#endif

#ifdef __SWITCH__
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <switch.h>
#include <spdlog/sinks/base_sink.h>
extern "C" __attribute__((weak)) void RexSwitchStderrToFile(int on);
#endif

#if REX_PLATFORM_WIN32
#include <spdlog/sinks/msvc_sink.h>
#else
#include <spdlog/sinks/stdout_sinks.h>
#endif

REXCVAR_DEFINE_STRING(log_network, "", "Log",
                      "Switch: also send every log line (and stdout/stderr, e.g. NVK's messages) over TCP to this "
                      "host:port, for watching a run live (e.g. YOUR_PC_IP:28771). Empty = off");
REXCVAR_DEFINE_STRING(log_level, "info", "Log",
                      "Global log level: trace, debug, info, warn, error, critical, off")
    .allowed({"trace", "debug", "info", "warn", "error", "critical", "off"});

REXCVAR_DEFINE_STRING(log_file, "", "Log", "Log file path (empty = auto sequential naming)");

REXCVAR_DEFINE_BOOL(log_verbose, false, "Log", "Enable verbose logging (sets level to trace)")
    .debug_only();

REXCVAR_DEFINE_BOOL(log_noisy, false, "Log", "Enable noisy/high-frequency log macros");

REXCVAR_DEFINE_INT32(log_flush_interval, 1, "Log", "Periodic flush interval in seconds (0 = off)")
    .range(0, 60)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_max_file_size_mb, 5, "Log", "Max log file size in MB before rotation")
    .range(1, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_max_files, 20, "Log", "Max number of rotated log files to keep")
    .range(1, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(log_async, false, "Log",
                    "Write the log from a separate thread (the calling thread only enqueues). Removes the "
                    "hitches of the periodic flush; false loses the last messages if there is a hang")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_async_queue, 8192, "Log", "Messages that fit in the async log queue")
    .range(256, 65536)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(log_file_writer, true, "Log",
                    "Write the file log from a thread of its own: the logging thread only copies the line to "
                    "memory and never waits for the disk (false = spdlog's synchronous rotating file sink)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_file_writer_buffer_kb, 4096, "Log",
                     "log_file_writer: lines waiting for the writer thread beyond this many KB are dropped "
                     "(and counted), never waited for")
    .range(64, 65536)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {

namespace {

std::vector<LogCategoryEntry> g_registry;
spdlog::sink_ptr g_console_sink;
spdlog::sink_ptr g_file_sink;
spdlog::sink_ptr g_early_sink;
std::vector<spdlog::sink_ptr> g_extra_sinks;
bool g_early_initialized = false;
bool g_initialized = false;
std::mutex g_mutex;
LogConfig g_config;

class WriterFileSink final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  static std::shared_ptr<WriterFileSink> Open(const std::string& path, size_t max_size, size_t max_files,
                                              size_t buffer_limit) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty())
      std::filesystem::create_directories(parent, ec);
    std::FILE* file = OpenFile(path, "ab");
    if (!file)
      return nullptr;
    return std::shared_ptr<WriterFileSink>(new WriterFileSink(path, file, max_size, max_files, buffer_limit));
  }

  ~WriterFileSink() override {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_one();
    if (writer_.joinable())
      writer_.join();
    if (file_)
      std::fclose(file_);
  }

  void WriteNow() {
    if (std::this_thread::get_id() == writer_.get_id())
      return;
    for (int i = 0; i < 2000; ++i) {
      if (io_mutex_.try_lock()) {
        std::lock_guard io(io_mutex_, std::adopt_lock);
        WriteBatch();
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  size_t UnwrittenTail(char* out, size_t cap) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || cap == 0)
      return 0;
    const size_t n = std::min(cap, pending_.size());
    std::memcpy(out, pending_.data() + pending_.size() - n, n);
    return n;
  }

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    spdlog::memory_buf_t text;
    formatter_->format(msg, text);
    if (pending_.size() + text.size() > buffer_limit_) {
      ++dropped_;
      return;
    }
    pending_.append(text.data(), text.size());
    if (pending_.size() >= kBatch)
      wake_.notify_one();
  }
  void flush_() override {
    flush_wanted_ = true;
    wake_.notify_one();
  }

 private:
  static constexpr size_t kBatch = 64 * 1024;

  static std::FILE* OpenFile(const std::string& path, const char* mode) {
#if REX_PLATFORM_WIN32
    return _fsopen(path.c_str(), mode, _SH_DENYNO);
#else
    return std::fopen(path.c_str(), mode);
#endif
  }

  WriterFileSink(std::string path, std::FILE* file, size_t max_size, size_t max_files, size_t buffer_limit)
      : path_(std::move(path)), file_(file), max_size_(max_size), max_files_(max_files),
        buffer_limit_(buffer_limit) {
    std::setvbuf(file_, nullptr, _IOFBF, kBatch);
    std::error_code ec;
    const auto size = std::filesystem::file_size(path_, ec);
    file_size_ = ec ? 0 : static_cast<size_t>(size);
    pending_.reserve(kBatch * 2);
    batch_.reserve(kBatch * 2);
    writer_ = std::thread([this] { Run(); });
  }

  void Run() {
    rex::thread::set_current_thread_name("Log writer");
#if REX_PLATFORM_SWITCH
    RexSwitchSetCurrentThreadPriority(REX_SWITCH_PRIO_GUEST);
#endif
    for (;;) {
      bool stop;
      {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::seconds(1),
                       [this] { return stop_ || flush_wanted_ || pending_.size() >= kBatch; });
        stop = stop_;
      }
      {
        std::lock_guard io(io_mutex_);
        WriteBatch();
      }
      if (stop)
        return;
    }
  }

  void WriteBatch() {
    uint64_t dropped;
    {
      std::lock_guard lock(mutex_);
      batch_.swap(pending_);
      flush_wanted_ = false;
      dropped = dropped_;
      dropped_ = 0;
    }
    if (dropped)
      batch_ += fmt::format("[log] {} lines dropped: the log writer thread fell behind (log_file_writer_buffer_kb)\n",
                            dropped);
    if (batch_.empty() || !file_)
      return;
    if (file_size_ > 0 && file_size_ + batch_.size() > max_size_)
      Rotate();
    if (file_) {
      std::fwrite(batch_.data(), 1, batch_.size(), file_);
      std::fflush(file_);
      file_size_ += batch_.size();
    }
    batch_.clear();
  }

  void Rotate() {
    std::fclose(file_);
    file_ = nullptr;
    std::error_code ec;
    for (size_t i = max_files_; i > 0; --i) {
      const auto src = spdlog::sinks::rotating_file_sink_mt::calc_filename(path_, i - 1);
      if (!std::filesystem::exists(src, ec))
        continue;
      const auto target = spdlog::sinks::rotating_file_sink_mt::calc_filename(path_, i);
      std::filesystem::remove(target, ec);
      std::filesystem::rename(src, target, ec);
    }
    file_ = OpenFile(path_, "wb");
    if (file_)
      std::setvbuf(file_, nullptr, _IOFBF, kBatch);
    file_size_ = 0;
  }

  const std::string path_;
  std::FILE* file_;
  const size_t max_size_, max_files_, buffer_limit_;
  size_t file_size_ = 0;
  std::string pending_;
  std::string batch_;
  uint64_t dropped_ = 0;
  bool flush_wanted_ = false, stop_ = false;
  std::condition_variable wake_;
  std::mutex io_mutex_;
  std::thread writer_;
};

std::shared_ptr<WriterFileSink> g_file_writer;

std::filesystem::path NextSequentialLogPath(const std::filesystem::path& logs_dir,
                                            std::string_view app_name) {
  std::filesystem::create_directories(logs_dir);

  int max_seq = 0;
  std::string prefix = std::string(app_name) + "_";
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(logs_dir, ec)) {
    if (!entry.is_regular_file())
      continue;
    auto stem = entry.path().stem().string();
    if (stem.starts_with(prefix)) {
      auto num_str = stem.substr(prefix.size());
      int num = 0;
      auto [ptr, parse_ec] = std::from_chars(num_str.data(), num_str.data() + num_str.size(), num);
      if (parse_ec == std::errc() && ptr == num_str.data() + num_str.size())
        max_seq = std::max(max_seq, num);
    }
  }

  return logs_dir / fmt::format("{}_{:03d}.log", app_name, max_seq + 1);
}

#ifdef __SWITCH__
class TcpLogSink : public spdlog::sinks::base_sink<std::mutex> {
 public:
  explicit TcpLogSink(int fd) : fd_(fd) {}

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    if (fd_ < 0) return;
    spdlog::memory_buf_t text;
    formatter_->format(msg, text);
    if (send(fd_, text.data(), text.size(), MSG_DONTWAIT) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      fd_ = -1;
    }
  }
  void flush_() override {}

 private:
  int fd_;
};

int ConnectLogNetwork(const std::string& target) {
  const size_t colon = target.rfind(':');
  if (colon == std::string::npos) return -1;
  if (R_FAILED(socketInitializeDefault())) return -1;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(uint16_t(std::stoi(target.substr(colon + 1))));
  if (inet_pton(AF_INET, target.substr(0, colon).c_str(), &addr.sin_addr) != 1) return -1;
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  dup2(fd, STDOUT_FILENO);
  dup2(fd, STDERR_FILENO);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  return fd;
}

spdlog::sink_ptr g_network_sink;
#endif

std::vector<spdlog::sink_ptr> BuildDefaultSinks() {
  std::vector<spdlog::sink_ptr> sinks;
  if (g_early_sink)
    sinks.push_back(g_early_sink);
  if (g_console_sink)
    sinks.push_back(g_console_sink);
  if (g_file_sink)
    sinks.push_back(g_file_sink);
  for (auto& s : g_extra_sinks)
    sinks.push_back(s);
#ifdef __SWITCH__
  if (g_network_sink)
    sinks.push_back(g_network_sink);
#endif
  return sinks;
}

std::vector<spdlog::sink_ptr> BuildCategorySinks(const std::string& name) {
  auto it = g_config.category_sinks.find(name);
  if (it != g_config.category_sinks.end()) {
    if (g_config.category_sinks_exclusive) {
      return it->second;
    }
    auto sinks = BuildDefaultSinks();
    for (auto& s : it->second)
      sinks.push_back(s);
    return sinks;
  }
  return BuildDefaultSinks();
}

spdlog::level::level_enum ResolveCategoryLevel(const std::string& name) {
  auto it = g_config.category_levels.find(name);
  if (it != g_config.category_levels.end())
    return it->second;
  return g_config.default_level;
}

bool g_async_ready = false;

std::shared_ptr<spdlog::logger> CreateCategoryLogger(const std::string& name) {
  auto sinks = BuildCategorySinks(name);
  std::shared_ptr<spdlog::logger> logger;
  if (g_async_ready) {
    logger = std::make_shared<spdlog::async_logger>(name, sinks.begin(), sinks.end(),
                                                    spdlog::thread_pool(),
                                                    spdlog::async_overflow_policy::block);
  } else {
    logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
  }
  logger->set_level(ResolveCategoryLevel(name));
  logger->flush_on(g_config.flush_level);
  spdlog::register_logger(logger);
  return logger;
}

}

void InitLoggingEarly() {
  std::lock_guard lock(g_mutex);
  if (g_early_initialized || g_initialized)
    return;

#if REX_PLATFORM_WIN32
  auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
  auto sink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
#endif
  sink->set_level(spdlog::level::trace);
  sink->set_pattern("[%l] [%n] %v");
  g_early_sink = sink;

  g_config.default_level = kDefaultLogLevel;

  for (auto& entry : g_registry) {
    if (!entry.name.empty() && !entry.logger)
      entry.logger = CreateCategoryLogger(entry.name);
  }

  for (auto& entry : g_registry) {
    if (entry.name == "core") {
      spdlog::set_default_logger(entry.logger);
      break;
    }
  }
  g_early_initialized = true;
}

void InitLogging(const LogConfig& config) {
  std::lock_guard lock(g_mutex);

  if (g_initialized) {
    g_config = config;
    for (auto& entry : g_registry) {
      if (!entry.logger)
        continue;
      entry.logger->set_level(ResolveCategoryLevel(entry.name));
      entry.logger->flush_on(config.flush_level);
      if (g_config.category_levels.count(entry.name))
        entry.has_explicit_level = true;
    }
    return;
  }

  g_config = config;

#if !REX_PLATFORM_WIN32
  if (g_early_sink) {
    for (auto& entry : g_registry) {
      if (entry.logger)
        std::erase(entry.logger->sinks(), g_early_sink);
    }
    g_early_sink.reset();
  }
#endif

  if (config.log_to_console) {
    auto sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    sink->set_level(spdlog::level::trace);
    sink->set_pattern(config.console_pattern);
    g_console_sink = sink;
  }

  std::string resolved_path;
  if (config.log_file) {
    resolved_path = config.log_file;
  } else if (!config.app_name.empty()) {
    auto log_dir = config.log_dir.empty() ? std::filesystem::current_path() / "logs"
                                          : std::filesystem::path(config.log_dir);
    resolved_path = NextSequentialLogPath(log_dir, config.app_name).string();
  }
  const bool every_level_off =
      config.default_level == spdlog::level::off &&
      std::all_of(config.category_levels.begin(), config.category_levels.end(),
                  [](const auto& category) { return category.second == spdlog::level::off; });
  if (every_level_off)
    resolved_path.clear();
#ifdef __SWITCH__
  if (RexSwitchStderrToFile) RexSwitchStderrToFile(every_level_off ? 0 : 1);
#endif
  if (!resolved_path.empty()) {
    const size_t max_size = static_cast<size_t>(REXCVAR_GET(log_max_file_size_mb)) * 1024 * 1024;
    const size_t max_files = static_cast<size_t>(REXCVAR_GET(log_max_files));
    spdlog::sink_ptr sink;
    if (REXCVAR_GET(log_file_writer)) {
      g_file_writer = WriterFileSink::Open(resolved_path, max_size, max_files,
                                           static_cast<size_t>(REXCVAR_GET(log_file_writer_buffer_kb)) * 1024);
      sink = g_file_writer;
    }
    if (!sink)
      sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(resolved_path, max_size, max_files, false);
    sink->set_level(spdlog::level::trace);
    sink->set_pattern(config.file_pattern);
    g_file_sink = sink;
  }

  g_extra_sinks = config.extra_sinks;

#ifdef __SWITCH__
  if (!g_network_sink && !REXCVAR_GET(log_network).empty()) {
    const int fd = ConnectLogNetwork(REXCVAR_GET(log_network));
    if (fd >= 0) {
      auto sink = std::make_shared<TcpLogSink>(fd);
      sink->set_level(spdlog::level::trace);
      sink->set_pattern(config.file_pattern);
      g_network_sink = sink;
    }
  }
#endif

  if (REXCVAR_GET(log_async) && !g_async_ready) {
    spdlog::init_thread_pool(static_cast<size_t>(REXCVAR_GET(log_async_queue)), 1);
    g_async_ready = true;
  }

  for (auto& entry : g_registry) {
    if (entry.name.empty())
      continue;
    if (entry.logger)
      spdlog::drop(entry.name);
    entry.logger = CreateCategoryLogger(entry.name);
    if (g_config.category_levels.count(entry.name))
      entry.has_explicit_level = true;
  }

  for (auto& entry : g_registry) {
    if (entry.name == "core") {
      spdlog::set_default_logger(entry.logger);
      break;
    }
  }
  g_initialized = true;

  int flush_interval = REXCVAR_GET(log_flush_interval);
  if (flush_interval > 0)
    spdlog::flush_every(std::chrono::seconds(flush_interval));
}

void InitLogging(const char* log_file, spdlog::level::level_enum level) {
  LogConfig config;
  config.log_file = log_file;
  config.default_level = level;
  InitLogging(config);
}

void ShutdownLogging() {
  std::lock_guard lock(g_mutex);
  if (!g_initialized && !g_early_initialized)
    return;

  for (auto& entry : g_registry)
    if (entry.logger)
      entry.logger->flush();
  if (g_file_writer)
    g_file_writer->WriteNow();

  spdlog::shutdown();
  g_async_ready = false;
  g_registry.clear();
  g_console_sink.reset();
  g_file_sink.reset();
  g_file_writer.reset();
  g_early_sink.reset();
  g_extra_sinks.clear();
  g_initialized = false;
  g_early_initialized = false;
}

void FlushLogging() {
  std::lock_guard lock(g_mutex);
  for (auto& entry : g_registry)
    if (entry.logger)
      entry.logger->flush();
  if (g_file_writer)
    g_file_writer->WriteNow();
}

LogCategoryId RegisterLogCategory(const char* name) {
  std::lock_guard lock(g_mutex);

  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == name) {
      return LogCategoryId{static_cast<uint16_t>(i)};
    }
  }

  uint16_t id = static_cast<uint16_t>(g_registry.size());
  LogCategoryEntry entry;
  entry.name = name;
  if (g_initialized || g_early_initialized) {
    entry.logger = CreateCategoryLogger(name);
  }
  g_registry.push_back(std::move(entry));
  return LogCategoryId{id};
}

LogCategoryId RegisterLogSubcategory(const char* name, LogCategoryId parent) {
  std::lock_guard lock(g_mutex);

  std::string parent_name;
  if (parent.id < g_registry.size())
    parent_name = g_registry[parent.id].name;
  std::string full_name = parent_name + "." + name;

  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == full_name)
      return LogCategoryId{static_cast<uint16_t>(i)};
  }

  uint16_t id = static_cast<uint16_t>(g_registry.size());
  LogCategoryEntry entry;
  entry.name = full_name;
  entry.parent = parent;
  if (g_initialized || g_early_initialized) {
    entry.logger = CreateCategoryLogger(full_name);
    if (g_config.category_levels.count(full_name))
      entry.has_explicit_level = true;
  }
  g_registry.push_back(std::move(entry));
  return LogCategoryId{id};
}

std::optional<LogCategoryId> FindCategory(const std::string& name) {
  std::lock_guard lock(g_mutex);
  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == name) {
      return LogCategoryId{static_cast<uint16_t>(i)};
    }
  }
  return std::nullopt;
}

std::span<const LogCategoryEntry> GetAllCategories() {
  return {g_registry.data(), g_registry.size()};
}

spdlog::logger* GetLoggerRaw(LogCategoryId category) {
  REX_SYS_CENSUS(rex::syscount::kCensusLogCall, 1);
  if (!g_initialized && !g_early_initialized)
    InitLoggingEarly();
  if (category.id < g_registry.size()) {
    return g_registry[category.id].logger.get();
  }
  return nullptr;
}

std::shared_ptr<spdlog::logger> GetLogger(LogCategoryId category) {
  if (!g_initialized && !g_early_initialized)
    InitLoggingEarly();
  if (category.id < g_registry.size()) {
    return g_registry[category.id].logger;
  }
  return nullptr;
}

std::shared_ptr<spdlog::logger> GetLogger() {
  return GetLogger(rex::log::core());
}

void SetCategoryLevel(LogCategoryId category, spdlog::level::level_enum level) {
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      logger->set_level(level);
    }
  }
}

void SetAllLevels(spdlog::level::level_enum level) {
  for (auto& entry : g_registry) {
    if (entry.logger)
      entry.logger->set_level(level);
  }
}

void SetRootLevel(LogCategoryId root, spdlog::level::level_enum level) {
  SetCategoryLevel(root, level);
  for (auto& entry : g_registry) {
    if (entry.parent.has_value() && entry.parent->id == root.id && !entry.has_explicit_level &&
        entry.logger)
      entry.logger->set_level(level);
  }
}

void RegisterLogLevelCallback() {
  rex::cvar::RegisterChangeCallback("log_level", [](std::string_view, std::string_view value) {
    if (auto level = ParseLogLevel(std::string(value))) {
      for (size_t i = 0; i < g_registry.size(); ++i) {
        auto& entry = g_registry[i];
        if (!entry.parent.has_value() && entry.logger && !entry.has_explicit_level)
          SetRootLevel(LogCategoryId{static_cast<uint16_t>(i)}, *level);
      }
    }
  });
}

void AddSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  g_extra_sinks.push_back(sink);
  for (auto& entry : g_registry) {
    if (entry.logger)
      entry.logger->sinks().push_back(sink);
  }
}

void AddSink(LogCategoryId category, spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      logger->sinks().push_back(sink);
    }
  }
}

void RemoveSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  std::erase(g_extra_sinks, sink);
  for (auto& entry : g_registry) {
    if (entry.logger)
      std::erase(entry.logger->sinks(), sink);
  }
}

void RemoveSink(LogCategoryId category, spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      std::erase(logger->sinks(), sink);
    }
  }
}

void ReplaceConsoleSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  for (auto& entry : g_registry) {
    if (!entry.logger)
      continue;
    auto& sinks = entry.logger->sinks();
    if (g_console_sink)
      std::erase(sinks, g_console_sink);
    if (sink)
      sinks.push_back(sink);
  }
  g_console_sink = sink;
}

void SetConsolePattern(const std::string& pattern) {
  if (g_console_sink)
    g_console_sink->set_pattern(pattern);
}

void SetFilePattern(const std::string& pattern) {
  if (g_file_sink)
    g_file_sink->set_pattern(pattern);
}

std::optional<spdlog::level::level_enum> ParseLogLevel(const std::string& level_str) {
  static const std::unordered_map<std::string, spdlog::level::level_enum> level_map = {
      {"trace", spdlog::level::trace},  {"debug", spdlog::level::debug},
      {"info", spdlog::level::info},    {"warn", spdlog::level::warn},
      {"warning", spdlog::level::warn}, {"error", spdlog::level::err},
      {"err", spdlog::level::err},      {"critical", spdlog::level::critical},
      {"off", spdlog::level::off},
  };

  std::string lower = level_str;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return std::tolower(c); });

  auto it = level_map.find(lower);
  if (it != level_map.end())
    return it->second;
  return std::nullopt;
}

spdlog::level::level_enum ParseLogLevelOr(const std::string& level_str,
                                          spdlog::level::level_enum default_level) {
  return ParseLogLevel(level_str).value_or(default_level);
}

LogConfig BuildLogConfig(const char* log_file, const std::string& cli_level,
                         const std::map<std::string, std::string>& category_levels) {
  LogConfig config;
  config.log_file = log_file;

  config.default_level = kDefaultLogLevel;

  if (auto env_level = rex::platform::env::get("REX_LOG_LEVEL")) {
    if (auto level = ParseLogLevel(*env_level))
      config.default_level = *level;
  } else if (auto env_level2 = rex::platform::env::get("SPDLOG_LEVEL")) {
    if (auto level = ParseLogLevel(*env_level2))
      config.default_level = *level;
  }

  if (!cli_level.empty()) {
    if (auto level = ParseLogLevel(cli_level))
      config.default_level = *level;
  }

  for (const auto& [cat_name, level_str] : category_levels) {
    if (level_str.empty())
      continue;
    if (auto level = ParseLogLevel(level_str)) {
      config.category_levels[cat_name] = *level;
    }
  }

  return config;
}

std::map<std::string, std::string> ParseCategoryLevelsFromConfig(
    const std::filesystem::path& config_path) {
  std::map<std::string, std::string> result;
  if (!std::filesystem::exists(config_path))
    return result;

  try {
    auto config = toml::parse_file(config_path.string());
    auto* log_table = config["log"].as_table();
    if (!log_table)
      return result;
    auto* levels_table = (*log_table)["levels"].as_table();
    if (!levels_table)
      return result;

    for (const auto& [key, value] : *levels_table) {
      if (value.is_string())
        result[std::string(key)] = value.as_string()->get();
    }
  } catch (const toml::parse_error&) {}

  return result;
}

}

extern "C" size_t RexLogUnwrittenTail(char* out, size_t cap) {
  auto writer = rex::g_file_writer;
  return writer ? writer->UnwrittenTail(out, cap) : 0;
}
