#pragma once

#include "td/telegram/Client.h"

#include "td/utils/common.h"
#include "td/utils/FlatHashMap.h"
#include "td/utils/Promise.h"
#include "td/utils/Status.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace td {

class MainSessionSnapshotWaiter final {
 public:
  using Snapshot = ClientManager::MainSessionSnapshot;
  using RequestId = ClientManager::SnapshotRequestId;

  static constexpr int CODE_OK = 0;
  static constexpr int CODE_UNAVAILABLE = -1;
  static constexpr int CODE_NOT_AUTHORIZED = -2;
  static constexpr int CODE_UNSUPPORTED = -3;
  static constexpr int CODE_TIMEOUT = -4;
  static constexpr int CODE_CANCELED = -5;

  static void zero_auth_key(std::array<std::uint8_t, 256> &auth_key) {
    volatile std::uint8_t *p = auth_key.data();
    for (std::size_t i = 0; i < auth_key.size(); i++) {
      p[i] = 0;
    }
  }

  static void clear_snapshot_result(Result<Snapshot> &r_snapshot) {
    if (r_snapshot.is_ok()) {
      zero_auth_key(r_snapshot.ok_ref().auth_key);
    }
  }

  std::pair<RequestId, Promise<Snapshot>> create_request() {
    auto state = std::make_shared<State>();
    RequestId request_id = 0;
    {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      request_id = next_request_id_++;
      requests_.emplace(request_id, state);
    }
    auto scrubbed_counter = scrubbed_late_keys_;
    auto promise = PromiseCreator::lambda([state, scrubbed_counter](Result<Snapshot> r_snapshot) mutable {
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->abandoned || state->canceled) {
          if (r_snapshot.is_ok()) {
            clear_snapshot_result(r_snapshot);
            scrubbed_counter->fetch_add(1, std::memory_order_relaxed);
          }
          state->ready = true;
          state->cv.notify_all();
          return;
        }
        state->result = std::move(r_snapshot);
        state->ready = true;
      }
      state->cv.notify_all();
    });
    return {request_id, std::move(promise)};
  }

  int wait(RequestId request_id, std::int32_t timeout_ms, Snapshot &out) {
    out.main_dc_id = 0;
    out.is_test_dc = false;
    out.my_id = 0;
    zero_auth_key(out.auth_key);

    if (request_id <= 0) {
      return CODE_UNAVAILABLE;
    }

    std::shared_ptr<State> state;
    {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      auto it = requests_.find(request_id);
      if (it == requests_.end()) {
        return CODE_UNAVAILABLE;
      }
      state = it->second;
    }

    int code = CODE_UNAVAILABLE;
    bool claimed = false;
    {
      std::unique_lock<std::mutex> lock(state->mutex);
      if (state->wait_claimed) {
        return CODE_UNAVAILABLE;
      }
      state->wait_claimed = true;
      claimed = true;

      if (!state->ready && !state->canceled && timeout_ms > 0) {
        state->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                           [&] { return state->ready || state->canceled; });
      }

      if (state->canceled) {
        state->abandoned = true;
        if (state->result.is_ok()) {
          clear_snapshot_result(state->result);
          scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
        }
        code = CODE_CANCELED;
      } else if (!state->ready) {
        state->abandoned = true;
        code = CODE_TIMEOUT;
      } else {
        auto r_snapshot = std::move(state->result);
        clear_snapshot_result(state->result);
        if (r_snapshot.is_error()) {
          code = r_snapshot.error().code() == 401 ? CODE_NOT_AUTHORIZED : CODE_UNAVAILABLE;
        } else {
          out = r_snapshot.move_as_ok();
          clear_snapshot_result(r_snapshot);
          code = CODE_OK;
        }
      }
    }

    if (claimed) {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      requests_.erase(request_id);
    }
    return code;
  }

  void cancel(RequestId request_id) {
    if (request_id <= 0) {
      return;
    }
    std::shared_ptr<State> state;
    {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      auto it = requests_.find(request_id);
      if (it == requests_.end()) {
        return;
      }
      state = it->second;
    }
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->canceled = true;
      state->abandoned = true;
      if (state->result.is_ok()) {
        clear_snapshot_result(state->result);
        scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
      }
    }
    state->cv.notify_all();
  }

  void cancel_and_discard(RequestId request_id) {
    if (request_id <= 0) {
      return;
    }
    std::shared_ptr<State> state;
    {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      auto it = requests_.find(request_id);
      if (it == requests_.end()) {
        return;
      }
      state = std::move(it->second);
      requests_.erase(it);
    }
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->canceled = true;
      state->abandoned = true;
      if (state->result.is_ok()) {
        clear_snapshot_result(state->result);
        scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
      }
    }
    state->cv.notify_all();
  }

  void cancel_all() {
    std::vector<std::shared_ptr<State>> pending;
    {
      std::lock_guard<std::mutex> lock(registry_mutex_);
      pending.reserve(requests_.size());
      for (auto &it : requests_) {
        pending.push_back(std::move(it.second));
      }
      requests_.clear();
    }
    for (auto &state : pending) {
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->canceled = true;
        state->abandoned = true;
        if (state->result.is_ok()) {
          clear_snapshot_result(state->result);
          scrubbed_late_keys_->fetch_add(1, std::memory_order_relaxed);
        }
      }
      state->cv.notify_all();
    }
  }

  std::size_t pending_count() const {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    return requests_.size();
  }

  std::size_t scrubbed_key_count() const {
    return scrubbed_late_keys_->load(std::memory_order_relaxed);
  }

 private:
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    bool ready = false;
    bool canceled = false;
    bool abandoned = false;
    bool wait_claimed = false;
    Result<Snapshot> result;
  };

  mutable std::mutex registry_mutex_;
  RequestId next_request_id_ = 1;
  FlatHashMap<RequestId, std::shared_ptr<State>> requests_;
  std::shared_ptr<std::atomic<std::size_t>> scrubbed_late_keys_ = std::make_shared<std::atomic<std::size_t>>(0);
};

}  // namespace td
