#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""gpu-host's wait for several shared events (kEventWaitAny), run from its own source.

    python3 -m unittest tests.host.test_event_wait_any
"""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from tests.host.test_event_signal_lifetime import ROOT, SOURCE, function

PREAMBLE = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "gpu/host/display_events.hpp"
#include "kernel/gpu_link.h"
using namespace idroid;
using namespace std::chrono_literals;
constexpr int32_t kIOReturnSuccess = 0, kIOReturnBadArgument = -1, kIOReturnAborted = -2, kIOReturnTimeout = -3;
struct PeerWatcher { struct Watch { std::atomic<bool> fallback{false}, gone{false}; }; };
struct Host {
  std::mutex lock_;
  std::condition_variable events_changed_;
  std::map<uint64_t, EventPort> events_;
  std::atomic<bool> went{false};
  std::atomic<int> imports{0};
  bool peer_gone(int) { return went; }
  uint64_t display_event(uint64_t name) {
    std::lock_guard<std::mutex> hold(lock_);  // must not be held by the caller
    ++imports;
    events_[name].imported(5);
    return name;
  }
  void move(uint64_t name, uint64_t value) {
    std::lock_guard<std::mutex> hold(lock_);
    events_[name].value = value;
    events_changed_.notify_all();
  }
'''

TESTS = r'''
  int32_t ask(std::vector<gpulink::EventAsk> asks, uint64_t ms, std::vector<uint64_t>& now,
              const PeerWatcher::Watch* peer = nullptr) {
    gpulink::Request rq{};
    rq.scalars_in = 1;
    rq.in[0] = ms;
    rq.struct_in_size = static_cast<uint32_t>(asks.size() * sizeof asks[0]);
    std::vector<uint8_t> out;
    const int32_t r = display_wait_any(0, peer, reinterpret_cast<const uint8_t*>(asks.data()), rq, out);
    now.assign(out.size() / 8, 0);
    if (!out.empty()) memcpy(now.data(), out.data(), out.size());
    return r;
  }
};
using V = std::vector<uint64_t>;
double ms_of(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}
int main() {
  Host h;
  V now;
  h.move(1, 3); h.move(2, 8);
  assert(h.ask({{1, 3}, {2, 7}}, 1000, now) == kIOReturnSuccess && (now == V{3, 8}));
  auto t = std::chrono::steady_clock::now();
  assert(h.ask({{1, 3}, {9, 0}, {2, 8}}, 60, now) == kIOReturnTimeout && (now == V{3, 0, 8}));
  assert(ms_of(t) >= 59 && ms_of(t) < 500);
  assert(h.ask({}, 0, now) == kIOReturnTimeout && now.empty());

  // Any of them ends the wait, with every value.
  auto w = std::async(std::launch::async, [&] { return h.ask({{1, 3}, {2, 8}}, 3000, now); });
  std::this_thread::sleep_for(20ms);
  h.move(2, 9);
  assert(w.get() == kIOReturnSuccess && (now == V{3, 9}));

  // One that goes while it is waited for is 0 and ends nothing; the others still do.
  auto g = std::async(std::launch::async, [&] { return h.ask({{1, 3}, {2, 9}}, 3000, now); });
  std::this_thread::sleep_for(20ms);
  { std::lock_guard<std::mutex> hold(h.lock_); h.events_.erase(2); h.events_changed_.notify_all(); }
  std::this_thread::sleep_for(20ms);
  h.move(1, 4);
  assert(g.get() == kIOReturnSuccess && (now == V{4, 0}));

  // Exported and not the display's yet: imported first, once.
  h.events_[3].exported = true;
  assert(h.ask({{3, 0}}, 1000, now) == kIOReturnSuccess && (now == V{5}) && h.imports == 1);
  assert(h.ask({{3, 5}}, 0, now) == kIOReturnTimeout && h.imports == 1);

  // The peer goes: with the watch at once, without it within its check.
  PeerWatcher::Watch peer;
  auto p = std::async(std::launch::async, [&] { return h.ask({{1, 4}}, 5000, now, &peer); });
  std::this_thread::sleep_for(20ms);
  { std::lock_guard<std::mutex> hold(h.lock_); peer.gone = true; h.events_changed_.notify_all(); }
  assert(p.wait_for(150ms) == std::future_status::ready && p.get() == kIOReturnAborted);
  auto q = std::async(std::launch::async, [&] { return h.ask({{1, 4}}, 5000, now); });
  std::this_thread::sleep_for(20ms);
  h.went = true;
  assert(q.wait_for(600ms) == std::future_status::ready && q.get() == kIOReturnAborted);
  h.went = false;

  // Refused: a size that is no whole number of asks, too many of them, no time.
  gpulink::Request rq{};
  std::vector<uint8_t> out, big((gpulink::kEventAsksMax + 1) * sizeof(gpulink::EventAsk));
  rq.scalars_in = 1; rq.struct_in_size = 8;
  assert(h.display_wait_any(0, nullptr, big.data(), rq, out) == kIOReturnBadArgument);
  rq.struct_in_size = static_cast<uint32_t>(big.size());
  assert(h.display_wait_any(0, nullptr, big.data(), rq, out) == kIOReturnBadArgument);
  rq.scalars_in = 0; rq.struct_in_size = 16;
  assert(h.display_wait_any(0, nullptr, big.data(), rq, out) == kIOReturnBadArgument);
  static_assert(sizeof(gpulink::Request) + gpulink::kEventAsksMax * sizeof(gpulink::EventAsk) <= gpulink::kStructMax);
  puts("one wait for several events: ok");
}
'''


class EventWaitAny(unittest.TestCase):
    def test_wait(self):
        code = PREAMBLE + function(SOURCE, 'int32_t display_wait_any(') + TESTS
        with tempfile.TemporaryDirectory() as d:
            cpp, binary = Path(d) / 'wait.cpp', Path(d) / 'wait'
            cpp.write_text(code)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-O1', '-g', '-pthread',
                            '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT), str(cpp), '-o', str(binary)], check=True, timeout=90)
            run = subprocess.run([str(binary)], text=True, capture_output=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
