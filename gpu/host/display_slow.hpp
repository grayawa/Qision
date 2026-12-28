// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: display_slow.h's rule with its clock, its lock and the wait of a present
// (tests/host/displayslowwaittest.cpp).
#pragma once

#include <time.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "display_slow.h"

class DisplaySlowPace {
 public:
  // The app's word ('IXSW'). Whether the pace is another than before it. A present that waits
  // is woken.
  bool told(uint32_t period_ms, uint32_t for_ms) {
    bool changed;
    {
      std::lock_guard<std::mutex> hold(lock_);
      changed = display_slow_told(&slow_, period_ms, for_ms, now());
    }
    changed_.notify_all();
    return changed;
  }

  // The app is gone. Whether its pace was a slow one.
  bool gone() {
    bool was;
    {
      std::lock_guard<std::mutex> hold(lock_);
      was = display_slow_gone(&slow_, now());
    }
    changed_.notify_all();
    return was;
  }

  // A present begins: waits while the pace is slow and the last present is less than its period
  // ago, and goes on with each word that ends that. Whether it waited.
  bool wait() {
    std::unique_lock<std::mutex> hold(lock_);
    bool waited = false;
    for (;;) {
      const int64_t at = now();
      const int64_t until = display_slow_until(&slow_, at);
      if (!until) break;
      waited = true;
      changed_.wait_for(hold, std::chrono::nanoseconds(until - at));
    }
    display_slow_passed(&slow_, now());
    return waited;
  }

 private:
  static int64_t now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
  }

  std::mutex lock_;
  std::condition_variable changed_;
  DisplaySlow slow_ = {};
};
