// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace idroid::threads {

// The parked threads of a process's workqueue, and which of them ends when.
//
// XNU does not keep idle workqueue threads. All but the one parked last end once they have
// been idle for a while, the oldest first and one at a time; a thread that parks while the
// oldest is already overdue ends at once in its place. The rules and the numbers here are
// those of XNU's bsd/pthread/pthread_workqueue.c (workq_push_idle_thread,
// workq_death_policy_evaluate, workq_kill_delay_for_idle_thread; WQ_REDUCE_POOL_WINDOW_USECS,
// wq_death_max_load, wq_max_constrained_threads), written from what that file does.
//
// A thread that stays parked for ever keeps its stack, its pthread, its kernel thread and,
// under ikernel, the host blocks of its traps for as long as the process lives.
//
// Protected by the workqueue's lock. The threads are the caller's; the list only links them.
struct IdleThread {
  IdleThread* newer = nullptr;
  IdleThread* older = nullptr;
  int64_t idle_since = 0;  // ns, of the caller's clock
  bool idle = false;       // on the list
};

class IdleThreads {
 public:
  static constexpr int64_t kWindowNs = 5'000'000'000;  // WQ_REDUCE_POOL_WINDOW_USECS
  static constexpr unsigned kMost = 64;                // wq_max_constrained_threads

  // XNU's is a sysctl (kern.wq_reduce_pool_window_usecs); here only a test shortens it.
  void set_window(int64_t ns) { window_ns_ = ns; }
  int64_t window() const { return window_ns_; }

  // The processors the machine has: up to fls(cpus) + 1 idle threads wait the whole window.
  void set_cpus(unsigned cpus) {
    unsigned bits = 0;
    for (; cpus; cpus >>= 1) ++bits;
    max_load_ = bits + 1;
  }

  unsigned count() const { return count_; }
  unsigned ending() const { return ending_; }
  bool empty() const { return !newest_; }

  // How long the oldest of `idle` threads may be idle: the window for the first max_load,
  // then less with every further one, down to a 64th of it.
  int64_t delay(unsigned idle) const {
    if (idle <= max_load_) return window_ns_;
    const unsigned over = idle - max_load_;
    return (kMost > over ? window_ns_ * (kMost - over) : window_ns_) / kMost;
  }

  // `t` parks at `now`. False: it is not listed and ends now instead: there are too many
  // already, or the oldest is overdue and none is ending. (XNU ends the thread that is on a
  // processor rather than wake the oldest for it, which becomes the newest in its place.)
  bool park(IdleThread* t, int64_t now) {
    IdleThread* oldest = oldest_;
    if (count_ >= kMost || (!ending_ && oldest && now - oldest->idle_since > delay(count_))) {
      if (oldest) {
        unlink(oldest);
        link(oldest, now);
      }
      ++ending_;
      return false;
    }
    link(t, now);
    return true;
  }

  // The newest for a request (the one whose memory is most likely still at hand), or null.
  IdleThread* take() {
    IdleThread* t = newest_;
    if (t) unlink(t);
    return t;
  }

  // The oldest if its time has come: taken off the list and counted as ending, for the
  // caller to wake (or to be, if it is the caller). Null while one is ending, while only
  // one is idle, and while the oldest has time left.
  IdleThread* due(int64_t now) {
    if (ending_ || count_ <= 1) return nullptr;
    IdleThread* oldest = oldest_;
    if (now - oldest->idle_since <= delay(count_)) return nullptr;
    unlink(oldest);
    ++ending_;
    return oldest;
  }

  // When a parked thread that found nothing due should look again; 0: no need to, a single
  // idle thread stays. While one is ending, the next look is a tenth of the window away
  // (the ended thread looks too: ended()).
  int64_t look_at(int64_t now) const {
    if (count_ <= 1) return 0;
    const int64_t at = oldest_->idle_since + delay(count_) + 1;
    return ending_ || at <= now ? now + window_ns_ / 10 : at;
  }

  // A thread that left to end is gone (or was given a new image's work no more: see reset).
  void ended() {
    if (ending_) --ending_;
  }

  void reset() {
    newest_ = oldest_ = nullptr;
    count_ = ending_ = 0;
  }

 private:
  void link(IdleThread* t, int64_t now) {
    t->idle_since = now;
    t->idle = true;
    t->newer = nullptr;
    t->older = newest_;
    if (newest_) newest_->newer = t;
    else oldest_ = t;
    newest_ = t;
    ++count_;
  }

  void unlink(IdleThread* t) {
    (t->newer ? t->newer->older : newest_) = t->older;
    (t->older ? t->older->newer : oldest_) = t->newer;
    t->newer = t->older = nullptr;
    t->idle = false;
    --count_;
  }

  IdleThread* newest_ = nullptr;
  IdleThread* oldest_ = nullptr;
  unsigned count_ = 0;
  unsigned ending_ = 0;
  unsigned max_load_ = 1;
  int64_t window_ns_ = kWindowNs;
};

}  // namespace idroid::threads
