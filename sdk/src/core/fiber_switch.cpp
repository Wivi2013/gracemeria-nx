#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include <rex/thread/fiber.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>

namespace {

using Ctx = rex::thread::Fiber::Context;

static_assert(offsetof(Ctx, x19) == 0, "Context: x19 moved");
static_assert(offsetof(Ctx, x21) == 16, "Context: x21 moved");
static_assert(offsetof(Ctx, x23) == 32, "Context: x23 moved");
static_assert(offsetof(Ctx, x25) == 48, "Context: x25 moved");
static_assert(offsetof(Ctx, x27) == 64, "Context: x27 moved");
static_assert(offsetof(Ctx, fp) == 80, "Context: fp moved");
static_assert(offsetof(Ctx, lr) == 88, "Context: lr moved");
static_assert(offsetof(Ctx, sp) == 96, "Context: sp moved");
static_assert(offsetof(Ctx, d8) == 104, "Context: d8 moved");
static_assert(offsetof(Ctx, d10) == 120, "Context: d10 moved");
static_assert(offsetof(Ctx, d12) == 136, "Context: d12 moved");
static_assert(offsetof(Ctx, d14) == 152, "Context: d14 moved");
static_assert(sizeof(Ctx) == 168, "Context: size changed");

}

extern "C" {

void rex_fiber_swap(Ctx* from, Ctx* to);

void rex_fiber_entry(void);

}

__asm__(
    ".text\n"
    ".balign 4\n"
    ".global rex_fiber_swap\n"
    ".type rex_fiber_swap, %function\n"
    "rex_fiber_swap:\n"
    "    stp x19, x20, [x0, #0]\n"
    "    stp x21, x22, [x0, #16]\n"
    "    stp x23, x24, [x0, #32]\n"
    "    stp x25, x26, [x0, #48]\n"
    "    stp x27, x28, [x0, #64]\n"
    "    stp x29, x30, [x0, #80]\n"
    "    mov x2, sp\n"
    "    str x2, [x0, #96]\n"
    "    stp d8,  d9,  [x0, #104]\n"
    "    stp d10, d11, [x0, #120]\n"
    "    stp d12, d13, [x0, #136]\n"
    "    stp d14, d15, [x0, #152]\n"
    "\n"
    "    ldp x19, x20, [x1, #0]\n"
    "    ldp x21, x22, [x1, #16]\n"
    "    ldp x23, x24, [x1, #32]\n"
    "    ldp x25, x26, [x1, #48]\n"
    "    ldp x27, x28, [x1, #64]\n"
    "    ldp x29, x30, [x1, #80]\n"
    "    ldr x2, [x1, #96]\n"
    "    mov sp, x2\n"
    "    ldp d8,  d9,  [x1, #104]\n"
    "    ldp d10, d11, [x1, #120]\n"
    "    ldp d12, d13, [x1, #136]\n"
    "    ldp d14, d15, [x1, #152]\n"
    "    ret\n"
    ".size rex_fiber_swap, .-rex_fiber_swap\n"
    "\n"
    ".balign 4\n"
    ".global rex_fiber_entry\n"
    ".type rex_fiber_entry, %function\n"
    "rex_fiber_entry:\n"
    "    mov x29, #0\n"
    "    mov x30, #0\n"
    "    b   rex_fiber_trampoline\n"
    ".size rex_fiber_entry, .-rex_fiber_entry\n");

namespace rex::thread {

thread_local Fiber* Fiber::tls_current_ = nullptr;

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  f->is_thread_fiber_ = true;
  tls_current_ = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  f->stack_.resize(stack_size);

  auto top = reinterpret_cast<uintptr_t>(f->stack_.data()) + f->stack_.size();
  top &= ~uintptr_t(15);
  top -= 16;

  f->context_.sp = top;
  f->context_.lr = reinterpret_cast<uintptr_t>(&rex_fiber_entry);
  f->context_.fp = 0;
  return f;
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = tls_current_;
  tls_current_ = target;
  rex_fiber_swap(&from->context_, &target->context_);
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    tls_current_ = nullptr;
  } else {
    assert(this != tls_current_ && "Destroy on the fiber that is running");
  }
  delete this;
}

}

extern "C" [[noreturn]] void rex_fiber_trampoline(void) {
  rex::thread::Fiber* f = rex::thread::Fiber::Current();
  f->entry_(f->arg_);
  assert(false && "the entry function of a fiber has returned");
  std::abort();
}

#endif
