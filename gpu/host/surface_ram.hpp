// SPDX-License-Identifier: GPL-3.0-or-later

// Counts what the surface RAM holds: the one file every IOSurface's pages lie in. The kernel
// gives it a page where somebody first writes one, and ikernel takes a surface's back when the
// surface goes. The GPU works on copies of its own, so a page of a surface it has a copy of is in
// memory twice, and the log says how many are.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

// A surface open at the GPU: its part of the file.
struct SurfaceRamPart {
  uint64_t offset = 0, length = 0;
  bool gpu_wrote = false;  // since its pages were last made current: they hold an older picture
};

struct SurfaceRamCount {
  uint64_t file = 0;      // the bytes the file holds, in memory or swapped out
  uint64_t gpu = 0;       // of them, those of surfaces open at the GPU
  uint64_t outdated = 0;  // of those, the ones of surfaces the GPU wrote since
  size_t surfaces = 0;    // the surfaces open at the GPU

  // Whether it is worth a line after `said`: either number moved by `step` or more.
  bool moved(const SurfaceRamCount& said, uint64_t step) const {
    auto apart = [step](uint64_t a, uint64_t b) { return (a > b ? a - b : b - a) >= step; };
    return apart(file, said.file) || apart(gpu, said.gpu);
  }
};

// Counts the file behind `fd`, `size` bytes long, against `parts`. False where it cannot be read.
// It seeks `fd`, whose offset every holder of the file shares: they map it and punch holes into
// it, and nobody reads or writes at that offset. (An app may not open a memfd a second time.)
inline bool count_surface_ram(int fd, uint64_t size, std::vector<SurfaceRamPart> parts, SurfaceRamCount* out) {
  std::sort(parts.begin(), parts.end(),
            [](const SurfaceRamPart& a, const SurfaceRamPart& b) { return a.offset < b.offset; });
  SurfaceRamCount now;
  now.surfaces = parts.size();
  size_t first = 0;
  uint64_t at = 0;
  bool whole = true;
  while (at < size) {
    const off_t data = lseek(fd, static_cast<off_t>(at), SEEK_DATA);
    if (data < 0) {
      whole = errno == ENXIO;  // no more data
      break;
    }
    const off_t hole = lseek(fd, data, SEEK_HOLE);
    if (hole <= data) {
      whole = false;
      break;
    }
    const uint64_t from = static_cast<uint64_t>(data), to = std::min(static_cast<uint64_t>(hole), size);
    if (from >= to) break;
    now.file += to - from;
    while (first < parts.size() && parts[first].offset + parts[first].length <= from) ++first;
    for (size_t i = first; i < parts.size() && parts[i].offset < to; ++i) {
      const uint64_t lo = std::max(from, parts[i].offset), hi = std::min(to, parts[i].offset + parts[i].length);
      if (lo >= hi) continue;
      now.gpu += hi - lo;
      if (parts[i].gpu_wrote) now.outdated += hi - lo;
    }
    at = to;
  }
  if (whole) *out = now;
  return whole;
}

// The bytes the file behind `fd` holds, by the kernel's own count: one call, however many pieces the
// file is in, but not whose they are. 0 where it cannot be told.
inline uint64_t surface_ram_held(int fd) {
  struct stat now;
  return fstat(fd, &now) == 0 ? static_cast<uint64_t>(now.st_blocks) * 512 : 0;
}

// Gives the system back the memory of `length` bytes from `at`, whole pages, which read zero from then on in every
// mapping of the file. The bytes they held: 0 where there were none, or the system refused.
inline uint64_t surface_ram_empty(int fd, uint64_t at, uint64_t length) {
  uint64_t bytes = 0;
  for (uint64_t from = at; from < at + length;) {
    const off_t data = lseek(fd, static_cast<off_t>(from), SEEK_DATA);
    if (data < 0 || static_cast<uint64_t>(data) >= at + length) break;
    const off_t hole = lseek(fd, data, SEEK_HOLE);
    if (hole <= data) break;
    from = std::min(static_cast<uint64_t>(hole), at + length);
    bytes += from - static_cast<uint64_t>(data);
  }
  int rc;
  do {
    rc = fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(at), static_cast<off_t>(length));
  } while (rc < 0 && errno == EINTR);
  return rc == 0 ? bytes : 0;
}

// When to count: a count walks the whole file, so it comes every fifth second, and at the next one
// where the file holds `step` more or less than at the last count. Windows that open fill it within
// a few seconds.
class SurfaceRamPace {
 public:
  explicit SurfaceRamPace(uint64_t step) : step_(step) {}

  // Whether to count now, a second after the last call, with the file holding `held` bytes.
  bool due(uint64_t held) {
    const bool moved = (held > held_ ? held - held_ : held_ - held) >= step_;
    if (++seconds_ < 5 && !moved) return false;
    seconds_ = 0;
    held_ = held;
    return true;
  }

 private:
  uint64_t step_, held_ = 0;
  int seconds_ = 0;
};

// Says a count that moved by 16 MiB or more, each second while it does (SurfaceRamPace).
class SurfaceRamWatcher {
 public:
  using Parts = std::function<std::vector<SurfaceRamPart>()>;
  using Say = std::function<void(const SurfaceRamCount&)>;
  static constexpr uint64_t kStep = 16ull << 20;

  SurfaceRamWatcher() = default;
  ~SurfaceRamWatcher() { stop(); }
  SurfaceRamWatcher(const SurfaceRamWatcher&) = delete;
  SurfaceRamWatcher& operator=(const SurfaceRamWatcher&) = delete;

  // `each`: called every second, before the count.
  void start(int fd, uint64_t size, Parts parts, Say say, std::function<void()> each = {}) {
    if (thread_.joinable()) return;
    thread_ = std::thread([this, fd, size, parts = std::move(parts), say = std::move(say), each = std::move(each)] {
      pthread_setname_np(pthread_self(), "gpu-surf-ram");
      SurfaceRamCount said;
      SurfaceRamPace pace(kStep);
      std::unique_lock<std::mutex> hold(lock_);
      while (!changed_.wait_for(hold, std::chrono::seconds(1), [this] { return stopping_; })) {
        hold.unlock();
        if (each) each();
        SurfaceRamCount now;
        if (pace.due(surface_ram_held(fd)) && count_surface_ram(fd, size, parts(), &now) && now.moved(said, kStep)) {
          say(now);
          said = now;
        }
        hold.lock();
      }
    });
  }

  void stop() {
    {
      std::lock_guard<std::mutex> hold(lock_);
      stopping_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  std::mutex lock_;
  std::condition_variable changed_;
  bool stopping_ = false;
  std::thread thread_;
};
