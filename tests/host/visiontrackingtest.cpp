// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the headset's tracking on its way to arkitd (kernel/vision_tracking.h), between two processes as in
// visionOS: this one serves the panel link and writes, children of it are arkitd and others who would like to
// be. The arena, the lock and the descriptor's way from one process to the other are the real ones.
//   scripts/test-host.sh
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <vector>

#include "../../kernel/commpage.h"
#include "../../kernel/fileport.h"
#include "../../kernel/hostlink.h"
#include "../../kernel/identity.h"
#include "../../kernel/ipc.h"
#include "../../kernel/fileport.cpp"  // count live keys in the shared queues
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/vision_head.h"
#include "../../kernel/vision_imu.h"
#include "../../kernel/vision_tracking.h"
#include "../../kernel/vm.h"

using namespace idroid;
namespace vt = idroid::vision_tracking;

// What the processes tell each other.
struct Common {
  std::atomic<uint32_t> asked, asks;  // hostlink::tracking: the last kinds, how many times
  std::atomic<int> step, samples, sample, begun;  // of the inertial sensor: how many; the last one is as expected (1)
};
static Common* g_common;
static bool g_vision = false;

namespace idroid {
bool identity::vision() { return g_vision; }
char g_exe_path[1024] = "/sbin/launchd";
int create_host_thread(pthread_t* t, const pthread_attr_t* attr, void* (*fn)(void*), void* arg) {
  return pthread_create(t, attr, fn, arg);
}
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
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>((static_cast<__uint128_t>(t.tv_sec) * 1000000000 + t.tv_nsec) * kTimebaseDenom / kTimebaseNumer) + 5000;
}
}  // namespace commpage
namespace kevent {
void fd_duplicated(int, int) {}
void fd_gone(int) {}
}
namespace trap {
void necp_duplicated(int, int, bool, bool) {}
void net_fd_closed(int) {}
}
namespace ipc {
static uint64_t deferred;
void defer_fileport(uint64_t key) { deferred = key; }
int watch_fileports() { return -1; }
void notify_fileport_drop(int) {}
}
namespace hostlink {
void tracking(uint32_t kinds) {
  g_common->asked = kinds;
  ++g_common->asks;
}
}  // namespace hostlink
namespace vision_imu {
void sent(uint64_t time_mach, const float gyro[3], const float accel[3]) {
  g_common->sample = gyro[1] == 180 && std::fabs(accel[1] + 1) < 1e-6 && time_mach ? 1 : 2;
  ++g_common->samples;
}
}  // namespace vision_imu
namespace vision_head {
vision_pose::Pose room() {
  vision_pose::Pose p{};
  p.position[1] = 1.5;
  p.orientation[3] = 1;
  return p;
}
// It turns and rises: a radian and a metre a second.
vision_pose::Pose in_room(uint64_t time_ns, uint32_t* number) {
  vision_pose::Pose p{};
  const double t = static_cast<double>(time_ns % 1000000000) / 1e9;
  p.position[1] = t;
  p.orientation[1] = std::sin(t / 2), p.orientation[3] = std::cos(t / 2);
  *number = 3;
  return p;
}
void begin(uint64_t) { ++g_common->begun; }
}  // namespace vision_head
}  // namespace idroid

constexpr uint32_t kOff = kIdtrWornKnown, kWorn = kIdtrWornKnown | kIdtrWorn;

static int failures = 0;
#define CHECK(what, ...)                                             \
  do {                                                               \
    if (!(__VA_ARGS__)) {                                            \
      printf("FAIL %s (line %d)\n", what, __LINE__);                 \
      ++failures;                                                    \
    }                                                                \
  } while (0)

constexpr int32_t kNotPermitted = static_cast<int32_t>(0xe00002e2), kTimeout = static_cast<int32_t>(0xe00002d6),
                  kAborted = static_cast<int32_t>(0xe00002eb), kBadArgument = static_cast<int32_t>(0xe00002c2);

static uint64_t now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}

// A made-up record with something in every part.
static vt::Record made(uint32_t number, uint32_t kinds = vt::kKinds) {
  vt::Record r{};
  r.magic = kIdtrMagic;
  r.version = vt::kVersion;
  r.size = sizeof r;
  r.kinds = kinds;
  r.number = number;
  r.state = kIdtrStateNormal;
  r.time_ns = now_ns() + 25000000;
  r.made_ns = now_ns();
  r.head.position[0] = static_cast<float>(number);
  r.gaze.flags = kIdtrOrientationValid;
  r.gaze.direction[2] = -1;
  r.gaze.sample_ns = r.made_ns;
  for (vt::Hand& h : r.hands) {
    h.flags = kIdtrHandTracked;
    for (vt::Joint& j : h.joints) j.radius = static_cast<float>(number);
  }
  return r;
}
static void send(const vt::Record& r, int source = 7) { vt::sent(source, reinterpret_cast<const uint8_t*>(&r)); }

// The head now, turning at half a turn a second.
static void send_now(uint32_t number, uint64_t time, int source = 7) {
  const float f[13] = {static_cast<float>(number), 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, static_cast<float>(M_PI), 0};
  vt::sent_now(source, 0x3f, 5, time, f);
}

static bool step(int n) {
  for (int i = 0; i < 5000; ++i) {
    if (g_common->step.load() >= n) return true;
    usleep(1000);
  }
  printf("FAIL step %d did not come\n", n);
  ++failures;
  return false;
}
static void next(int n) { g_common->step = n; }

// A process as launchd starts it, through xpcproxy or not, or as another program does.
static pid_t start(const char* through, const char* program, const std::function<void()>& body) {
  fflush(stdout);
  fileport::before_fork();
  const pid_t pid = fork();
  fileport::after_fork(pid == 0);
  if (pid) return pid;
  failures = 0;
  vt::reset_after_fork();
  if (through) {
    vt::image(g_exe_path, through);
    snprintf(g_exe_path, sizeof g_exe_path, "%s", through);
  }
  vt::image(g_exe_path, program);
  snprintf(g_exe_path, sizeof g_exe_path, "%s", program);
  body();
  fflush(stdout);
  _exit(failures ? 1 : 0);
}
static int ports() {
  shm::Hold hold(fileport::table->lock);
  int live = 0;
  for (const auto& e : fileport::table->entries) live += e.key != 0;
  return live;
}

static void reap_tracking(pid_t pid) {
  const int before = ports();
  ipc::g_on_task_gone(pid);
  CHECK("no close under IPC lock", ports() == before);
  if (ipc::deferred) fileport::port_gone(ipc::deferred);
  ipc::deferred = 0;
}

static void end(pid_t pid, const char* what) {
  int status = 0;
  waitpid(pid, &status, 0);
  CHECK(what, WIFEXITED(status) && WEXITSTATUS(status) == 0);
  reap_tracking(pid);
  vt::asked();
}
static bool all_zero(const void* p, size_t n) {
  const uint8_t* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i)
    if (b[i]) return false;
  return true;
}

static void refused() {
  uint64_t c = 0, a = 0, s = 0, n = 0;
  for (uint32_t kind : {1u, 2u, 4u, 7u, 8u}) CHECK("open is refused", vt::open(kind, &c) == kNotPermitted && !c);
  CHECK("map is refused", vt::map(1 << 8, &a, &s) == kNotPermitted && !a && !s);
  CHECK("wait is refused", vt::wait(1 << 8, 0, 0, &n) == kNotPermitted && !n);
  const float place[7] = {0, 0, 0, 0, 0, 0, 1};
  CHECK("the sensor's place is refused", vt::sensor(1 << 8, place) == kNotPermitted);
  CHECK("nothing is asked for", g_common->asked == 0 && g_common->asks == 0);
}

static void who_may_open() {
  const char* const proxy = "/usr/libexec/xpcproxy";
  end(start(proxy, "/usr/libexec/backboardd", refused), "another daemon");
  end(start(proxy, "/private/var/containers/Bundle/Application/A/App.app/App", refused), "an app");
  end(start(proxy, "/private/var/containers/Bundle/Application/A/App.app/usr/libexec/arkitd", refused), "a path that ends alike");
  // An app that starts the real arkitd, with what it likes in its environment, is not launchd.
  end(start("/private/var/containers/Bundle/Application/A/App.app/App", vt::kReader, refused), "arkitd started by an app");
  end(start("/bin/sh", vt::kReader, refused), "arkitd started by a shell");
  // Nor by way of launchd's own programs.
  end(start("/bin/sh", "/sbin/launchd", [] {
        vt::image(g_exe_path, vt::kReader);
        snprintf(g_exe_path, sizeof g_exe_path, "%s", vt::kReader);
        refused();
      }), "arkitd started by an app's launchd");
  for (const char* through : {proxy, static_cast<const char*>(nullptr)})
    end(start(through, vt::kReader, [] {
          uint64_t c = 0;
          CHECK("arkitd may open", vt::open(kIdtrHead, &c) == 0 && c);
          CHECK("a kind that is none", vt::open(0, &c) == kBadArgument && vt::open(16, &c) == kBadArgument);
        }), "arkitd");
  g_common->asked = g_common->asks = 0;
}

static void kinds_and_memory() {
  const pid_t reader = start("/usr/libexec/xpcproxy", vt::kReader, [] {
    uint64_t hands = 0, gaze = 0, address = 0, size = 0, other = 0, n = 0;
    CHECK("open hands", vt::open(kIdtrHands, &hands) == 0);
    CHECK("hands bring the head", g_common->asked == (kIdtrHands | kIdtrHead));
    CHECK("map", vt::map(hands, &address, &size) == 0 && size == vt::kMemoryBytes);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(address);
    CHECK("the header", m->magic == kIdtmMagic && m->version == 1 && m->first_slot == vt::kFirstSlot &&
                            m->slot_size == vt::kSlotSize && m->slots == vt::kSlots && m->newest == 0);
    CHECK("it is known as not to be handed on", vt::meets(address, 1) && vt::meets(address - 4096, 4097) &&
                                                    !vt::meets(address - 4096, 4096) && !vt::meets(address + size, 1));
    // Read only, as the page tables have it.
    int fds[2];
    CHECK("pipe", pipe(fds) == 0 && write(fds[1], "x", 1) == 1);
    CHECK("a write to it fails", read(fds[0], reinterpret_cast<void*>(address), 1) == -1 && errno == EFAULT);
    CHECK("no record yet", vt::wait(hands, 0, 5, &n) == kTimeout && n == 0);
    next(1);  // records 1 to 3, the first with what was not asked for
    vt::Record r;
    for (int i = 0; i < 2000 && m->newest < 3; ++i) usleep(1000);
    CHECK("a wait returns at once when a newer record is there", vt::wait(hands, 2, 1000, &n) == 0 && n == 3);
    CHECK("take", idtm_take(m, 3, &r) && r.number == 3 && r.hands[1].joints[25].radius == 3);
    CHECK("no gaze: nobody asked", r.kinds == 3 && all_zero(&r.gaze, sizeof r.gaze));
    CHECK("the world and its clock", r.world_known == 1 && r.world.position[1] == 1.5f);
    const uint64_t ahead = (r.time_ns - r.made_ns) * 3 / 125;
    CHECK("mach time", r.time_mach - r.made_mach + 2 >= ahead && r.time_mach - r.made_mach <= ahead + 2 &&
                           commpage::absolute_time() - r.made_mach < 24000000 * 5ull);
    CHECK("a host", m->flags == kIdtmConnected && m->session >= 1);

    CHECK("open gaze", vt::open(kIdtrGaze, &gaze) == 0 && g_common->asked == 7);
    CHECK("the same memory", vt::map(gaze, &other, &size) == 0 && other == address);
    next(2);  // 4
    CHECK("a wait is woken", vt::wait(gaze, 3, 1000, &n) == 0 && n == 4);
    CHECK("gaze now", idtm_take(m, 4, &r) && r.kinds == 7 && r.gaze.direction[2] == -1 && r.gaze.sample_mach == r.made_mach);

    // One kind goes off: its part is nowhere, the rest stays.
    vt::close(gaze);
    CHECK("asked less", g_common->asked == 3 && m->kinds == 3);
    for (uint64_t k = 1; k <= 8; ++k)
      CHECK("no gaze in any slot", all_zero(&idtm_slot(m, k)->record.gaze, sizeof(vt::Gaze)));
    CHECK("the hands are still there", idtm_take(m, 4, &r) && r.hands[0].joints[1].radius == 4);
    CHECK("a closed one is none", vt::wait(gaze, 0, 0, &n) == kBadArgument && vt::map(gaze, &other, &size) == kBadArgument);

    // A thread that waits is let go by the close, and joined.
    int32_t got = 0;
    std::thread waits([&] {
      uint64_t k = 0;
      got = vt::wait(hands, 4, 1000, &k);
    });
    usleep(50000);
    const uint64_t before = now_ns();
    vt::close(hands);
    waits.join();
    CHECK("closed under a wait", got == kAborted && now_ns() - before < 200000000);
    CHECK("nothing is asked for", g_common->asked == 0 && m->kinds == 0 && m->flags == 0);
    CHECK("all slots are clear", all_zero(reinterpret_cast<const uint8_t*>(m) + vt::kFirstSlot, vt::kMemoryBytes - vt::kFirstSlot));
    CHECK("the number stays", m->newest == 4 && !idtm_take(m, 4, &r));
    next(3);  // a record sent too late
    step(4);
    CHECK("a late one goes nowhere", m->newest == 4 && all_zero(idtm_slot(m, 5), vt::kSlotSize));

    // Again, in the same memory, and on it goes.
    CHECK("open again", vt::open(kIdtrHead, &hands) == 0 && vt::map(hands, &other, &size) == 0 && other == address);
    next(5);
    CHECK("the next number", vt::wait(hands, 4, 1000, &n) == 0 && n == 5 && idtm_take(m, 5, &r));
    CHECK("the head alone", r.kinds == 1 && r.head.position[0] == 9 && all_zero(r.hands, sizeof r.hands));
    // The host goes: the last word is that there is none.
    const uint32_t session = m->session;
    next(6);
    CHECK("the host's end", vt::wait(hands, 5, 1000, &n) == 0 && n == 6 && idtm_take(m, 6, &r));
    CHECK("lost", r.state == kIdtrStateLost && r.flags == kIdtrLast && all_zero(&r.head, sizeof r.head) && m->flags == 0);
    CHECK("nothing of before", !idtm_take(m, 5, &r));
    next(7);
    CHECK("another host", vt::wait(hands, 6, 1000, &n) == 0 && n == 7 && idtm_take(m, 7, &r) && m->session == session + 1);

    // A child of arkitd's has none of it.
    const pid_t child = fork();
    if (!child) {
      vt::reset_after_fork();
      unsigned char vec[16];
      const long page = sysconf(_SC_PAGESIZE);
      _exit(!vt::meets(address, 1) && mincore(reinterpret_cast<void*>(address & ~(page - 1)), page, vec) == -1 && errno == ENOMEM ? 0 : 1);
    }
    int status;
    waitpid(child, &status, 0);
    CHECK("a child has no memory of it", WIFEXITED(status) && WEXITSTATUS(status) == 0);
    next(8);
    step(9);
  });
  if (step(1)) {
    send(made(1));
    send(made(2));
    vt::Record bad = made(99);
    bad.hands[0].joints[3].pose.position[1] = NAN;
    send(bad);
    bad = made(99);
    bad.version = 2;
    send(bad);
    send(made(98), 8);  // another connection, while the first one sends
    send(made(3));
  }
  if (step(2)) usleep(30000), send(made(4));
  if (step(3)) {
    vt::asked();
    send(made(5));
    next(4);
  }
  if (step(5)) usleep(30000), send(made(9));
  if (step(6)) {
    vt::Record last = made(10);
    last.flags = kIdtrLast;
    send(last, 8);  // of one who never sent
    send(last);
    vt::gone(7);  // and then its connection's end, which is nothing new
  }
  if (step(7)) usleep(30000), send(made(1), 8);
  step(8);
  next(9);
  end(reader, "the reader");
  g_common->step = 0;
}

// A test plays a wearer: in the host's records and in ikernel's own, but nothing of it while arkitd does not ask for both,
// and the headset counts as worn if the test says so, whatever its host says.
static void played() {
  vision_input::NaturalInput in;
  in.direction[2] = -1;
  in.right.tracked = in.right.pinching = true;
  in.right.position[1] = 1;  // the room is 1.5 m up in the world
  const pid_t reader = start("/usr/libexec/xpcproxy", vt::kReader, [] {
    uint64_t gaze = 0, hands = 0, address = 0, size = 0, n = 0;
    vt::Record r;
    vt::open(kIdtrGaze, &gaze);
    vt::map(gaze, &address, &size);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(address);
    next(1);
    step(2);
    vt::open(kIdtrHands, &hands);
    next(3);
    step(4);
    auto wait_for = [&](auto what) {
      for (const uint64_t until = now_ns() + 1000000000; now_ns() < until;)
        if (vt::wait(hands, n, 100, &n) == 0 && idtm_take(m, n, &r) && what()) return true;
      return false;
    };
    CHECK("the host's record has them", wait_for([&] { return r.number == 5 && r.kinds == 7 && r.head.position[0] == 5 &&
                                                              r.hands[1].flags & kIdtrHandTracked && !r.hands[0].flags &&
                                                              r.gaze.flags == 15 && std::fabs(r.gaze.origin[1] + 1.5f) < 1e-5f; }));
    CHECK("not worn, says the host", (r.flags & kWorn) == kOff);
    next(5);
    step(6);
    CHECK("worn, says the test", wait_for([&] { return r.number == 6 && (r.flags & kWorn) == kWorn; }));
    next(7);
    step(8);
    const uint64_t from = now_ns(), first = m->newest;
    CHECK("a pinch without a host", wait_for([&] { return r.hands[1].flags & kIdtrPinching && r.flags & kIdtrWorn; }));
    while (now_ns() < from + 300000000) vt::wait(hands, n, 100, &n);
    const uint32_t number = r.number;
    CHECK("each with a number of its own", number > 6 && wait_for([&] { return r.number > number; }));
    CHECK("as many as a headset's", m->newest - first >= 20 && m->newest - first <= 40);
    CHECK("and then nobody", wait_for([&] { return r.kinds == kIdtrHead && !r.hands[1].flags && !r.gaze.flags; }));
    next(9);
    step(10);
  });
  step(1);
  next(2);
  step(3);
  vt::play(4, in);
  vt::Record r = made(5);
  r.flags = kOff;
  send(r);
  next(4);
  vision_input::NaturalInput over;
  over.ended = true;
  vt::play(5, over);  // another sender's end is not this one's
  if (step(5)) vt::play_worn(1), r.number = 6, send(r);
  next(6);
  if (step(7)) vt::gone(7);
  vt::serve();
  vt::play(4, in);
  next(8);
  step(9);
  vt::play_worn(-1);
  next(10);
  end(reader, "the reader");
  reap_tracking(reader);
  vt::asked();
  g_common->step = 0;
}

// A successor starts before the previous reader has been reaped.
static void replaced() {
  for (int i = 0; i < 12; ++i) {
    const pid_t first = start(nullptr, vt::kReader, [] {
      uint64_t c;
      CHECK("old reader", vt::open(kIdtrHead, &c) == 0);
    });
    int status = 0;
    waitpid(first, &status, 0);
    CHECK("old reader opened", WIFEXITED(status) && WEXITSTATUS(status) == 0 && ports() == 1);
    const pid_t second = start(nullptr, vt::kReader, [] {
      uint64_t c, a, size, newest;
      CHECK("successor", vt::open(kIdtrHead, &c) == 0 && vt::map(c, &a, &size) == 0);
      const uint64_t n = reinterpret_cast<const vt::Memory*>(a)->newest;
      next(1);
      CHECK("successor receives a record", vt::wait(c, n, 1000, &newest) == 0);
    });
    step(1);
    CHECK("displaced key released", ports() == 1);
    reap_tracking(first);
    CHECK("late reap keeps new reader", ports() == 1 && g_common->asked == kIdtrHead);
    send(made(1));
    end(second, "successor ran");
    CHECK("both keys released", ports() == 0);
    if (ports()) return;
    next(0);
  }
}

// arkitd is killed: nothing goes on, and the next one starts clean.
static void killed() {
  const pid_t reader = start("/usr/libexec/xpcproxy", vt::kReader, [] {
    uint64_t c = 0, a, s, n;
    vt::open(kIdtrHands | kIdtrGaze, &c);
    vt::map(c, &a, &s);
    vt::wait(c, reinterpret_cast<const vt::Memory*>(a)->newest, 1000, &n);
    next(1);
    pause();
  });
  for (int i = 0; i < 3000 && g_common->step < 1; ++i) {
    send(made(static_cast<uint32_t>(i)));
    usleep(1000);
  }
  CHECK("asked for", g_common->asked == 7);
  kill(reader, SIGKILL);
  waitpid(reader, nullptr, 0);
  reap_tracking(reader + 1);
  CHECK("another process's end is not it", g_common->asked == 7);
  reap_tracking(reader);
  CHECK("a killed reader asks for nothing", g_common->asked == 0);
  send(made(1));
  vt::asked();
  // The writer let go of the memory too.
  char line[512];
  bool mapped = false;
  FILE* f = fopen("/proc/self/maps", "r");
  while (f && fgets(line, sizeof line, f)) mapped |= strstr(line, "ikernel-tracking") != nullptr;
  if (f) fclose(f);
  CHECK("no memory of it is left here", !mapped);
  end(start(nullptr, vt::kReader, [] {
        uint64_t c = 0, a = 0, s = 0;
        CHECK("the next arkitd", vt::open(kIdtrHands, &c) == 0 && vt::map(c, &a, &s) == 0);
        const vt::Memory* m = reinterpret_cast<const vt::Memory*>(a);
        CHECK("clean, and the number goes on", m->newest > 7 &&
              all_zero(reinterpret_cast<const uint8_t*>(m) + vt::kFirstSlot, vt::kMemoryBytes - vt::kFirstSlot));
        // Its image becomes another: that one has nothing.
        vt::image(vt::kReader, "/bin/sh");
        CHECK("exec closes", g_common->asked == 0 && !vt::meets(a, 1));
      }), "the next one");
  g_common->step = 0;
}

// The head at this moment: only while it is asked for, and to the inertial sensor once its place is known.
static void the_head_now() {
  const pid_t reader = start(nullptr, vt::kReader, [] {
    uint64_t head = 0, now = 0, a = 0, s = 0, n = 0;
    vt::open(kIdtrHead, &head);
    vt::map(head, &a, &s);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(a);
    IdtrNow h;
    n = m->newest;
    next(1);  // a record, and a head now that nobody wants
    CHECK("a record", vt::wait(head, n, 1000, &n) == 0);
    step(2);
    CHECK("not asked for", !idtm_now(m, &h) && all_zero(&h.flags, sizeof h - 4) && g_common->samples == 0);
    CHECK("open now", vt::open(kIdtrNow, &now) == 0 && g_common->asked == (kIdtrNow | kIdtrHead));
    next(3);  // now, then: late, early, of another connection
    step(4);
    CHECK("the head now", idtm_now(m, &h) && h.head.position[0] == 1 && h.room == 5 && h.world_known && h.world.position[1] == 1.5f);
    const uint64_t mach = commpage::absolute_time();
    CHECK("its time", h.time_mach && h.time_mach < mach && mach - h.time_mach < 24000000 * 5ull);
    CHECK("no sample while the sensor's place is not known", g_common->samples == 0);
    float place[7] = {0, 0, 0, 0, 0, 0, 1};
    CHECK("its place", vt::sensor(now, place) == 0);
    place[1] = 2;
    CHECK("not on the head", vt::sensor(now, place) == kBadArgument);
    place[1] = 0, place[6] = NAN;
    CHECK("no turn", vt::sensor(now, place) == kBadArgument);
    next(5);
    step(6);
    CHECK("a sample", idtm_now(m, &h) && h.head.position[0] == 5 && g_common->samples == 1 && g_common->sample == 1);
    vt::Record r;
    next(7);
    CHECK("a record names no such kind", vt::wait(head, n, 1000, &n) == 0 && idtm_take(m, n, &r) && r.kinds == kIdtrHead);
    vt::close(now);
    CHECK("closed: it is nowhere", !idtm_now(m, &h) && all_zero(&h.flags, sizeof h - 4) && g_common->asked == kIdtrHead);
    CHECK("the record stays", idtm_take(m, n, &r));
    vt::open(kIdtrNow, &now);
    next(8);
    step(9);
    CHECK("the host's end takes it too", !idtm_now(m, &h) && all_zero(&h.flags, sizeof h - 4));
  });
  if (step(1)) send(made(1)), send_now(9, now_ns()), next(2);
  if (step(3)) {
    send_now(1, now_ns());
    send_now(2, now_ns() - 200000000);
    send_now(3, now_ns() + 25000000);
    send_now(4, now_ns(), 8);
    vt::sent_now(7, 0x3f, 5, now_ns(), std::vector<float>(13, NAN).data());
    next(4);
  }
  if (step(5)) send_now(5, now_ns()), next(6);
  if (step(7)) send(made(2));
  if (step(8)) send_now(6, now_ns()), vt::gone(7), next(9);
  end(reader, "the reader of the head now");
  g_common->step = 0;
}

// Without a host's word ikernel says it itself, and stops when nobody asks any more.
static void a_head_at_rest() {
  const pid_t reader = start(nullptr, vt::kReader, [] {
    uint64_t c = 0, a = 0, s = 0;
    vt::open(kIdtrNow, &c);
    vt::map(c, &a, &s);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(a);
    next(1);
    IdtrNow h;
    for (int i = 0; i < 2000 && !idtm_now(m, &h); ++i) usleep(1000);
    CHECK("ikernel's own word", idtm_now(m, &h) && h.room == (1u << 31 | 3) && std::fabs(h.velocity[1] - 1) < 0.01 &&
                                    std::fabs(h.angular_velocity[1] - 1) < 0.01 && std::fabs(h.velocity[0]) < 1e-6);
    // And that the tracking is good, a few times a second: nothing but the head, and not as a host.
    uint64_t n = 0;
    vt::Record r;
    const uint64_t from = now_ns();
    for (int i = 0; i < 4; ++i)
      CHECK("ikernel's own record", !vt::wait(c, n, 1000, &n) && idtm_take(m, n, &r) && r.kinds == kIdtrHead && r.flags == kWorn &&
                                        r.state == kIdtrStateNormal && r.world_known && r.head.position[1] != 0 &&
                                        (r.head_flags & 15) == 15 && all_zero(r.hands, sizeof r.hands) && !m->flags);
    CHECK("not at every head", now_ns() - from > 200000000 && now_ns() - from < 2000000000);
    next(2);
    step(3);
    int host = 0;
    for (int i = 0; i < 100; ++i, usleep(1000)) host += idtm_now(m, &h) && h.room == 5;
    CHECK("a host's word goes before it", host > 90);
    n = m->newest;
    CHECK("a host that sends records is alone with them", vt::wait(c, n, 300, &n) != 0);
    next(4);
    usleep(150000);
    CHECK("and without one it goes on", idtm_now(m, &h) && h.room != 5);
  });
  step(1);
  vt::serve();
  step(2);
  send(made(1));
  for (int i = 0; g_common->step < 4 && i < 5000; ++i) {
    send_now(1, now_ns());
    if (i == 10) next(3);
    usleep(1000);
  }
  end(reader, "the reader without a host");
  usleep(30000);
  CHECK("the world began", g_common->begun > 0);
  const int before = g_common->samples;
  usleep(50000);
  CHECK("nobody asks: nothing is said", g_common->samples == before);
  g_common->step = 0;
}

// Whether the headset is worn: as its host said it last, and "worn" where none that is there has said it.
static void worn() {
  const pid_t reader = start(nullptr, vt::kReader, [] {
    uint64_t c = 0, a = 0, s = 0, n = 0;
    vt::open(kIdtrGaze, &c);  // the gaze service alone: its head is enough for ikernel's own records
    vt::map(c, &a, &s);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(a);
    // The next record that is a host's, or ikernel's own, or a host's last.
    auto next_one = [&](bool host, vt::Record* r) {
      for (int i = 0; i < 100; ++i)
        if (!vt::wait(c, n, 1000, &n) && idtm_take(m, n, r) && !(r->flags & kIdtrLast) && !(r->room >> 31) == host) return true;
      return false;
    };
    vt::Record r;
    CHECK("no host: worn", next_one(false, &r) && r.flags == kWorn && r.kinds == kIdtrHead);
    int at = 0;
    for (const bool host : {true, true, true, true, false, false, false, true, false, true, false}) {
      static const uint32_t want[] = {kWorn, kWorn, kOff, kOff, kOff, kWorn, kOff, kOff, kOff, kWorn, kWorn};
      next(2 * at + 1);
      step(2 * at + 2);
      n = m->newest - (host ? 1 : 0);
      if (!host) usleep(120000), n = m->newest - 1;
      CHECK("worn or not", next_one(host, &r) && r.flags == want[at]);
      if (r.flags != want[at]) printf("  at %d: %u, not %u\n", at, r.flags, want[at]);
      ++at;
    }
    next(2 * at + 1);
  });
  auto say = [](uint32_t flags, int source = 7) {
    vt::Record r = made(5);
    r.flags = flags;
    send(r, source);
  };
  const std::function<void()> steps[] = {
      [&] { say(0); },             // a host that does not know: still
      [&] { say(kWorn); },
      [&] { say(kOff); },
      [&] { say(0); },             // it does not know at the moment: as it said last
      [&] { say(kIdtrLast); },     // its session stops, nobody has put it on
      [&] { say(kIdtrLast | kWorn); },  // and it hears it without a session
      [&] { say(kIdtrLast | kOff); },
      [&] { say(0); },             // the session begins, before the runtime says anything
      [&] { say(kIdtrLast | kOff); vt::gone(8); },  // another connection's end is not this one's
      [&] { vt::gone(7); say(0, 8); },              // this one's is: nobody has said it
      [&] { say(kIdtrLast | kOff, 8); vt::gone(8); },
  };
  int at = 0;
  for (const auto& act : steps) {
    step(2 * at + 1);
    act();
    next(2 * at + 2);
    ++at;
  }
  step(2 * at + 1);
  end(reader, "the reader of worn");
  g_common->step = 0;
}

// A reader never sees half a record.
static void torn() {
  const pid_t reader = start(nullptr, vt::kReader, [] {
    uint64_t c = 0, a = 0, s = 0, n = 0, seen = 0;
    vt::open(vt::kKinds, &c);
    vt::map(c, &a, &s);
    const vt::Memory* m = reinterpret_cast<const vt::Memory*>(a);
    n = m->newest;
    next(1);
    for (const uint64_t until = now_ns() + 300000000; now_ns() < until;) {
      vt::Record r;
      if (vt::wait(c, n, 100, &n) || !idtm_take(m, n, &r)) continue;
      ++seen;
      for (const vt::Hand& h : r.hands)
        for (const vt::Joint& j : h.joints)
          if (j.radius != r.head.position[0]) {
            CHECK("one record's joints", false);
            return;
          }
    }
    CHECK("many were read", seen > 100);
    next(2);
  });
  step(1);
  for (uint32_t i = 0; g_common->step < 2 && i < 20000000; ++i) send(made(i % 1000000));
  end(reader, "no record was torn");
  g_common->step = 0;
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  g_common = static_cast<Common*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  shm::init();
  rlimit was, now;
  fileport::raise_open_files(was, now);
  fileport::init();
  vt::init();
  uint64_t c = 0;
  snprintf(g_exe_path, sizeof g_exe_path, "%s", vt::kReader);
  CHECK("on another system there is none", !vt::reader() && vt::open(1, &c) == kNotPermitted);
  send(made(1));
  vt::gone(7);
  vt::asked();
  snprintf(g_exe_path, sizeof g_exe_path, "/sbin/launchd");
  g_vision = true;
  vt::init();
  who_may_open();
  kinds_and_memory();
  the_head_now();
  killed();
  CHECK("no key after kill or exec", ports() == 0);
  replaced();
  torn();
  a_head_at_rest();  // ikernel's own records go on after it
  worn();
  played();
  printf(failures ? "visiontrackingtest: %d failed\n" : "visiontrackingtest: ok\n", failures);
  return failures ? 1 : 0;
}
