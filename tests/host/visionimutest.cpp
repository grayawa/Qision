// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the headset's inertial sensor (kernel/vision_imu.h), between processes: this one serves the panel link
// and writes, children of it read, as the firmware's FastpathLib and ARKitCore do.
//   scripts/test-host.sh
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

#include "../../kernel/commpage.h"
#include "../../kernel/ipc.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/identity.h"
#include "../../kernel/vision_imu.h"
#include "../../kernel/vision_tracking.h"
#include "../../kernel/vm.h"

using namespace idroid;
namespace vi = idroid::vision_imu;

struct Common {
  std::atomic<int> step;
};
static Common* g_common;

static uint64_t now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000000 + static_cast<uint64_t>(t.tv_nsec);
}
static bool g_vision = false;
constexpr uint64_t kAhead = 5000000000;  // mach time is not CLOCK_MONOTONIC

namespace idroid {
bool identity::vision() { return g_vision; }
namespace vm {
int map_anon(uint64_t* addr, uint64_t size, uint64_t, uint32_t, int prot) {
  void* p = mmap(nullptr, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  *addr = reinterpret_cast<uint64_t>(p);
  return p == MAP_FAILED ? 3 : 0;
}
int deallocate(uint64_t addr, uint64_t size) { return munmap(reinterpret_cast<void*>(addr), size); }
}  // namespace vm
namespace proc {
int32_t self_pid() { return getpid(); }
}  // namespace proc
namespace commpage {
uint64_t absolute_time() {
  return static_cast<uint64_t>(static_cast<__uint128_t>(now_ns() + kAhead) * kTimebaseDenom / kTimebaseNumer);
}
}  // namespace commpage
}  // namespace idroid

static int failures = 0;
#define CHECK(what, ...)                             \
  do {                                               \
    if (!(__VA_ARGS__)) {                            \
      printf("FAIL %s (line %d)\n", what, __LINE__); \
      ++failures;                                    \
    }                                                \
  } while (0)

// The last `count` entries, with the checks FastpathLib and ARKit's reader make.
struct Reader {
  const char* at;
  uint64_t last = 0;
  std::vector<vi::Entry> read(uint64_t count) {
    std::vector<vi::Entry> out;
    const vi::Queue q = vi::kQueue;
    uint32_t header[4];
    memcpy(header, at + q.header, sizeof header);
    auto* c = reinterpret_cast<const vi::Control*>(at + q.header + (header[1] + 0x1f) / header[1] * header[1]);
    const uint32_t size = header[2];
    const uint64_t done = c->done.load(std::memory_order_acquire), want = count * size;
    for (uint64_t o = done > want ? done - want : 0; o < done; o += size) {
      vi::Entry e;
      memcpy(&e, at + q.ring + o % q.ring_bytes, sizeof e);
      std::atomic_thread_fence(std::memory_order_acquire);
      const uint64_t begun = c->begun.load(std::memory_order_relaxed);
      if (begun > q.ring_bytes && begun - q.ring_bytes > o) continue;  // lost meanwhile
      if (!e.time_us || e.time_us <= last || (e.flags & 6) != 6) continue;
      last = e.time_us;
      out.push_back(e);
    }
    return out;
  }
};

static int child(const std::function<int()>& body) {
  fflush(stdout);
  const pid_t p = fork();
  if (p == 0) _exit(body());
  return p;
}
static int result(int p) {
  int s = 0;
  waitpid(p, &s, 0);
  return WIFEXITED(s) ? WEXITSTATUS(s) : 100 + WTERMSIG(s);
}
static bool until(int step) {
  for (int i = 0; i < 5000 && g_common->step < step; ++i) usleep(1000);
  return g_common->step >= step;
}
static bool faults(void* at) {
  return result(child([&] {
           signal(SIGSEGV, SIG_DFL);
           *static_cast<volatile char*>(at) = 1;
           return 0;
         })) == 100 + SIGSEGV;
}

int main() {
  shm::init();
  g_common = shm::make<Common>();
  const float gyro[3] = {0, 180, -90}, accel[3] = {0, -1, 0.5f};
  auto sent = [](uint64_t ns, const float* turning, const float* felt) {
    vi::sent((ns + kAhead) * commpage::kTimebaseDenom / commpage::kTimebaseNumer, turning, felt);
  };

  vi::init();
  CHECK("on another system there is none", vi::open() != 0);
  sent(now_ns(), gyro, accel);
  g_vision = true;
  vi::init();

  sent(now_ns(), gyro, accel);  // nobody has it open: left out
  const int reads = child([&] {
    uint64_t address = 0, size = 0;
    if (vi::open() || vi::open() || vi::map(&address, &size)) return 1;
    Reader r{reinterpret_cast<const char*>(address)};
    if (!r.read(100).empty()) return 3;
    if (!vi::meets(address + 10, 1) || vi::meets(address + size, 1) || !vision_tracking::meets(address, size)) return 4;
    uint64_t again = 0;
    if (vi::map(&again, &size) || again != address) return 5;
    if (!faults(reinterpret_cast<void*>(address))) return 6;
    vi::close();
    g_common->step = 1;
    if (!until(2)) return 8;
    const auto e = r.read(100);
    if (e.size() != 5) return 9;
    const int64_t late = static_cast<int64_t>((now_ns() + kAhead) / 1000 - e[4].time_us);
    if (late < 0 || late > 2000000 || e[4].time_us - e[0].time_us != 5000 || e[1].time_us - e[0].time_us != 1250) return 10;
    if (e[2].gyro[1] != 90 * 65536 || e[4].gyro[1] || e[2].accel[1] != -65536) return 15;  // half way
    if (e[0].gyro[0] || std::abs(e[0].gyro[1] - 180 * 65536) > 8 || std::abs(e[0].gyro[2] + 90 * 65536) > 8) return 11;
    if (e[0].accel[0] || e[0].accel[1] != -65536 || e[0].accel[2] != 32768) return 12;
    // More than it holds: the newest stay.
    g_common->step = 3;
    if (!until(4)) return 13;
    const auto many = r.read(100000);
    if (many.size() != vi::kEntries || many.back().accel[0] != 2999) return 14;
    g_common->step = 5;
    pause();  // and it dies with the device open
    return 0;
  });
  CHECK("the reader is ready", until(1));
  const uint64_t base = now_ns();
  sent(base - 5000000, gyro, accel);
  const float still[3] = {};
  sent(base, still, accel);
  sent(base - 2000000, gyro, accel);  // late: older than the last
  sent(base + 300000, gyro, accel);   // closer to it than a sensor's samples are
  const float bad[3] = {NAN, 0, 0};
  sent(now_ns(), bad, accel);
  g_common->step = 2;
  CHECK("two samples, and between them", until(3));
  if (g_common->step >= 3) {
    for (uint64_t i = 0, t = now_ns(); i < 3000; ++i) {
      const float a[3] = {static_cast<float>(i) / 65536, 0, 0};
      sent(t += 1250000, gyro, a);
    }
    g_common->step = 4;
    CHECK("the ring keeps the newest", until(5));
  }
  if (g_common->step >= 5) {
    kill(reads, SIGKILL);
    CHECK("killed", result(reads) == 100 + SIGKILL);
    ipc::g_on_task_gone(reads);
    sent(now_ns(), gyro, accel);  // left out again: a dead process's device is closed
  } else {
    printf("the reader ended with %d\n", result(reads));
  }

  const int later = child([] {
    uint64_t address = 0, size = 0;
    if (vi::open() || vi::map(&address, &size)) return 1;
    Reader r{reinterpret_cast<const char*>(address)};
    if (!r.read(100000).empty()) return 2;  // cleared as the last one closed it
    for (uint64_t i = vi::kRingAt; i < vi::kRingAt + vi::kRingBytes; ++i)
      if (r.at[i]) return 3;
    vi::image();
    return vi::g_mapped ? 4 : 0;
  });
  CHECK("what was is cleared, and another image has nothing open", result(later) == 0);

  // A reader beside a writer that never stops sees whole samples, in their order.
  g_common->step = 0;
  const int beside = child([] {
    uint64_t address = 0, size = 0;
    if (vi::open() || vi::map(&address, &size)) return 1;
    Reader r{reinterpret_cast<const char*>(address)};
    g_common->step = 1;
    uint64_t seen = 0;
    while (g_common->step == 1)
      for (const auto& e : r.read(vi::kEntries)) {
        ++seen;
        if (e.accel[0] != e.accel[1] || e.accel[0] != e.accel[2]) return 2;
      }
    return seen > 1000 ? 0 : 3;
  });
  CHECK("the second reader is ready", until(1));
  uint64_t at = now_ns();
  for (const uint64_t end = at + 500000000; now_ns() < end;) {
    const float v = static_cast<float>(now_ns() / 1000 % 30000) / 65536;
    const float a[3] = {v, v, v};
    sent(at += 1250000, gyro, a);
  }
  g_common->step = 2;
  const int whole = result(beside);
  CHECK("whole samples", whole == 0);
  if (whole) printf("the second reader ended with %d\n", whole);

  printf(failures ? "%d failures\n" : "visionimutest: ok\n", failures);
  return failures != 0;
}
