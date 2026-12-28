// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: how the threads of a program wait for a moment (--trace-waits PROGRAMS), in counts and times.
//
// A frame loop sleeps until the moment at which its next frame is to begin (mach_wait_until). visionOS's render loop
// decides between a frame on every tick and one on every second tick from two times (docs/vision/frames.md):
// how long the GPU took, which gpu-host's log has, and how long was left when the loop asked to sleep, which no log
// had. This counts the second for each thread that asks often:
//
//   left   from the ask to the moment asked for; nothing is left where the moment has passed (late)
//   apart  from one moment asked for to the next: the loop's pace
//   busy   from the end of one wait to the next ask: what the thread did and waited for between two frames
//   ran    the CPU time the thread had in that; the rest of busy it waited for others or for a CPU
//
// A line is the least, the middle and the most of each over about a second. Times and counts only: nothing of what
// the program draws or of where its user is.
//
// This file is the count alone, with no clock and no log in it: tests/host/waittracetest.cpp.
#pragma once
#include <algorithm>
#include <cstdint>

namespace idroid::wait_trace {

// Times are ticks of mach_absolute_time, 24 a microsecond; the CPU time is nanoseconds.
constexpr int64_t kTicksPerUs = 24;
constexpr int64_t kLineTicks = 24000000;  // a line about a second after the one before
constexpr int kFewest = 10;               // a thread that asks less often than this in a line's time is not a frame loop
constexpr int kMost = 256;                // asks measured in one line; more are counted only

struct Span {  // microseconds
  int64_t least = 0, middle = 0, most = 0;
};

struct Line {
  int asks = 0;      // in the line's time
  int measured = 0;  // of them, as many as the spans are made of
  int late = 0;      // the moment asked for had passed
  int64_t us = 0;    // the line's time
  Span left, apart, busy, ran;
};

class Thread {
 public:
  // The thread asks at `now` to sleep until `deadline`, having had `cpu_ns` of CPU time so far. True when a line is
  // due: `line` then holds the asks since the last one, this ask not among them, and the count begins anew with it.
  // A thread that asked fewer than kFewest times gives no line.
  bool ask(uint64_t now, uint64_t deadline, uint64_t cpu_ns, Line* line) {
    bool due = false;
    if (!began_) {
      began_ = true;
      begin_ = now;
    } else if (static_cast<int64_t>(now - begin_) >= kLineTicks) {
      due = asks_ >= kFewest;
      if (due) *line = made(now);
      begin_ = now;
      asks_ = n_ = late_ = 0;
    }
    ++asks_;
    const bool late = deadline <= now;  // as the trap has it: such a wait does not sleep
    if (late) ++late_;
    if (have_last_ && n_ < kMost) {
      left_[n_] = late ? 0 : us(deadline, now);
      apart_[n_] = us(deadline, last_deadline_);
      busy_[n_] = now > last_woke_ ? us(now, last_woke_) : 0;  // a wait that a signal ended early: not known
      ran_[n_] = bound((cpu_ns - last_cpu_ns_) / 1000);
      ++n_;
    }
    have_last_ = true;
    last_deadline_ = deadline;
    last_woke_ = late ? now : deadline;
    last_cpu_ns_ = cpu_ns;
    return due;
  }

 private:
  static int32_t bound(uint64_t v) { return v > INT32_MAX ? INT32_MAX : static_cast<int32_t>(v); }
  // From `earlier` to `later` in microseconds, negative where they are the other way round.
  static int32_t us(uint64_t later, uint64_t earlier) {
    return later >= earlier ? bound((later - earlier) / kTicksPerUs) : -bound((earlier - later) / kTicksPerUs);
  }
  static Span span(int32_t* v, int n) {
    if (n <= 0) return {};
    std::sort(v, v + n);
    return {v[0], v[n / 2], v[n - 1]};
  }
  Line made(uint64_t now) {
    Line l;
    l.asks = asks_;
    l.measured = n_;
    l.late = late_;
    l.us = static_cast<int64_t>(now - begin_) / kTicksPerUs;
    l.left = span(left_, n_);
    l.apart = span(apart_, n_);
    l.busy = span(busy_, n_);
    l.ran = span(ran_, n_);
    return l;
  }

  bool began_ = false, have_last_ = false;
  uint64_t begin_ = 0, last_deadline_ = 0, last_woke_ = 0, last_cpu_ns_ = 0;
  int asks_ = 0, n_ = 0, late_ = 0;
  int32_t left_[kMost], apart_[kMost], busy_[kMost], ran_[kMost];
};

// --trace-waits PROGRAMS: the programs whose threads are counted (as --p-cores names them). Set before the first fork.
extern const char* g_programs;
// A process takes on the program at `path`; `listed`: it is among g_programs.
void exec(const char* path, bool listed);
// A thread of this process asks to sleep until `deadline` (the mach_wait_until trap). Nothing where the program is
// not among g_programs.
void note(uint64_t deadline);

}  // namespace idroid::wait_trace
