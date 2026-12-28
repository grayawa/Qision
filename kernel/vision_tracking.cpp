// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: PICO's tracking for arkitd (vision_tracking.h).
#include "vision_tracking.h"

#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <mutex>
#include <new>

#include "commpage.h"
#include "fileport.h"
#include "hostlink.h"
#include "identity.h"
#include "ipc.h"
#include "log.h"
#include "memobj.h"
#include "proc.h"
#include "shm.h"
#include "signals.h"
#include "vision_gaze_age.h"
#include "vision_head.h"
#include "vision_made_up.h"
#include "vision_motion.h"
#include "vm.h"

namespace idroid {
extern char g_exe_path[1024];
}

namespace idroid::vision_tracking {

namespace {

constexpr uint64_t kSoon = 2000000, kLate = 100000000;  // how far from now the head now may be
constexpr uint64_t kSilent = 50000000;  // without a host's head now for so long, ikernel says it
constexpr unsigned kRecordEach = 20;    // of its heads so many to a record: ten a second
constexpr unsigned kPlayedEach = 2;     // and with a wearer that a test plays, about as many as a headset's
constexpr uint64_t kPlayed = 500000000; // how long that one stays without a word
constexpr int32_t kNotPermitted = static_cast<int32_t>(0xe00002e2), kNoMemory = static_cast<int32_t>(0xe00002bd),
                  kBadArgument = static_cast<int32_t>(0xe00002c2),
                  kTimeout = static_cast<int32_t>(0xe00002d6), kAborted = static_cast<int32_t>(0xe00002eb);

// What all processes see. No value of a record's is here.
struct Shared {
  shm::Lock lock;                 // the memory's writers: a record, a kind that goes off
  int32_t reader;                 // the guest pid whose memory it is, 0: nobody's
  uint64_t memory;                // its file port
  uint32_t open;                  // the kinds the reader has the service open for
  uint32_t kinds;                 // and those that the host was told of (follow())
  uint32_t session;
  uint64_t newest;
  std::atomic<uint32_t> beat;     // a futex: a new record, or a connection closed
  std::atomic<uint32_t> asks;     // a futex: other kinds are asked for
  IdtrPose sensor;                // where the inertial sensor is on the head; no turn at all: not told
};
Shared* g_shared = nullptr;

uint64_t now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
}

Memory* map_memory(int fd) {
  void* at = mmap(nullptr, kMemoryBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (at == MAP_FAILED) return nullptr;
  madvise(at, kMemoryBytes, MADV_DONTFORK);
  return static_cast<Memory*>(at);
}

void beat() {
  g_shared->beat.fetch_add(1, std::memory_order_release);
  shm::futex_wake_all(&g_shared->beat);
}

struct Change {
  uint32_t before, now;
};

// g_shared->lock held, `m` the reader's memory in this process. What is asked for follows what is open. The host is
// told under the lock: two processes do this, and the last word has to be the right one.
Change follow(Memory* m) {
  const Change c{g_shared->kinds, g_shared->open};
  if (c.now == c.before) return c;
  if (c.before & ~c.now) clear(m, c.now);
  m->kinds = c.now;
  set_newest(m, g_shared->newest);
  if (!c.now) m->flags = 0;
  g_shared->kinds = c.now;
  g_shared->asks.fetch_add(1, std::memory_order_release);
  shm::futex_wake_all(&g_shared->asks);
  hostlink::tracking(c.now);
  return c;
}

void tell(const Change& c) {
  if (c.now != c.before) logf("ikernel: vision: arkitd asks for tracking %#x (it was %#x)", c.now, c.before);
}

// ---- the reader's process ----

constexpr unsigned kClients = 16;
struct Reader {
  std::mutex lock;
  std::atomic<uint64_t> clients[kClients];  // serial << 8 | kinds; 0: free
  uint64_t serial = 0;
  Memory* memory = nullptr;  // ikernel's own view, to clear it by
  uint64_t port = 0;
};
Reader g_reader;

// The name of a client is serial << 8 | slot.
std::atomic<uint64_t>* client_of(uint64_t name) {
  const unsigned slot = name & 0xff;
  if (slot >= kClients) return nullptr;
  const uint64_t held = g_reader.clients[slot].load(std::memory_order_acquire);
  return held && held >> 8 == name >> 8 ? &g_reader.clients[slot] : nullptr;
}

uint32_t kinds_open() {
  uint32_t kinds = 0;
  for (const auto& c : g_reader.clients) kinds |= c.load(std::memory_order_relaxed) & 0xff;
  return kinds;
}

// Made once in a process, and kept: what it held is cleared, not taken away under a thread that reads.
bool make_memory() {
  if (g_reader.memory) return true;
  const int fd = static_cast<int>(syscall(SYS_memfd_create, "ikernel-tracking", 1 /*MFD_CLOEXEC*/));
  if (fd < 0) return false;
  Memory* m = ftruncate(fd, kMemoryBytes) == 0 ? map_memory(fd) : nullptr;
  const uint64_t port = m ? fileport::keep(fd) : 0;
  const uint64_t at = g_mapped.load(std::memory_order_relaxed);
  if (port && !at) {
    // Where the guest sees it: read only, and not in a child of its.
    uint64_t address = 0;
    if (vm::map_anon(&address, kMemoryBytes, 0, 1 /*ANYWHERE*/, PROT_READ) == 0) {
      void* const seen = mmap(reinterpret_cast<void*>(address), kMemoryBytes, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
      if (seen != MAP_FAILED) {
        madvise(seen, kMemoryBytes, MADV_DONTFORK);
        memobj::bump_maps_gen(address, address + kMemoryBytes);
        g_mapped.store(address, std::memory_order_release);
      } else {
        vm::deallocate(address, kMemoryBytes);
      }
    }
  }
  ::close(fd);
  if (!g_mapped.load(std::memory_order_relaxed)) {
    if (port) fileport::port_gone(port);
    if (m) munmap(m, kMemoryBytes);
    return false;
  }
  begin(m);
  g_reader.memory = m;
  g_reader.port = port;
  return true;
}

// g_reader.lock held.
void ask() {
  Change c{};
  {
    shm::Hold hold(g_shared->lock);
    if (g_shared->reader != proc::self_pid()) return;
    g_shared->open = with_head(kinds_open());
    c = follow(g_reader.memory);
  }
  tell(c);
}

// ---- the process that serves the panel link ----

struct Writer {
  std::mutex lock;
  Memory* memory = nullptr;
  uint64_t port = 0;         // whose memory that is
  int source = -1;           // the connection that sends
  uint64_t count = 0, refused = 0, since = 0;  // for the log: how many, never what
  uint64_t now = 0, heard = 0;   // the host's heads now: how many since, when the last one came
  int worn = -1, worn_source = -1;  // what a host said last, and which: 1 worn, 0 taken off, -1 nobody has said
  int played_worn = -1;             // what a test says instead
  uint32_t number = 0;              // the last record's; one that has it again is no news to the hands (guest/arkit)
  vision_made_up::Wearer played;
  vision_motion::Sensor sensor;
};
Writer g_writer;

// Both locks held. The reader's memory, or none.
Memory* memory_now() {
  if (g_writer.port != g_shared->memory) {
    if (g_writer.memory) munmap(g_writer.memory, kMemoryBytes);
    g_writer.memory = nullptr;
    g_writer.port = 0;
    if (g_shared->memory) {
      const int fd = fileport::copy(g_shared->memory);
      if (fd >= 0) {
        g_writer.memory = map_memory(fd);
        ::close(fd);
      }
      if (g_writer.memory) g_writer.port = g_shared->memory;
    }
  }
  return g_writer.memory;
}

// Both locks held. The same while something is asked for.
Memory* writable() {
  Memory* const m = memory_now();
  return g_shared->kinds ? m : nullptr;
}

void tell_count() {
  if (!g_writer.count) return;
  const double seconds = static_cast<double>(now_ns() - g_writer.since) / 1e9;
  auto rate = [&](uint64_t n) { return seconds > 0 ? static_cast<double>(n) / seconds : 0; };
  logf("ikernel: vision: tracking: %llu records, %.1f a second, %llu refused; the head now %.1f a second",
       (unsigned long long)g_writer.count, rate(g_writer.count), (unsigned long long)g_writer.refused, rate(g_writer.now));
  g_writer.count = g_writer.refused = g_writer.now = 0;
}

// The host's nanoseconds as visionOS's ticks. 0 stays 0.
struct Ticks {
  uint64_t ns = now_ns(), mach = commpage::absolute_time();
  uint64_t operator()(uint64_t t) const {
    if (!t) return 0;
    const uint64_t apart = (t > ns ? t - ns : ns - t) * commpage::kTimebaseDenom / commpage::kTimebaseNumer;
    return t > ns ? mach + apart : mach > apart ? mach - apart : 0;
  }
};

// Where the host's room lies in visionOS's world.
IdtrPose world_now() {
  const vision_pose::Pose room = vision_head::room();
  IdtrPose p;
  for (int i = 0; i < 3; ++i) p.position[i] = static_cast<float>(room.position[i]);
  for (int i = 0; i < 4; ++i) p.orientation[i] = static_cast<float>(room.orientation[i]);
  return p;
}

// g_writer.lock held. Whether the headset is worn, as a host said it, also with its last record. It stands until the
// host says otherwise or its connection ends: a session that pauses is not somebody who puts the headset on.
void hear_worn(int source, uint32_t flags) {
  if (!(flags & kIdtrWornKnown)) return;
  const int worn = flags & kIdtrWorn ? 1 : 0;
  g_writer.worn_source = source;
  if (worn == g_writer.worn) return;
  g_writer.worn = worn;
  logf("ikernel: vision: the headset is %s", worn ? "worn" : "taken off");
}

// Every record says it. Where nobody has said it (the window on PICO's desktop, a runtime that does not tell) it counts as
// worn: visionOS would stay dark for good, and somebody opened it.
uint32_t worn_flags() {
  const int worn = g_writer.played_worn >= 0 ? g_writer.played_worn : g_writer.worn;
  return kIdtrWornKnown | (worn ? static_cast<uint32_t>(kIdtrWorn) : 0);
}

// Both locks held.
void publish(Memory* m, Record* r) {
  const Ticks ticks;
  g_writer.number = r->number;
  g_writer.played.dress(r, ticks.ns, vision_head::room());
  r->time_mach = ticks(r->time_ns);
  r->made_mach = ticks(r->made_ns);
  r->gaze.sample_mach = ticks(r->gaze.sample_ns);
  r->world = world_now();
  r->world_known = 1;
  keep_only(r, g_shared->kinds);
  m->session = g_shared->session;
  put(m, ++g_shared->newest, *r);
}

// Both the host's word and ours, g_writer.lock held. False: nobody asks for it.
bool put_head(IdtrNow now, const Ticks& ticks) {
  now.time_mach = ticks(now.time_ns);
  IdtrPose sensor;
  {
    shm::Hold shared(g_shared->lock);
    Memory* const m = writable();
    if (!m || !(g_shared->kinds & kIdtrNow)) return false;
    vision_head::begin(now.time_ns);
    now.world = world_now();
    now.world_known = 1;
    put_now(m, now);
    sensor = g_shared->sensor;
  }
  float gyro[3], accel[3];
  if (g_writer.sensor.measure(now, sensor, gyro, accel)) vision_imu::sent(now.time_mach, gyro, accel);
  return true;
}

// The same head as a record, for who wants to hear that the tracking is good, or whether the headset is worn: SurfBoard
// shows no Home View before it has heard that, and without a wearer no host's session begins. Not while a host sends
// records: its state counts.
void put_record(const IdtrNow& now) {
  shm::Hold shared(g_shared->lock);
  Memory* const m = writable();
  if (!m || g_writer.source >= 0 || !(g_shared->kinds & kIdtrHead)) return;
  Record r{};
  r.magic = kIdtrMagic;
  r.version = kVersion;
  r.size = sizeof r;
  r.kinds = kIdtrHead;
  r.number = g_writer.number + 1;
  r.state = kIdtrStateNormal;
  r.time_ns = r.made_ns = now.time_ns;
  r.room = now.room;
  r.flags = worn_flags();
  r.head_flags = now.flags | kIdtrPositionTracked | kIdtrOrientationTracked;
  r.head = now.head;
  memcpy(r.velocity, now.velocity, sizeof r.velocity);
  memcpy(r.angular_velocity, now.angular_velocity, sizeof r.angular_velocity);
  publish(m, &r);
  beat();
}

// The head when no host says where it is now: as visionOS has it, at rest or where the last 'IXHP' leads. A headset
// has a head at all times, and Apple's predictor says nothing without one.
void* fill(void*) {
  for (unsigned round = 0;; ++round, usleep(5000)) {
    const uint32_t asks = g_shared->asks.load(std::memory_order_acquire);
    bool wanted;
    {
      shm::Hold shared(g_shared->lock);
      wanted = g_shared->kinds & (kIdtrNow | kIdtrHead);
    }
    if (!wanted) shm::wait(&g_shared->asks, asks, 1000000000);
    const Ticks ticks;
    std::lock_guard<std::mutex> hold(g_writer.lock);
    if (ticks.ns < g_writer.heard + kSilent) continue;
    IdtrNow now{};
    uint32_t number = 0;
    constexpr uint64_t kStep = 2000000;
    const vision_pose::Pose before = vision_head::in_room(ticks.ns - kStep, &number), at = vision_head::in_room(ticks.ns, &number),
                            after = vision_head::in_room(ticks.ns + kStep, &number);
    now.flags = kIdtrPositionValid | kIdtrOrientationValid | kIdtrVelocityValid | kIdtrAngularVelocityValid;
    now.time_ns = ticks.ns;
    now.room = 1u << 31 | number;  // a host's own numbers are others
    const double (&q)[4] = before.orientation, (&r)[4] = after.orientation, back[4] = {-q[0], -q[1], -q[2], q[3]};
    double step[4];
    vision_pose::multiply(r, back, step);
    for (int i = 0; i < 3; ++i) {
      now.head.position[i] = static_cast<float>(at.position[i]);
      now.velocity[i] = static_cast<float>((after.position[i] - before.position[i]) / (2e-9 * kStep));
      now.angular_velocity[i] = static_cast<float>((step[3] < 0 ? -2 : 2) * step[i] / (2e-9 * kStep));
    }
    for (int i = 0; i < 4; ++i) now.head.orientation[i] = static_cast<float>(at.orientation[i]);
    put_head(now, ticks);
    if (round % (g_writer.played.there(ticks.ns) ? kPlayedEach : kRecordEach) == 0) put_record(now);
  }
}

}  // namespace

void init() {
  if (!identity::vision()) return;
  g_shared = shm::make<Shared>();
  ipc::g_on_task_gone = task_gone;
}

namespace {
// Its own images up to now, and those of the processes it comes from, are launchd's: the first program of all
// is ikernel's to choose, then only launchd and its xpcproxy may start the next.
bool g_from_launchd = true;
}  // namespace

void image(const char* before, const char* next) {
  g_from_launchd = g_from_launchd && (!strcmp(before, next) || !strcmp(before, "/sbin/launchd") ||
                                      !strcmp(before, "/usr/libexec/xpcproxy"));
  if (!g_shared || !g_reader.memory) return;
  // An image that had the service open: the next one begins without.
  std::lock_guard<std::mutex> hold(g_reader.lock);
  for (auto& c : g_reader.clients) c.store(0, std::memory_order_release);
  ask();
  {
    shm::Hold shared(g_shared->lock);
    if (g_shared->memory == g_reader.port) {
      g_shared->reader = 0;
      g_shared->memory = 0;
    } else {
      g_reader.port = 0;  // the successor already took it for release
    }
  }
  if (g_reader.port) fileport::port_gone(g_reader.port);
  munmap(g_reader.memory, kMemoryBytes);
  g_reader.memory = nullptr;
  g_reader.port = 0;
  g_mapped.store(0, std::memory_order_release);
}

bool reader() { return g_shared && g_from_launchd && !strcmp(g_exe_path, kReader); }

int32_t open(uint32_t kinds, uint64_t* client) {
  if (!reader()) return kNotPermitted;
  if (!kinds || kinds & ~kKinds) return kBadArgument;
  std::lock_guard<std::mutex> hold(g_reader.lock);
  unsigned slot = 0;
  while (slot < kClients && g_reader.clients[slot].load(std::memory_order_relaxed)) ++slot;
  const bool first = !g_reader.memory;
  if (slot == kClients || !make_memory()) return kNoMemory;
  uint64_t displaced = 0;
  {
    shm::Hold shared(g_shared->lock);
    const int32_t self = proc::self_pid();
    if (g_shared->reader != self) {
      // There is one arkitd. If the last one has not been buried yet, this one is it.
      if (!first) return kNotPermitted;  // a displaced reader no longer owns a key
      displaced = g_shared->memory;
      g_shared->reader = self;
      g_shared->memory = g_reader.port;
      g_shared->open = g_shared->kinds = 0;
    }
  }
  if (displaced) fileport::port_gone(displaced);
  const uint64_t serial = ++g_reader.serial;
  g_reader.clients[slot].store(serial << 8 | kinds, std::memory_order_release);
  *client = serial << 8 | slot;
  ask();
  return 0;
}

void close(uint64_t client) {
  std::lock_guard<std::mutex> hold(g_reader.lock);
  auto* c = client_of(client);
  if (!c) return;
  c->store(0, std::memory_order_release);
  ask();
  beat();  // whoever waits on it
}

int32_t map(uint64_t client, uint64_t* address, uint64_t* size) {
  if (!reader()) return kNotPermitted;
  if (!client_of(client)) return kBadArgument;
  *address = g_mapped.load(std::memory_order_acquire);
  *size = kMemoryBytes;
  return 0;
}

int32_t sensor(uint64_t client, const float* pose) {
  if (!reader()) return kNotPermitted;
  if (!client_of(client)) return kBadArgument;
  IdtrPose p;
  memcpy(&p, pose, sizeof p);
  vision_motion::Q turn;
  for (int i = 0; i < 3; ++i)
    if (!(std::fabs(p.position[i]) < 1)) return kBadArgument;  // on the head
  if (!vision_motion::turn_of(p.orientation, &turn)) return kBadArgument;
  shm::Hold shared(g_shared->lock);
  g_shared->sensor = p;
  return 0;
}

int32_t wait(uint64_t client, uint64_t have, uint64_t timeout_ms, uint64_t* newest) {
  if (!reader()) return kNotPermitted;
  if (!client_of(client)) return kBadArgument;
  if (timeout_ms > 1000) timeout_ms = 1000;
  const uint64_t until = now_ns() + timeout_ms * 1000000;
  for (;;) {
    const uint32_t seen = g_shared->beat.load(std::memory_order_acquire);
    if (!client_of(client)) return kAborted;
    *newest = vision_tracking::newest(g_reader.memory);
    if (*newest > have) return 0;
    const uint64_t now = now_ns();
    if (now >= until) return kTimeout;
    shm::wait(&g_shared->beat, seen, static_cast<int64_t>(until - now));
  }
}

// --log frames, g_writer.lock held: once a second, how old the newest gaze in arkitd's memory was (vision_gaze_age.h).
// `r` is as it was put there, so with a gaze only while arkitd asks for one. Times and counts, never the gaze.
static void note_gaze(const Record& r) {
  if (!log_on(Log::kFrames) || !(r.kinds & kIdtrGaze) || !r.gaze.flags) return;
  static vision_gaze_age::GazeAge age;
  const uint64_t now = now_ns();
  age.arrived(now, r.made_ns, vision_gaze_age::name_of(r.gaze.origin, 3) * 31 + vision_gaze_age::name_of(r.gaze.direction, 3));
  if (!age.due(now)) return;
  const vision_gaze_age::GazeAge::Told t = age.take(now);
  logf("gaze age: %u records with a gaze in %.2f s, %u of them with another gaze than the one before, %u breaks; %.1f ms from the app's "
       "making to arkitd's memory (longest %.1f ms); the newest gaze there was %.1f ms old over that time, %.1f ms at most",
       t.records, t.seconds, t.fresh, t.breaks, t.link_ms, t.link_most_ms, t.age_ms, t.age_most_ms);
}

// g_writer.lock held. No more records from this one, though its connection may go on.
static void ended(int source) {
  if (g_writer.source != source) return;
  g_writer.source = -1;
  g_writer.heard = 0;
  tell_count();
  shm::Hold shared(g_shared->lock);
  if (Memory* const m = writable()) {
    // The last word is that there is none: nobody goes on with a hand that was.
    m->flags = 0;
    clear(m, 0);
    m->kinds = g_shared->kinds;
    Record r{};
    r.magic = kIdtrMagic;
    r.version = kVersion;
    r.size = sizeof r;
    r.kinds = kIdtrHead;
    r.number = g_writer.number + 1;
    r.flags = kIdtrLast;
    r.state = kIdtrStateLost;
    r.time_ns = r.made_ns = now_ns();
    publish(m, &r);
    beat();
  }
}

void sent(int source, const uint8_t* record) {
  if (!g_shared) return;
  Record r;
  memcpy(&r, record, sizeof r);
  std::lock_guard<std::mutex> hold(g_writer.lock);
  if (r.flags & kIdtrLast) {
    // One that sends no records says this way that the headset was taken off meanwhile.
    if (acceptable(r) && (g_writer.source < 0 || g_writer.source == source)) hear_worn(source, r.flags);
    return ended(source);
  }
  shm::Hold shared(g_shared->lock);
  Memory* const m = writable();
  if (!m) return;  // on its way when the last connection was closed
  if (g_writer.source < 0) {
    g_writer.source = source;
    g_writer.since = now_ns();
    ++g_shared->session;
  }
  if (g_writer.source != source) return;  // one host at a time
  if (!acceptable(r)) {
    ++g_writer.refused;
    return;
  }
  m->flags = kIdtmConnected;
  hear_worn(source, r.flags);
  r.flags = worn_flags();
  publish(m, &r);
  note_gaze(r);
  ++g_writer.count;
  beat();
}

void sent_now(int source, uint32_t flags, uint32_t room, uint64_t time_ns, const float* floats) {
  if (!g_shared) return;
  for (int i = 0; i < 13; ++i)
    if (!std::isfinite(floats[i])) return;
  std::lock_guard<std::mutex> hold(g_writer.lock);
  const Ticks ticks;
  if (g_writer.source != source || !flags) return;
  if (!time_ns || time_ns > ticks.ns + kSoon || time_ns + kLate < ticks.ns) return;  // it is not now
  IdtrNow now{};
  now.flags = flags;
  now.time_ns = time_ns;
  now.room = room;
  memcpy(&now.head, floats, 13 * sizeof(float));
  if (!put_head(now, ticks)) return;
  g_writer.heard = ticks.ns;
  ++g_writer.now;
}

void play(int source, const vision_input::NaturalInput& in) {
  if (!g_shared) return;
  std::lock_guard<std::mutex> hold(g_writer.lock);
  g_writer.played.say(source, in, now_ns(), kPlayed);
}

void play_worn(int worn) {
  if (!g_shared) return;
  std::lock_guard<std::mutex> hold(g_writer.lock);
  if (g_writer.played_worn == worn) return;
  g_writer.played_worn = worn;
  logf("ikernel: vision: %s", worn < 0 ? "whether the headset is worn is its own to say again"
                              : worn ? "a test says that the headset is worn" : "a test says that the headset is taken off");
}

void gone(int source) {
  if (!g_shared) return;
  std::lock_guard<std::mutex> hold(g_writer.lock);
  if (g_writer.worn_source == source) g_writer.worn = g_writer.worn_source = -1;
  g_writer.played.gone(source);
  ended(source);
}

void serve() {
  static std::atomic<int32_t> served{0};  // the process that has the thread: a fork has none
  const int32_t self = static_cast<int32_t>(getpid());
  if (!g_shared || served.exchange(self) == self) return;
  pthread_t t;
  if (!create_host_thread(&t, nullptr, fill, nullptr)) pthread_detach(t);
}

void asked() {
  if (!g_shared) return;
  std::lock_guard<std::mutex> hold(g_writer.lock);
  shm::Hold shared(g_shared->lock);
  if (g_shared->kinds) return;
  tell_count();
  g_writer.source = -1;  // what comes next is a session of its own
  if (g_writer.memory) munmap(g_writer.memory, kMemoryBytes);
  g_writer.memory = nullptr;
  g_writer.port = 0;
}

void task_gone(int32_t pid) {
  if (!g_shared) return;
  {
    shm::Hold shared(g_shared->lock);
    if (g_shared->reader != pid) return;
    // The writer releases its mapping in asked(). The queued descriptor outlives its sender.
    if (g_shared->memory) ipc::defer_fileport(g_shared->memory);
    g_shared->reader = 0;
    g_shared->memory = 0;
    g_shared->open = g_shared->kinds = 0;
    hostlink::tracking(0);
  }
}

void reset_after_fork() {
  // The mappings are not here (MADV_DONTFORK), so nothing is to be unmapped.
  new (&g_reader) Reader();
  new (&g_writer) Writer();
  g_mapped.store(0, std::memory_order_relaxed);
}

}  // namespace idroid::vision_tracking
