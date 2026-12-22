/**
 * @file        rex/thread/fiber.h
 * @brief       Host OS fiber primitive for cooperative context switching
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/platform.h>
#include <cstddef>

#if REX_PLATFORM_SWITCH
#include <cstdint>
#include <vector>
#elif REX_PLATFORM_LINUX || REX_PLATFORM_MAC
#if REX_PLATFORM_MAC && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include <ucontext.h>
#include <cstdint>
#include <vector>
#endif

#if REX_PLATFORM_SWITCH
extern "C" [[noreturn]] void rex_fiber_trampoline(void);
#endif

namespace rex::thread {

struct Fiber {
  static Fiber* ConvertCurrentThread();

  static Fiber* Create(size_t stack_size, void (*entry)(void*), void* arg);

  static void SwitchTo(Fiber* target);

  void Destroy();

#if REX_PLATFORM_WIN32
  static Fiber* Current();
#else
  static Fiber* Current() { return tls_current_; }
#endif

 private:
  static thread_local Fiber* tls_current_;

#if REX_PLATFORM_WIN32
  void* handle_ = nullptr;
  bool is_thread_fiber_ = false;
#elif REX_PLATFORM_SWITCH
 public:
  struct Context {
    uint64_t x19, x20, x21, x22, x23, x24, x25, x26, x27, x28;
    uint64_t fp;
    uint64_t lr;
    uint64_t sp;
    uint64_t d8, d9, d10, d11, d12, d13, d14, d15;
  };

 private:
  Context context_{};
  std::vector<uint8_t> stack_;
  void (*entry_)(void*) = nullptr;
  void* arg_ = nullptr;
  bool is_thread_fiber_ = false;

  friend void ::rex_fiber_trampoline(void);
#elif REX_PLATFORM_LINUX || REX_PLATFORM_MAC
  ucontext_t context_{};
  std::vector<uint8_t> stack_;
  void (*entry_)(void*) = nullptr;
  void* arg_ = nullptr;
  bool is_thread_fiber_ = false;

  static void Trampoline();
#endif
};

}
