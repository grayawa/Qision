// SPDX-License-Identifier: GPL-3.0-or-later

#include "event_watch.h"

#include <algorithm>
#include <cerrno>
#include <deque>
#include <mutex>
#include <new>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "fileport.h"
#include "gpu.h"
#include "gpu_link.h"
#include "ipc.h"
#include "log.h"
#include "memobj.h"
#include "mig.h"
#include "signals.h"
#include "vm.h"

namespace idroid::eventwatch {
namespace {

using Value = std::atomic<uint64_t>;

// How long one wait at the host lasts, and how often the ports are looked at.
constexpr uint32_t kWaitMs = 1000;
// How often each event is asked for where the host is an older one, without kEventWaitAny.
constexpr int kPollMs = 4;
// Each value in a cache line of its own.
constexpr size_t kStride = 64;

struct Event {
  uint64_t name;
  uint32_t port;  // the name the process holds it by
  Value* value;
};

struct State {
  std::mutex lock;
  std::vector<Event> events;
  std::deque<Value*> free;  // the one let go longest ago first
  size_t pages = 0;
  bool running = false;  // the thread
  bool said_full = false;
};

// Made anew in place by reset(): a lock held by a thread that a fork or an exec left behind is
// never waited for.
alignas(State) uint8_t g_storage[sizeof(State)];
State* const g = new (g_storage) State;
// Bumped to end the thread that was started before.
std::atomic<uint32_t> g_turn{0};
std::atomic<int> g_threads{0};  // started and not at their end yet
// Written to when the thread has an event more to follow, or is to end.
std::atomic<int> g_kick{-1};

int64_t now_ms() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void raise(Value* v, uint64_t to) {
  uint64_t at = v->load(std::memory_order_relaxed);
  while (at < to && !v->compare_exchange_weak(at, to, std::memory_order_release, std::memory_order_relaxed)) {
  }
}

bool held(const Event& e) {
  uint64_t data = 0;
  return ipc::kobject_of(e.port, &data) == mig::Kobj::kIoConnect && data == (gpu::kEventPortTag | e.name);
}

void kick() {
  const uint64_t one = 1;
  const int fd = g_kick.load();
  if (fd >= 0) {
    while (write(fd, &one, sizeof one) < 0 && errno == EINTR) {}
  }
}

// Until `ms` have passed or the thread is kicked.
void rest(int ms) {
  pollfd p{g_kick.load(), POLLIN, 0};
  poll(&p, 1, ms);
}

void* watch_main(void* arg) {
  const uint32_t turn = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
  std::vector<gpulink::EventAsk> asks;
  std::vector<Value*> values;
  std::vector<uint64_t> now;
  std::vector<Event> look;
  int64_t looked = now_ms();
  bool older_host = false;
  while (g_turn.load() == turn) {
    uint64_t kicks;
    (void)!read(g_kick.load(), &kicks, sizeof kicks);  // before the events are taken: none is missed
    if (g_turn.load() != turn) break;  // the read may have taken stop's kick
    const bool due = now_ms() - looked >= kWaitMs;
    asks.clear();
    values.clear();
    {
      std::lock_guard<std::mutex> hold(g->lock);
      if (due) {
        looked = now_ms();
        std::erase_if(g->events, [](const Event& e) {
          if (held(e)) return false;
          g->free.push_back(e.value);
          return true;
        });
      }
      if (g->events.empty()) {
        g->running = false;
        break;
      }
      for (const Event& e : g->events) {
        if (asks.size() == gpulink::kEventAsksMax) {
          if (!g->said_full) logf("ikernel: %zu shared events are open: those past %zu are not followed", g->events.size(), asks.size());
          g->said_full = true;
          break;
        }
        asks.push_back({e.name, e.value->load(std::memory_order_acquire)});
        values.push_back(e.value);
      }
    }
    // Only this thread gives a value's place back, so those taken stay theirs from here on.
    now.assign(asks.size(), 0);
    if (!older_host) {
      const gpu::Waited r = gpu::event_wait_any(asks, kWaitMs, now, g_kick.load());
      if (r == gpu::Waited::kUnsupported) {
        logf("ikernel: the GPU's host is an older one: shared events are asked for every %d ms", kPollMs);
        older_host = true;
        continue;
      }
      if (r == gpu::Waited::kNoHost) rest(kWaitMs);
    } else {
      for (size_t i = 0; i < asks.size() && g_turn.load() == turn; ++i)
        gpu::event_wait_for(asks[i].name, 0, 0, &now[i], g_kick.load());
    }
    if (g_turn.load() != turn) break;
    for (size_t i = 0; i < values.size(); ++i) raise(values[i], now[i]);
    if (older_host) rest(kPollMs);
  }
  g_threads.fetch_sub(1);
  return nullptr;
}

// With the lock.
bool more_places() {
  const uint64_t at = vm::allocate(vm::kPage, vm::kHeapRangeLo, vm::kPage, /*heap=*/true);
  if (!at) return false;
  if (mmap(reinterpret_cast<void*>(at), vm::kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
           -1, 0) == MAP_FAILED) {
    vm::release(at, vm::kPage);
    return false;
  }
  memobj::bump_maps_gen();
  for (uint64_t o = 0; o < vm::kPage; o += kStride) g->free.push_back(reinterpret_cast<Value*>(at + o));
  ++g->pages;
  return true;
}

// With the lock.
void follow() {
  if (g->running) {
    kick();
    return;
  }
  if (g_kick.load() < 0) {
    // Among ikernel's own descriptors, where the guest's closing of all it knows does not reach.
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) return;  // no way to interrupt a wait
    const int high = fcntl(fd, F_DUPFD_CLOEXEC, fileport::kPrivate);
    if (high >= 0) {
      close(fd);
      fd = high;
    }
    g_kick.store(fd);
  }
  g_threads.fetch_add(1);
  pthread_t t;
  if (create_host_thread(&t, nullptr, watch_main, reinterpret_cast<void*>(uintptr_t{g_turn.load()})) == 0) {
    pthread_detach(t);
    g->running = true;
  } else {
    g_threads.fetch_sub(1);
  }
}

}  // namespace

Value* open(uint32_t port, uint64_t name) {
  std::lock_guard<std::mutex> hold(g->lock);
  auto it = std::find_if(g->events.begin(), g->events.end(), [&](const Event& e) { return e.name == name; });
  if (it == g->events.end()) {
    if (g->free.empty() && !more_places()) return nullptr;
    Value* v = g->free.front();
    g->free.pop_front();
    v->store(0, std::memory_order_release);
    it = g->events.insert(g->events.end(), {name, port, v});
  }
  it->port = port;
  Value* v = it->value;
  follow();
  return v;
}

void seen(uint64_t name, uint64_t value) {
  std::lock_guard<std::mutex> hold(g->lock);
  for (const Event& e : g->events)
    if (e.name == name) raise(e.value, value);
}

void stop() {
  g_turn.fetch_add(1);
  kick();
  // Guest siblings are gone. A delayed watcher must finish its last access
  // before reset reuses the count and the new image reuses its pages.
  while (g_threads.load() > 0) usleep(1000);
}

void reset() {
  g_turn.fetch_add(1);
  g_threads.store(0);
  // A fork's child has its parent's: one of its own, or each would take the other's kicks.
  if (const int fd = g_kick.exchange(-1); fd >= fileport::kPrivate) close(fd);
  new (g_storage) State;
}

size_t followed() {
  std::lock_guard<std::mutex> hold(g->lock);
  return g->events.size();
}

size_t pages() {
  std::lock_guard<std::mutex> hold(g->lock);
  return g->pages;
}

}  // namespace idroid::eventwatch
