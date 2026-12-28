// SPDX-License-Identifier: GPL-3.0-or-later

// Watches how many memory mappings this process has. The kernel allows 65,530 of them
// (vm.max_map_count), and at the limit the next allocation of any thread fails and ends the
// process. A GPU driver comes near it by itself: Adreno's compiler keeps a block of some 25 KB
// for each step of a large shader, and scudo gives each block a mapping and a guard. The log
// then only shows a failed allocation, far from its cause, so the count is said well before.
#pragma once
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

// The mappings of a process by who made them, from the text of /proc/<pid>/maps in pieces.
class MapCount {
 public:
  void add(const char* text, size_t size) {
    for (size_t i = 0; i < size; i++) {
      if (text[i] == '\n') {
        line();
        length_ = 0;
      } else if (length_ < sizeof line_ - 1) {
        line_[length_++] = text[i];
      }
    }
  }

  size_t total() const { return total_; }
  size_t heap() const { return heap_; }    // malloc's blocks (scudo)
  size_t guard() const { return guard_; }  // no access: the guards between them, reserved room
  size_t gpu() const { return gpu_; }      // the GPU driver's buffers
  size_t other() const { return total_ - heap_ - guard_ - gpu_; }

 private:
  void line() {
    if (length_ == 0) return;
    line_[length_] = 0;
    total_++;
    const char* perms = strchr(line_, ' ');
    if (perms != nullptr && strncmp(perms + 1, "---", 3) == 0) {
      guard_++;
    } else if (strstr(line_, "[anon:scudo") != nullptr) {
      heap_++;
    } else if (strstr(line_, "/dev/kgsl") != nullptr || strstr(line_, "/dev/mali") != nullptr ||
               strstr(line_, "/dev/dri/") != nullptr) {
      gpu_++;
    }
  }

  char line_[512];
  size_t length_ = 0;
  size_t total_ = 0, heap_ = 0, guard_ = 0, gpu_ = 0;
};

// When to say something: at each new step of the limit, and again for a step the count had
// fallen well below in between.
class MapAlarm {
 public:
  explicit MapAlarm(size_t limit) : limit_(limit) {}

  // The step reached for the first time, in percent of the limit, or 0.
  unsigned look(size_t count) {
    unsigned reached = 0;
    for (unsigned step : kSteps)
      if (count >= at(step)) reached = step;
    if (reached > said_) {
      said_ = reached;
      return reached;
    }
    // A tenth of the limit below a step: it counts as new the next time.
    while (said_ != 0 && count + limit_ / 10 < at(said_)) said_ = below(said_);
    return 0;
  }

  // A count that could reach the limit within seconds is looked at more often.
  std::chrono::seconds next(size_t count) const {
    return std::chrono::seconds(count >= at(kSteps[0]) ? 1 : 5);
  }

  size_t limit() const { return limit_; }

 private:
  static constexpr unsigned kSteps[] = {40, 60, 75, 90};

  size_t at(unsigned step) const { return limit_ / 100 * step; }
  static unsigned below(unsigned step) {
    unsigned before = 0;
    for (unsigned s : kSteps)
      if (s < step) before = s;
    return before;
  }

  size_t limit_;
  unsigned said_ = 0;
};

class MapWatcher {
 public:
  using Say = std::function<void(unsigned percent, const MapCount&, size_t limit)>;

  MapWatcher() = default;
  ~MapWatcher() { stop(); }
  MapWatcher(const MapWatcher&) = delete;
  MapWatcher& operator=(const MapWatcher&) = delete;

  void start(Say say) {
    if (thread_.joinable()) return;
    say_ = std::move(say);
    thread_ = std::thread([this] { run(); });
  }

  void stop() {
    {
      std::lock_guard<std::mutex> hold(lock_);
      stopping_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

  static bool count(const char* path, MapCount* out) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char text[16384];
    ssize_t n;
    while ((n = read(fd, text, sizeof text)) > 0) out->add(text, static_cast<size_t>(n));
    close(fd);
    return n == 0;
  }

  // The kernel's limit, or its default where an app may not read it.
  static size_t limit() {
    size_t value = 0;
    if (FILE* f = fopen("/proc/sys/vm/max_map_count", "re")) {
      if (fscanf(f, "%zu", &value) != 1) value = 0;
      fclose(f);
    }
    return value != 0 ? value : 65530;
  }

 private:
  void run() {
    pthread_setname_np(pthread_self(), "gpu-maps");
    MapAlarm alarm(limit());
    std::unique_lock<std::mutex> hold(lock_);
    while (!stopping_) {
      hold.unlock();
      MapCount now;
      const bool known = count("/proc/self/maps", &now);
      if (known)
        if (const unsigned percent = alarm.look(now.total())) say_(percent, now, alarm.limit());
      hold.lock();
      changed_.wait_for(hold, alarm.next(now.total()), [this] { return stopping_; });
    }
  }

  Say say_;
  std::mutex lock_;
  std::condition_variable changed_;
  bool stopping_ = false;
  std::thread thread_;
};
