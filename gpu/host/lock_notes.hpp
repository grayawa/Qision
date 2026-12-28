// SPDX-License-Identifier: GPL-3.0-or-later

// -v: the CPU locks of surfaces the GPU works on (kSurfaceLock), by the process that asks.
//
// Such a lock is where a surface's pages and the GPU's copy of it meet (gpu-host.cpp, at the
// top): after a GPU write the whole copy is written to the pages before the lock is given, and a
// lock to write has the next GPU use read the pages again. For a picture of a display's size
// that is tens of megabytes each way, and a program that locks one per frame pays it per frame
// (docs/vision/frames.md). Once a second, for each process that asked: how many locks,
// how many of them copied, and how long they took here. Counts and times only.
#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

class LockNotes {
 public:
  // One lock by process `pid`: `micros` here, with the device's copy written to the pages
  // (`downloaded`) or not. Returns the process's line where a second of its locks is over, and
  // nothing otherwise; `name()` is asked for the process's name in the log only then. Any thread.
  template <typename Name>
  std::string note(int pid, bool downloaded, uint64_t micros, uint64_t now_us, Name name) {
    std::lock_guard<std::mutex> hold(lock_);
    One& one = by_pid_[pid];
    if (!one.locks) one.since_us = now_us;
    ++one.locks;
    if (downloaded) ++one.downloads, one.download_us += micros;
    one.us += micros;
    if (micros > one.longest_us) one.longest_us = micros;
    // (A lock notes itself as it ends: one that began before the second was over may end after.)
    if (now_us < one.since_us || now_us - one.since_us < 1000000) return {};
    const std::string who = name();
    char line[320];
    snprintf(line, sizeof line,
             "surface locks: %s: %llu in %.2f s, %.1f ms here (longest %.1f); %llu of them wrote the GPU's copy to "
             "the pages, %.1f ms",
             who.c_str(), static_cast<unsigned long long>(one.locks), (now_us - one.since_us) / 1e6, one.us / 1e3,
             one.longest_us / 1e3, static_cast<unsigned long long>(one.downloads), one.download_us / 1e3);
    by_pid_.erase(pid);
    // A process that ended leaves its last part of a second behind: few, and small.
    if (by_pid_.size() > kMost) by_pid_.clear();
    return line;
  }

  static constexpr size_t kMost = 256;

 private:
  struct One {
    uint64_t since_us = 0, locks = 0, downloads = 0, us = 0, download_us = 0, longest_us = 0;
  };
  std::mutex lock_;
  std::map<int, One> by_pid_;
};
