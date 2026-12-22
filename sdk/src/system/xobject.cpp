/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <mutex>
#include <vector>
#include <rex/latched_switch.h>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/stream.h>
#include <rex/system/thread_state.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/string_utils.h>
#include <rex/system/wait_registry.h>
#include <rex/system/xobject.h>
#include <rex/system/stale_stash_rule.h>
#include <rex/system/xenumerator.h>
#include <rex/system/xevent.h>
#include <rex/system/xfile.h>
#include <rex/system/xmodule.h>
#include <rex/system/xmutant.h>
#include <rex/system/xnotifylistener.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xsymboliclink.h>
#include <rex/system/xthread.h>
#include <rex/sys_counters.h>

#include "global_lock_spin.h"

REXCVAR_DEFINE_BOOL(kernel_stale_stash_check, true, "Kernel",
                    "A dispatcher header's stashed handle (memory that once held a kernel object) is used for an "
                    "event, mutant or semaphore only when it names a live object of that kind, else a new object "
                    "replaces it; a critical section's initialisation clears its stash, as the 360 kernel's does. "
                    "false: any stash is used as it is (a reused section could signal another object)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
thread_local std::mutex* t_mutex_released_during_waits = nullptr;
class GuestWaitRelease {
 public:
  explicit GuestWaitRelease(bool blocks) : mutex_(blocks ? t_mutex_released_during_waits : nullptr) {
    if (mutex_)
      mutex_->unlock();
  }
  ~GuestWaitRelease() {
    if (mutex_)
      mutex_->lock();
  }
  GuestWaitRelease(const GuestWaitRelease&) = delete;
  GuestWaitRelease& operator=(const GuestWaitRelease&) = delete;

 private:
  std::mutex* mutex_;
};
}

void rex::system::SetMutexReleasedDuringGuestWaits(std::mutex* mutex) {
  t_mutex_released_during_waits = mutex;
}

REXCVAR_DEFINE_BOOL(banjo_wait_absolute_timeouts, false, "Kernel",
                    "A guest wait with an absolute timeout waits until that time by the guest clock (off: it times out "
                    "at once, as before)");

void rex::system::waitreg::WaitGuestCallers(uint32_t out[5]) {
  for (int i = 0; i < 5; ++i)
    out[i] = 0;
  auto* thread = rex::system::XThread::GetCurrentThread();
  auto* ts = rex::runtime::ThreadState::Get();
  if (!thread || !ts || !ts->context() || !thread->is_guest_thread())
    return;
  out[0] = uint32_t(ts->context()->lr);
  auto* kt = thread->guest_object<rex::system::X_KTHREAD>();
  const uint32_t stack_high = kt ? uint32_t(kt->stack_base) : 0, stack_low = kt ? uint32_t(kt->stack_limit) : 0;
  auto in_stack = [&](uint32_t a) { return stack_low && a >= stack_low && a + 4 <= stack_high; };
  auto* mem = rex::system::kernel_state()->memory();
  uint32_t frame = ts->context()->r1.u32;
  for (int i = 1; i < 5 && in_stack(frame); ++i) {
    const uint32_t prev = rex::memory::load_and_swap<uint32_t>(mem->TranslateVirtual(frame));
    if (prev <= frame || !in_stack(prev - 8))
      break;
    out[i] = rex::memory::load_and_swap<uint32_t>(mem->TranslateVirtual(prev - 8));
    frame = prev;
  }
}

REXCVAR_DECLARE(bool, kernel_handle_lookup_striped);

namespace rex::system {

void ApplyGuestCoreLayoutAtWait();

XObject::XObject(Type type) : kernel_state_(nullptr), pointer_ref_count_(1), type_(type) {
  handles_.reserve(10);
}

XObject::XObject(KernelState* kernel_state, Type type)
    : kernel_state_(kernel_state),
      type_(type),
      pointer_ref_count_(1),
      guest_object_ptr_(0),
      allocated_guest_object_(false) {
  handles_.reserve(10);

  if (kernel_state) {
    kernel_state->object_table()->AddHandle(this, nullptr);
  }
}

XObject::~XObject() {

  if (allocated_guest_object_) {
    uint32_t ptr = guest_object_ptr_ - sizeof(X_OBJECT_HEADER);
    auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(ptr);

    if (header->object_type_ptr) {
      memory()->SystemHeapFree(header->object_type_ptr);
    }

    memory()->SystemHeapFree(ptr);
  }
}

rex::Runtime* XObject::emulator() const {
  return kernel_state_->emulator_;
}
KernelState* XObject::kernel_state() const {
  return kernel_state_;
}
rex::memory::Memory* XObject::memory() const {
  return kernel_state_->memory();
}

XObject::Type XObject::type() const {
  return type_;
}

void XObject::RetainHandle() {
  kernel_state_->object_table()->RetainHandle(handles_[0]);
}

bool XObject::ReleaseHandle() {
  return kernel_state_->object_table()->ReleaseHandle(handles_[0]) == X_STATUS_SUCCESS;
}

X_STATUS XObject::Delete() {
  if (kernel_state_ == nullptr) {
    return X_STATUS_SUCCESS;
  } else {
    if (!name_.empty()) {
      kernel_state_->object_table()->RemoveNameMapping(name_);
    }
    return kernel_state_->object_table()->RemoveHandle(handles_[0]);
  }
}

bool XObject::SaveObject(stream::ByteStream* stream) {
  stream->Write<uint32_t>(allocated_guest_object_);
  stream->Write<uint32_t>(guest_object_ptr_);

  stream->Write(uint32_t(handles_.size()));
  stream->Write(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  return true;
}

bool XObject::RestoreObject(stream::ByteStream* stream) {
  allocated_guest_object_ = stream->Read<uint32_t>() > 0;
  guest_object_ptr_ = stream->Read<uint32_t>();

  handles_.resize(stream->Read<uint32_t>());
  stream->Read(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  for (size_t i = 0; i < handles_.size(); i++) {
    kernel_state_->object_table()->RestoreHandle(handles_[i], this);
  }

  return true;
}

object_ref<XObject> XObject::Restore(KernelState* kernel_state, Type type,
                                     stream::ByteStream* stream) {
  switch (type) {
    case Type::Enumerator:
      break;
    case Type::Event:
      return XEvent::Restore(kernel_state, stream);
    case Type::File:
      return XFile::Restore(kernel_state, stream);
    case Type::IOCompletion:
      break;
    case Type::Module:
      return XModule::Restore(kernel_state, stream);
    case Type::Mutant:
      return XMutant::Restore(kernel_state, stream);
    case Type::NotifyListener:
      return XNotifyListener::Restore(kernel_state, stream);
    case Type::Semaphore:
      return XSemaphore::Restore(kernel_state, stream);
    case Type::Session:
      break;
    case Type::Socket:
      break;
    case Type::SymbolicLink:
      return XSymbolicLink::Restore(kernel_state, stream);
    case Type::Thread:
      return XThread::Restore(kernel_state, stream);
    case Type::Timer:
      break;
    case Type::Undefined:
      break;
  }

  assert_always("No restore handler exists for this object!");
  return nullptr;
}

void XObject::SetAttributes(uint32_t obj_attributes_ptr) {
  if (!obj_attributes_ptr) {
    return;
  }

  auto name = util::TranslateAnsiStringAddress(
      memory(),
      memory::load_and_swap<uint32_t>(memory()->TranslateVirtual(obj_attributes_ptr + 4)));
  if (!name.empty()) {
    name_ = std::string(name);
    kernel_state_->object_table()->AddNameMapping(name_, handles_[0]);
  }
}

uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {
  if (timeout_ticks > 0) {
    if (REXCVAR_GET(banjo_wait_absolute_timeouts)) {
      const int64_t now = static_cast<int64_t>(rex::chrono::Clock::QueryGuestSystemTime());
      if (timeout_ticks <= now)
        return 0;
      const uint64_t ms = static_cast<uint64_t>(timeout_ticks - now) / 10000;
      return ms >= 0xFFFFFFFEull ? 0xFFFFFFFEu : static_cast<uint32_t>(ms);
    }
    assert_always();
    return 0;
  } else if (timeout_ticks < 0) {
    return (uint32_t)(-timeout_ticks / 10000);
  } else {
    return 0;
  }
}

X_STATUS XObject::Wait(uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                       uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();
  REX_SYS_CENSUS(rex::syscount::kCensusWait, 1);
  if (type_ == Type::Mutant) REX_SYS_CENSUS(rex::syscount::kCensusMutantWait, 1);
  auto wait_handle = GetWaitHandle();
  if (!wait_handle) {
    return X_STATUS_SUCCESS;
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  waitreg::Begin(handles_.empty() ? 0u : uint32_t(handles_[0]), uint32_t(type_), 1, waitreg::kWaitOne,
                 opt_timeout ? int64_t(timeout_ms.count()) : -1);
  if (waitreg::ObjectNotesOn() && timeout_ms.count() != 0) [[unlikely]] {
    XThread* self = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr;
    waitreg::NoteObjectSlow(guest_object_ptr_,
                            guest_object_ptr_ ? memory()->TranslateVirtual<const uint8_t*>(guest_object_ptr_) : nullptr,
                            self ? self->guest_object() : 0u);
  }
  auto result = [&] {
    const GuestWaitRelease release(timeout_ms.count() != 0);
    return rex::thread::Wait(wait_handle, alertable ? true : false, timeout_ms);
  }();
  waitreg::End();
  XThread::CheckTitleTermination();
  const bool poll = timeout_ms.count() == 0;
  if (poll) REX_SYS_CENSUS(rex::syscount::kCensusWaitPoll, 1);
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      REX_SYS_CENSUS(rex::syscount::kCensusWaitSignalled, 1);
      WaitCallback();
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      if (poll) REX_SYS_CENSUS(rex::syscount::kCensusWaitPollTimeout, 1);
      rex::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::SignalAndWait(XObject* signal_object, XObject* wait_object, uint32_t wait_reason,
                                uint32_t processor_mode, uint32_t alertable,
                                uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();
  if (wait_object->type() == Type::Event) {
    REX_SYS_CENSUS(rex::syscount::kCensusSignalWaitEvent, 1);
    REX_SYS_SWITCH_COUNT(rex::syscount::kSwitchSignalWaitEvent, 1);
  }
  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  waitreg::NoteSignalOf(signal_object,
                        signal_object->type() == Type::Event ? uint32_t(waitreg::kSet) : uint32_t(waitreg::kRelease));
  waitreg::Begin(wait_object->handles_.empty() ? 0u : uint32_t(wait_object->handles_[0]), uint32_t(wait_object->type_), 1,
                 waitreg::kSignalAndWait, opt_timeout ? int64_t(timeout_ms.count()) : -1);
  auto result = [&] {
    const GuestWaitRelease release(timeout_ms.count() != 0);
    return rex::thread::SignalAndWait(signal_object->GetWaitHandle(), wait_object->GetWaitHandle(),
                                      alertable ? true : false, timeout_ms);
  }();
  waitreg::End();
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      wait_object->WaitCallback();
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      rex::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::WaitMultiple(uint32_t count, XObject** objects, uint32_t wait_type,
                               uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                               uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();
  rex::thread::WaitHandle* inline_handles[64];
  std::vector<rex::thread::WaitHandle*> heap_handles;
  rex::thread::WaitHandle** wait_handles = inline_handles;
  if (count > 64) {
    heap_handles.resize(count);
    wait_handles = heap_handles.data();
  }
  for (size_t i = 0; i < count; ++i) {
    wait_handles[i] = objects[i]->GetWaitHandle();
    assert_not_null(wait_handles[i]);
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  waitreg::Begin(count == 0 || objects[0]->handles_.empty() ? 0u : uint32_t(objects[0]->handles_[0]),
                 count == 0 ? 0u : uint32_t(objects[0]->type_), count, wait_type ? waitreg::kWaitAny : waitreg::kWaitAll,
                 opt_timeout ? int64_t(timeout_ms.count()) : -1);
  if (wait_type) {
    auto result = [&] {
      const GuestWaitRelease release(timeout_ms.count() != 0);
      return rex::thread::WaitAny(wait_handles, count, alertable ? true : false, timeout_ms);
    }();
    waitreg::End();
    XThread::CheckTitleTermination();
    switch (result.first) {
      case rex::thread::WaitResult::kSuccess:
        objects[result.second]->WaitCallback();

        return X_STATUS(result.second);
      case rex::thread::WaitResult::kUserCallback:
        return X_STATUS_USER_APC;
      case rex::thread::WaitResult::kTimeout:
        rex::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case rex::thread::WaitResult::kAbandoned:
        return X_STATUS(X_STATUS_ABANDONED_WAIT_0 + result.second);
      case rex::thread::WaitResult::kFailed:
        return X_STATUS_UNSUCCESSFUL;
    }
  } else {
    auto result = [&] {
      const GuestWaitRelease release(timeout_ms.count() != 0);
      return rex::thread::WaitAll(wait_handles, count, alertable ? true : false, timeout_ms);
    }();
    waitreg::End();
    XThread::CheckTitleTermination();
    switch (result) {
      case rex::thread::WaitResult::kSuccess:
        for (uint32_t i = 0; i < count; i++) {
          objects[i]->WaitCallback();
        }

        return X_STATUS_SUCCESS;
      case rex::thread::WaitResult::kUserCallback:
        return X_STATUS_USER_APC;
      case rex::thread::WaitResult::kTimeout:
        rex::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case rex::thread::WaitResult::kAbandoned:
      case rex::thread::WaitResult::kFailed:
        return X_STATUS_ABANDONED_WAIT_0;
    }
  }
}

uint8_t* XObject::CreateNative(uint32_t size) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  uint32_t total_size = size + sizeof(X_OBJECT_HEADER);

  auto mem = memory()->SystemHeapAlloc(total_size);
  if (!mem) {
    return nullptr;
  }

  allocated_guest_object_ = true;
  memory()->Zero(mem, total_size);
  SetNativePointer(mem + sizeof(X_OBJECT_HEADER), true);

  auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(mem);

  auto object_type = memory()->SystemHeapAlloc(sizeof(X_OBJECT_TYPE));
  if (object_type) {
    header->object_type_ptr = object_type;
  }

  return memory()->TranslateVirtual(guest_object_ptr_);
}

void XObject::SetNativePointer(uint32_t native_ptr, bool uninitialized) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  assert_zero(guest_object_ptr_);

  auto header = kernel_state_->memory()->TranslateVirtual<X_DISPATCH_HEADER*>(native_ptr);

  if (!uninitialized) {
    assert_true(!(header->wait_list_blink & 0x1));
  }

  StashHandle(header, handle());

  guest_object_ptr_ = native_ptr;
}

namespace {

StashKind StashKindOfObject(const XObject* object) {
  if (!object)
    return StashKind::kUnchecked;
  switch (object->type()) {
    case XObject::Type::Event:
      return StashKind::kEvent;
    case XObject::Type::Mutant:
      return StashKind::kMutant;
    case XObject::Type::Semaphore:
      return StashKind::kSemaphore;
    default:
      return StashKind::kUnchecked;
  }
}

bool StaleStashCheckOn() {
  static const bool on = REXCVAR_GET(kernel_stale_stash_check);
  return on;
}

}

object_ref<XObject> XObject::GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                             int32_t as_type) {
  assert_not_null(native_ptr);
  REX_SYS_CENSUS(rex::syscount::kCensusNativeObject, 1);

  auto header = reinterpret_cast<X_DISPATCH_HEADER*>(native_ptr);
  static std::atomic<int8_t> lock_free_latch{0};
  const bool lock_free = ::rex::LatchedFlag(lock_free_latch, [&] { return bool(REXCVAR_GET(kernel_handle_lookup_striped)); });
  constexpr uint32_t kSigBe = rex::byte_swap(static_cast<uint32_t>(kXObjSignature));
  if (lock_free && (reinterpret_cast<uintptr_t>(header) & 3u) == 0u) {
#if defined(__GNUC__) || defined(__clang__)
    const uint32_t flink_be =
        __atomic_load_n(reinterpret_cast<const uint32_t*>(&header->wait_list_flink),
                        __ATOMIC_ACQUIRE);
#else
    const uint32_t flink_be =
        std::atomic_ref<const uint32_t>(*reinterpret_cast<const uint32_t*>(&header->wait_list_flink))
            .load(std::memory_order_acquire);
#endif
    if (flink_be == kSigBe) {
      uint32_t handle = header->wait_list_blink;
      auto object = kernel_state->object_table()->LookupObject<XObject>(handle);
      const int32_t kind_type = as_type == -1 ? int32_t(header->type) : as_type;
      if (StashAnswers(StaleStashCheckOn(), StashKindOfHeader(kind_type), bool(object),
                       StashKindOfObject(object.get())))
        return object;
    }
  }

  auto global_lock = AcquireGlobalSpin(rex::thread::global_critical_region::mutex());

  if (as_type == -1) {
    as_type = header->type;
  }

  if (header->wait_list_flink == kXObjSignature) {
    uint32_t handle = header->wait_list_blink;
    auto object = kernel_state->object_table()->LookupObject<XObject>(handle);
    if (StashAnswers(StaleStashCheckOn(), StashKindOfHeader(as_type), bool(object), StashKindOfObject(object.get())))
      return object;
    static std::atomic<uint32_t> replaced{0};
    if (replaced.fetch_add(1, std::memory_order_relaxed) < 16)
      REXKRNL_WARN("[kobj] stale stashed handle {:08X} (object type {}) on a type {} header: a new object replaces it "
                   "(kernel_stale_stash_check)",
                   handle, object ? uint32_t(object->type()) : 0u, as_type);
  }
  {
    XObject* object = nullptr;
    switch (as_type) {
      case 0:
      case 1:
      {
        auto ev = new XEvent(kernel_state);
        ev->InitializeNative(native_ptr, header);
        object = ev;
      } break;
      case 2:
      {
        auto mutant = new XMutant(kernel_state);
        mutant->InitializeNative(native_ptr, header);
        object = mutant;
      } break;
      case 5:
      {
        auto sem = new XSemaphore(kernel_state);
        auto success = sem->InitializeNative(native_ptr, header);
        assert_true(success);
        object = sem;
      } break;
      case 3:
      case 4:
      case 6:
      case 7:
      case 8:
      case 9:
      case 18:
      case 19:
      case 20:
      case 21:
      case 22:
      case 23:
      case 24:
      default:
        assert_always();
        return NULL;
    }

    StashHandle(header, object->handle());

    return object_ref<XObject>(object);
  }
}

}
