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

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <forward_list>
#include <mutex>
#include <stop_token>

#include <rex/assert.h>
#include <rex/thread.h>
#include <rex/thread/timer_queue.h>

namespace rex::thread {

using WaitItem = TimerQueueWaitItem;

class TimerQueue {
 public:
  using clock = WaitItem::clock;
  static_assert(clock::is_steady);

 public:
  TimerQueue() {
    dispatch_thread_ =
        std::jthread([this](std::stop_token stop_token) { TimerThreadMain(stop_token); });
  }

  ~TimerQueue() {
    dispatch_thread_.request_stop();
  }

  void TimerThreadMain(std::stop_token stop_token) {
    const auto comp = [](const std::shared_ptr<WaitItem>& left,
                         const std::shared_ptr<WaitItem>& right) {
      return left->due_ < right->due_;
    };
    const auto has_pending = [this] { return !pending_.empty(); };

    set_current_thread_name("rex::thread::TimerQueue");

    std::forward_list<std::shared_ptr<WaitItem>> wait_queue;

    while (!stop_token.stop_requested()) {
      {
        std::forward_list<std::shared_ptr<WaitItem>> wait_items;
        {
          std::unique_lock<std::mutex> lock(mutex_);
          if (pending_.empty()) {
            if (wait_queue.empty()) {
              cv_.wait(lock, stop_token, has_pending);
            } else {
              const auto limit = clock::now() + std::chrono::hours(1);
              cv_.wait_until(lock, stop_token, std::min(wait_queue.front()->due_, limit),
                             has_pending);
            }
          }
          wait_items.swap(pending_);
        }
        wait_items.sort(comp);
        wait_queue.merge(wait_items, comp);
      }

      {
        std::forward_list<std::shared_ptr<WaitItem>> wait_items;
        while (!wait_queue.empty() && wait_queue.front()->due_ <= clock::now()) {
          auto wait_item = std::move(wait_queue.front());
          wait_queue.pop_front();

          auto state = WaitItem::State::kIdle;
          if (wait_item->state_.compare_exchange_strong(state, WaitItem::State::kInCallback,
                                                        std::memory_order_acq_rel)) {
            assert_not_null(wait_item->callback_);
            wait_item->callback_(wait_item->userdata_);

            if (wait_item->interval_ != clock::duration::zero() &&
                wait_item->state_.load(std::memory_order_acquire) !=
                    WaitItem::State::kInCallbackSelfDisarmed) {
              wait_item->due_ += wait_item->interval_;
              const auto now = clock::now();
              if (now - wait_item->due_ > std::chrono::seconds(1)) {
                wait_item->due_ +=
                    ((now - wait_item->due_) / wait_item->interval_ + 1) * wait_item->interval_;
              }
              wait_item->state_.store(WaitItem::State::kIdle, std::memory_order_release);
              wait_item->state_.notify_all();
              wait_items.push_front(std::move(wait_item));
            } else {
              wait_item->state_.store(WaitItem::State::kDisarmed, std::memory_order_release);
              wait_item->state_.notify_all();
            }
          } else {
            assert_true(WaitItem::State::kDisarmed == state);
          }
        }
        wait_items.sort(comp);
        wait_queue.merge(wait_items, comp);
      }
    }
  }

  std::weak_ptr<WaitItem> QueueTimer(std::shared_ptr<WaitItem> wait_item) {
    auto wait_item_weak = std::weak_ptr<WaitItem>(wait_item);

    wait_item->due_ = std::max(clock::now() - wait_item->interval_, wait_item->due_);

    {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_.push_front(std::move(wait_item));
    }
    cv_.notify_one();

    return wait_item_weak;
  }

  std::jthread::id dispatch_thread_id() const { return dispatch_thread_.get_id(); }

 private:
  std::mutex mutex_;
  std::condition_variable_any cv_;
  std::forward_list<std::shared_ptr<WaitItem>> pending_;

  std::jthread dispatch_thread_;
};

rex::thread::TimerQueue timer_queue_;

void TimerQueueWaitItem::Disarm() {
  State state;

  if (std::this_thread::get_id() == parent_queue_->dispatch_thread_id()) {
    state = State::kInCallback;
    if (state_.compare_exchange_strong(state, State::kInCallbackSelfDisarmed,
                                       std::memory_order_acq_rel)) {
      return;
    }
  }

  state = State::kIdle;
  while (!state_.compare_exchange_weak(state, State::kDisarmed, std::memory_order_acq_rel)) {
    if (state == State::kDisarmed) {
      break;
    }
    if (state == State::kInCallback || state == State::kInCallbackSelfDisarmed) {
      state_.wait(state, std::memory_order_acquire);
    }
    state = State::kIdle;
  }
}

std::weak_ptr<WaitItem> QueueTimerOnce(std::function<void(void*)> callback, void* userdata,
                                       WaitItem::clock::time_point due) {
  return timer_queue_.QueueTimer(std::make_shared<WaitItem>(
      std::move(callback), userdata, &timer_queue_, due, WaitItem::clock::duration::zero()));
}

std::weak_ptr<WaitItem> QueueTimerRecurring(std::function<void(void*)> callback, void* userdata,
                                            WaitItem::clock::time_point due,
                                            WaitItem::clock::duration interval) {
  return timer_queue_.QueueTimer(
      std::make_shared<WaitItem>(std::move(callback), userdata, &timer_queue_, due, interval));
}

}
