#pragma once

#include <mutex>
#include <shared_mutex>

namespace renut::gpu {

bool LeanRwlockOn();

class LeanSharedMutex {
 public:
  void lock() {
    if (LeanRwlockOn())
      m_.lock();
    else
      rw_.lock();
  }
  void unlock() {
    if (LeanRwlockOn())
      m_.unlock();
    else
      rw_.unlock();
  }
  void lock_shared() {
    if (LeanRwlockOn())
      m_.lock();
    else
      rw_.lock_shared();
  }
  void unlock_shared() {
    if (LeanRwlockOn())
      m_.unlock();
    else
      rw_.unlock_shared();
  }

 private:
  std::mutex m_;
  std::shared_mutex rw_;
};

}
