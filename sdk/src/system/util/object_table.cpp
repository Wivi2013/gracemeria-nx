/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <cstring>

#include <chrono>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/sys_counters.h>
#include <rex/system/util/object_slot_scan.h>
#include <rex/system/util/object_table.h>
#include <rex/system/xobject.h>
#include <rex/system/xthread.h>

#include "../global_lock_spin.h"

REXCVAR_DEFINE_INT32(global_lock_spin, 48, "Kernel",
                     "Handle-table lookups and guest-object resolution try the "
                     "global critical region this many "
                     "times (CPU yield between tries, ~1 us in total) before "
                     "blocking in the kernel. 0 = block at "
                     "once (the original behaviour)");
REXCVAR_DEFINE_BOOL(kernel_handle_lookup_own_lock, true, "Kernel",
                    "blur-nx (#56, exact): a handle lookup takes the handle "
                    "table's own lock, held only while an entry "
                    "is read or written, not the global critical region (Blur: "
                    "11,700 lookups a second, 218 of them "
                    "finding the global region taken). false: the global "
                    "critical region, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_handle_scan_hint, true, "Kernel",
                    "Port 588 (ds2-nx 4a53af4, exact): a new handle's free slot is searched from where the last one was "
                    "found (a slot freed before it moves the start back), not from the table's start every time: with "
                    "thousands of live handles each new one walked all of them (ds2-nx: 6-10 ms of a 107 ms frame "
                    "while an area loads). The slot found is the same. false: the full walk, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_handle_release_unlocked, true, "Kernel",
                    "Port 589 (ds2-nx 4a53af4): a closed handle's object is released (its destructor run: a file's "
                    "close and write-back, an event's teardown) after the kernel's global critical region is left, not "
                    "inside it, where every other thread's kernel call waited for it (ds2-nx: a file's SD write-back "
                    "held the region up to 30 ms). The handle leaves the table under the region as before. false: "
                    "released inside the region, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_handle_lookup_spin, true, "Kernel",
                    "blur-nx (the Renut audit's #9, exact): a handle lookup "
                    "finding the handle table's own lock taken "
                    "(kernel_handle_lookup_own_lock) tries it global_lock_spin "
                    "times more, a CPU yield between tries, "
                    "before it blocks in the kernel, as the global region's "
                    "lookups did. false: it blocks at once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_handle_lookup_striped, false, "Kernel",
                    "A handle lookup takes no lock: 8 cache-line reader stripes and a writer flag, writers still "
                    "serialised on the table's lock (sleeping-dogs-nx). false: the table's own lock, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::system::util {

namespace {
std::atomic<int8_t> g_lookup_mode{-1};
[[gnu::always_inline]] inline uint8_t LookupMode() {
  int8_t mode = g_lookup_mode.load(std::memory_order_relaxed);
  if (mode < 0) [[unlikely]] {
    mode = int8_t((REXCVAR_GET(kernel_handle_lookup_own_lock) ? 1 : 0) |
                  (REXCVAR_GET(kernel_handle_lookup_striped) ? 2 : 0));
    g_lookup_mode.store(mode, std::memory_order_relaxed);
  }
  return uint8_t(mode);
}
}

namespace {
std::atomic<bool> g_peeked{false};
}
bool ObjectTable::PeekAllowed() {
  auto* state = kernel_state();
  if (!state) return false;
  std::lock_guard<std::mutex> lock(state->object_table()->table_mutex_);
  g_peeked.store(true, std::memory_order_seq_cst);
  return true;
}

struct ObjectTable::ScopedTableWriteLock {
  ObjectTable &ot;
  std::unique_lock<std::mutex> lock;
  const bool striped = LookupMode() == 3u || g_peeked.load(std::memory_order_relaxed);
  explicit ScopedTableWriteLock(ObjectTable &o) : ot(o), lock(o.table_mutex_) {
    if (!striped)
      return;
    ot.writer_active_.store(1u, std::memory_order_seq_cst);
    for (uint32_t i = 0; i < kReaderStripes; ++i) {
      uint32_t spins = 0;
      while (ot.reader_stripes_[i].count.load(std::memory_order_seq_cst) !=
             0u) {
        if (++spins < 256) {
          CpuRelax();
        } else {
          std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
      }
    }
  }
  ~ScopedTableWriteLock() {
    if (striped)
      ot.writer_active_.store(0u, std::memory_order_release);
  }
};

ObjectTable::ObjectTable() {}

ObjectTable::~ObjectTable() { Reset(); }

void ObjectTable::Reset() {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry *old_table;
  uint32_t old_capacity;
  {
    ScopedTableWriteLock table_lock(*this);
    old_table = table_;
    old_capacity = table_capacity_;
    table_capacity_ = 0;
    last_free_entry_ = 0;
    scan_from_ = 0;
    table_ = nullptr;
  }

  for (uint32_t n = 0; n < old_capacity; n++) {
    ObjectTableEntry &entry = old_table[n];
    if (entry.object) {
      entry.object->Release();
    }
  }
  free(old_table);
}

X_STATUS ObjectTable::FindFreeSlot(uint32_t *out_slot) {
  uint32_t slot = last_free_entry_;
  uint32_t scan_count = 0;
  static const bool use_hint = REXCVAR_GET(kernel_handle_scan_hint);
  if (use_hint) {
    const uint32_t start = rex::system::util::ObjectSlotScanStart(scan_from_, last_free_entry_, table_capacity_);
    const uint32_t rank = rex::system::util::ObjectSlotScanRank(start, last_free_entry_, table_capacity_);
    if (rank != UINT32_MAX) {
      slot = start;
      scan_count = rank;
    }
  }
  while (scan_count < table_capacity_) {
    ObjectTableEntry &entry = table_[slot];
    if (!entry.object) {
      if (use_hint)
        scan_from_ = slot;
      *out_slot = slot;
      return X_STATUS_SUCCESS;
    }
    scan_count++;
    slot = (slot + 1) % table_capacity_;
    if (slot == 0) {
      scan_count++;
      slot++;
    }
  }

  uint32_t new_table_capacity = std::max(16 * 1024u, table_capacity_ * 2);
  if (!Resize(new_table_capacity)) {
    return X_STATUS_NO_MEMORY;
  }

  slot = ++last_free_entry_;
  *out_slot = slot;

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Resize(uint32_t new_capacity) {
  uint32_t new_size = new_capacity * sizeof(ObjectTableEntry);
  uint32_t old_size = table_capacity_ * sizeof(ObjectTableEntry);
  ScopedTableWriteLock table_lock(
      *this);
  auto new_table =
      reinterpret_cast<ObjectTableEntry *>(realloc(table_, new_size));
  if (!new_table) {
    return false;
  }

  if (new_size > old_size) {
    std::memset(reinterpret_cast<uint8_t *>(new_table) + old_size, 0,
                new_size - old_size);
  }

  last_free_entry_ = table_capacity_;
  scan_from_ = 0;
  table_capacity_ = new_capacity;
  table_ = new_table;

  return true;
}

X_STATUS ObjectTable::AddHandle(XObject *object, X_HANDLE *out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;

  uint32_t handle = 0;
  {
    auto global_lock = global_critical_region_.Acquire();

    uint32_t slot = 0;
    result = FindFreeSlot(&slot);

    if (XSUCCEEDED(result)) {
      {
        ScopedTableWriteLock table_lock(*this);
        ObjectTableEntry &entry = table_[slot];
        entry.object = object;
        entry.handle_ref_count = 1;
      }
      handle = XObject::kHandleBase + (slot << 2);
      object->handles().push_back(handle);

      object->Retain();

      REXSYS_NOISY_DEBUG("Added handle:{:08X} for {}", handle,
                         typeid(*object).name());
    }
  }

  if (XSUCCEEDED(result)) {
    if (out_handle) {
      *out_handle = handle;
    }
  }

  return result;
}

X_STATUS ObjectTable::DuplicateHandle(X_HANDLE handle, X_HANDLE *out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;
  handle = TranslateHandle(handle);

  XObject *object = LookupObject(handle, false);
  if (object) {
    result = AddHandle(object, out_handle);
    object->Release();
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

X_STATUS ObjectTable::RetainHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  entry->handle_ref_count++;
  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::ReleaseHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (--entry->handle_ref_count == 0) {
    static const bool release_unlocked = REXCVAR_GET(kernel_handle_release_unlocked);
    if (!release_unlocked)
      return RemoveHandle(handle);
    XObject *released = nullptr;
    const X_STATUS result = RemoveHandleLocked(handle, &released);
    global_lock.unlock();
    if (released)
      released->Release();
    return result;
  }

  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::RemoveHandle(X_HANDLE handle) {
  static const bool release_unlocked = REXCVAR_GET(kernel_handle_release_unlocked);
  XObject *released = nullptr;
  X_STATUS result;
  {
    auto global_lock = global_critical_region_.Acquire();
    result = RemoveHandleLocked(handle, &released);
    if (released && !release_unlocked) {
      released->Release();
      released = nullptr;
    }
  }
  if (released)
    released->Release();
  return result;
}

X_STATUS ObjectTable::RemoveHandleLocked(X_HANDLE handle, XObject **out_release) {
  X_STATUS result = X_STATUS_SUCCESS;
  *out_release = nullptr;

  handle = TranslateHandle(handle);
  if (!handle) {
    return X_STATUS_INVALID_HANDLE;
  }

  ObjectTableEntry *entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (entry->object) {
    auto object = entry->object;
    {
      ScopedTableWriteLock table_lock(*this);
      entry->object = nullptr;
    }
    scan_from_ = rex::system::util::ObjectSlotScanHintAfterFree(scan_from_, GetHandleSlot(handle), last_free_entry_,
                                                                table_capacity_);
    assert_zero(entry->handle_ref_count);
    entry->handle_ref_count = 0;

    auto handle_entry =
        std::find(object->handles().begin(), object->handles().end(), handle);
    if (handle_entry != object->handles().end()) {
      object->handles().erase(handle_entry);
    }

    REXSYS_NOISY_DEBUG("Removed handle:{:08X} for {}", handle,
                       typeid(*object).name());

    if (!object->name().empty()) {
      RemoveNameMapping(object->name());
    }
    *out_release = object;
  }

  return result;
}

std::vector<object_ref<XObject>> ObjectTable::GetAllObjects() {
  auto lock = global_critical_region_.Acquire();
  std::vector<object_ref<XObject>> results;

  for (uint32_t slot = 0; slot < table_capacity_; slot++) {
    auto &entry = table_[slot];
    if (entry.object && std::find(results.begin(), results.end(),
                                  entry.object) == results.end()) {
      entry.object->Retain();
      results.push_back(object_ref<XObject>(entry.object));
    }
  }

  return results;
}

void ObjectTable::PurgeAllObjects() {
  auto lock = global_critical_region_.Acquire();
  std::vector<XObject *> purged;
  {
    ScopedTableWriteLock table_lock(*this);
    for (uint32_t slot = 0; slot < table_capacity_; slot++) {
      auto &entry = table_[slot];
      if (entry.object && !entry.object->is_host_object()) {
        entry.handle_ref_count = 0;
        purged.push_back(entry.object);
        entry.object = nullptr;
      }
    }
    scan_from_ = 0;
  }
  for (XObject *object : purged) {
    object->Release();
  }
}

ObjectTable::ObjectTableEntry *ObjectTable::LookupTable(X_HANDLE handle) {
  handle = TranslateHandle(handle);
  if (!handle) {
    return nullptr;
  }

  auto global_lock = global_critical_region_.Acquire();

  uint32_t slot = GetHandleSlot(handle);
  if (slot < table_capacity_) {
    return &table_[slot];
  }

  return nullptr;
}

template <>
object_ref<XObject> ObjectTable::LookupObject<XObject>(X_HANDLE handle) {
  auto object = ObjectTable::LookupObject(handle, false);
  auto result = object_ref<XObject>(reinterpret_cast<XObject *>(object));
  return result;
}

XObject *ObjectTable::LookupObject(X_HANDLE handle, bool already_locked) {
  handle = TranslateHandle(handle);
  if (!handle) {
    return nullptr;
  }

  XObject *object = nullptr;
  const uint8_t lookup_mode = LookupMode();
  const bool own_lock = (lookup_mode & 1u) != 0;
  if (lookup_mode == 3u) {
    thread_local uint32_t tl_stripe = UINT32_MAX;
    uint32_t stripe = tl_stripe;
    if (stripe == UINT32_MAX) [[unlikely]] {
      stripe = next_reader_stripe_.fetch_add(1u, std::memory_order_relaxed) &
               (kReaderStripes - 1u);
      tl_stripe = stripe;
    }
    reader_stripes_[stripe].count.fetch_add(1u, std::memory_order_seq_cst);
    if (writer_active_.load(std::memory_order_seq_cst) == 0u) [[likely]] {
      REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
      const uint32_t slot = GetHandleSlot(handle);
      if (slot < table_capacity_) {
        object = table_[slot].object;
        if (object) {
          object->Retain();
        }
      }
      reader_stripes_[stripe].count.fetch_sub(1u, std::memory_order_release);
      return object;
    }
    reader_stripes_[stripe].count.fetch_sub(1u, std::memory_order_release);
  }
  std::unique_lock<std::recursive_mutex> region;
  std::unique_lock<std::mutex> table_lock;
  if (own_lock) {
    table_lock = std::unique_lock<std::mutex>(table_mutex_, std::try_to_lock);
    if (!table_lock.owns_lock()) {
      REX_SYS_COUNT(rex::syscount::kObjBlocked, 1);
      static const bool spin = REXCVAR_GET(kernel_handle_lookup_spin);
      bool got = false;
      if (spin) {
        for (int32_t i = REXCVAR_GET(global_lock_spin); i > 0 && !got; --i) {
          CpuRelax();
          got = table_lock.try_lock();
        }
      }
      if (!got)
        table_lock.lock();
    }
  } else if (!already_locked) {
    region = AcquireGlobalSpin(global_critical_region_.mutex(),
                               rex::syscount::kObjBlocked);
  }
  REX_SYS_COUNT(rex::syscount::kObjLookup, 1);

  uint32_t slot = GetHandleSlot(handle);

  if (slot < table_capacity_) {
    ObjectTableEntry &entry = table_[slot];
    if (entry.object) {
      object = entry.object;
    }
  }

  if (object) {
    object->Retain();
  }

  return object;
}

void ObjectTable::GetObjectsByType(XObject::Type type,
                                   std::vector<object_ref<XObject>> *results) {
  auto global_lock = global_critical_region_.Acquire();
  for (uint32_t slot = 0; slot < table_capacity_; ++slot) {
    auto &entry = table_[slot];
    if (entry.object) {
      if (entry.object->type() == type) {
        entry.object->Retain();
        results->push_back(object_ref<XObject>(entry.object));
      }
    }
  }
}

X_HANDLE ObjectTable::TranslateHandle(X_HANDLE handle) {
  if (handle == 0xFFFFFFFF) {
    return 0;
  } else if (handle == 0xFFFFFFFE) {
    return XThread::GetCurrentThreadHandle();
  } else {
    return handle;
  }
}

X_STATUS ObjectTable::AddNameMapping(const std::string_view name,
                                     X_HANDLE handle) {
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  if (name_table_.count(string::string_key_case(name))) {
    return X_STATUS_OBJECT_NAME_COLLISION;
  }
  name_table_.insert({string::string_key_case::create(name), handle});
  return X_STATUS_SUCCESS;
}

void ObjectTable::RemoveNameMapping(const std::string_view name) {
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  auto it = name_table_.find(string::string_key_case(name));
  if (it != name_table_.end()) {
    name_table_.erase(it);
  }
}

X_STATUS ObjectTable::GetObjectByName(const std::string_view name,
                                      X_HANDLE *out_handle) {
  X_HANDLE handle;
  {
    std::lock_guard<std::mutex> name_lock(name_mutex_);
    auto it = name_table_.find(string::string_key_case(name));
    if (it == name_table_.end()) {
      *out_handle = X_INVALID_HANDLE_VALUE;
      return X_STATUS_OBJECT_NAME_NOT_FOUND;
    }
    handle = it->second;
  }
  *out_handle = handle;

  auto obj = LookupObject(handle, false);
  if (obj) {
    obj->RetainHandle();
    obj->Release();
  }

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Save(stream::ByteStream *stream) {
  stream->Write<uint32_t>(table_capacity_);
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto &entry = table_[i];
    stream->Write<int32_t>(entry.handle_ref_count);
  }

  return true;
}

bool ObjectTable::Restore(stream::ByteStream *stream) {
  Resize(stream->Read<uint32_t>());
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto &entry = table_[i];
    entry.handle_ref_count = stream->Read<int32_t>();
  }

  return true;
}

X_STATUS ObjectTable::RestoreHandle(X_HANDLE handle, XObject *object) {
  uint32_t slot = GetHandleSlot(handle);
  assert_true(table_capacity_ > slot);

  if (table_capacity_ > slot) {
    {
      ScopedTableWriteLock table_lock(*this);
      table_[slot].object = object;
    }
    object->Retain();
  }

  return X_STATUS_SUCCESS;
}

}
