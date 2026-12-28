# SPDX-License-Identifier: GPL-3.0-or-later
"""A command buffer's GPU end on the guest's clock (gpu/bundle/gpu_end_clock.h) and gpu-host's side of it
(gpu/host/completion_clock.hpp): the end is placed by the host's clock and the CPU's counter read at one
moment, never before the truth, and as before where that cannot be known."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]
CODE = r'''
#include "gpu/bundle/gpu_end_clock.h"
#include "gpu/host/completion_clock.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#define check(ok) do { if (!(ok)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #ok); std::abort(); } } while (0)
using pision::gpu_end_ago;
using pision::HostClock;

bool near(double a, double b, double by) { return std::fabs(a - b) <= by; }

int main() {
  // A counter of 1000 ticks a second, the pair read at second 1 of the host's clock and tick 1000.
  const HostClock pair{1000000000, 1000, 1000};
  // An end 3 ms before the pair's reading, asked 5 ms after it: 8 ms ago, less 500 ppm of the 3 ms and the reads.
  check(near(gpu_end_ago(pair, 997000000, 1005), 0.008 - 0.003 * 500e-6 - 2e-6, 1e-12));
  // An end 2 ms after the pair's reading, asked 5 ms after it: 3 ms ago, less 500 ppm of the 2 ms.
  check(near(gpu_end_ago(pair, 1002000000, 1005), 0.003 - 0.002 * 500e-6 - 2e-6, 1e-12));
  // An end the pair puts after now: none ago, which the bundle answers as before.
  check(gpu_end_ago(pair, 1009000000, 1005) == 0);
  // Not known: no pair, no end, no counter rate, a counter behind the pair's, an end far from the pair.
  check(gpu_end_ago(HostClock{}, 997000000, 1005) < 0);
  check(gpu_end_ago(pair, 0, 1005) < 0);
  check(gpu_end_ago(HostClock{1000000000, 1000, 0}, 997000000, 1005) < 0);
  check(gpu_end_ago(pair, 997000000, 999) < 0);
  check(gpu_end_ago(pair, 1000000000 - pision::kNearNs - 1, 1005) < 0);
  check(gpu_end_ago(pair, 1000000000 + pision::kNearNs + 1, 2000) < 0);
  check(gpu_end_ago(pair, 1000000000 - pision::kNearNs, 1005) > 0);

  // Never before the truth: a host clock slewed up to 500 ppm either way against a counter of 19.2 MHz, a pair
  // whose counter was read up to 3 us late, an end within 100 ms of the pair's reading, asked up to a second
  // later. What is answered is no longer ago than the truth, and short of it by the margin at the most.
  std::mt19937_64 rng(20261224);
  std::uniform_real_distribution<double> unit(0, 1);
  const double hz = 19200000;
  double worst = 0;
  for (int i = 0; i < 200000; ++i) {
    const double slew = (unit(rng) * 2 - 1) * 500e-6;
    auto host_ns = [&](double counter_s) { return 5e9 + counter_s * (1 + slew) * 1e9; };  // the host's clock
    const double pair_at = 100 + unit(rng) * 100, late = unit(rng) * 3e-6;
    const double end_at = pair_at + (unit(rng) * 2 - 1) * 0.0999;
    const double now_at = std::fmax(end_at, pair_at + late) + unit(rng);
    const HostClock p{static_cast<uint64_t>(host_ns(pair_at)), static_cast<uint64_t>((pair_at + late) * hz),
                      static_cast<uint64_t>(hz)};
    const double ago = gpu_end_ago(p, static_cast<uint64_t>(host_ns(end_at)), static_cast<uint64_t>(now_at * hz));
    check(ago >= 0);
    const double truth = now_at - end_at;
    check(ago <= truth + 1e-9);  // 1 ns for the whole numbers the clocks are read in
    if (ago > 0) worst = std::fmax(worst, truth - ago);
  }
  check(worst < 0.1 * 2 * 500e-6 + 3e-6 + 2e-6 + 1e-6);  // twice the slew over 100 ms, the late read, the margin
  std::printf("GPU ends: never before the truth; at the most %.0f us after it\n", worst * 1e6);

  // The newest pair is read whole while another thread writes.
  pision::HostClockBox box;
  check(box.load().ticks == 0);
  std::thread writer([&] { for (uint64_t i = 1; i <= 2000000; ++i) box.store(HostClock{i * 3, i, i * 7}); });
  for (int i = 0; i < 2000000; ++i) {
    const HostClock got = box.load();
    check(got.mono_ns == got.ticks * 3 && got.hz == got.ticks * 7);
  }
  writer.join();
  check(box.load().ticks == 2000000);

  // The bundle's counts for the log: a line once in five seconds, and only with something to say.
  idroid::CompletionEnds ends;
  check(!ends.due(1000));
  ends.add(0, 0, 0);
  check(!ends.due(1000 + idroid::CompletionEnds::kEvery));
  ends.add(10, 5000000, 2);
  ends.add(5, 2500000, 0);
  check(!ends.due(1000 + idroid::CompletionEnds::kEvery - 1));
  check(ends.due(1000 + idroid::CompletionEnds::kEvery));
  const idroid::CompletionEnds::Sums sums = ends.take(1000 + idroid::CompletionEnds::kEvery);
  check(sums.placed == 15 && sums.placed_ns == 7500000 && sums.as_before == 2 && sums.over_ns == idroid::CompletionEnds::kEvery);
  check(!ends.due(1000 + 3 * idroid::CompletionEnds::kEvery));

  // No pair where the counter's rate is not known.
  check(idroid::read_completion_clock(0).ticks == 0);

#if defined(__aarch64__)
  // This machine's own clocks: an end taken from the host's clock 2 ms ago is placed 2 ms ago by the counter,
  // never further back than the host's clock itself says it was.
  uint64_t hz_here;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz_here));
  check(hz_here != 0);
  for (int i = 0; i < 50; ++i) {
    const idroid::CompletionClock read = idroid::read_completion_clock(hz_here);
    check(read.ticks != 0 && read.mono_ns != 0);
    const uint64_t end_ns = idroid::completion_clock_mono_ns();
    struct timespec two = {0, 2000000};
    nanosleep(&two, nullptr);
    const uint64_t ticks = idroid::completion_clock_ticks();
    const double truth_at_least = static_cast<double>(idroid::completion_clock_mono_ns() - end_ns) / 1e9;
    const double ago = gpu_end_ago(HostClock{read.mono_ns, read.ticks, read.hz}, end_ns, ticks);
    check(ago > 0.0019 && ago <= truth_at_least);
  }
  std::printf("GPU ends: this machine's counter runs at %llu Hz and places an end of 2 ms ago there\n",
              (unsigned long long)hz_here);
#endif
  return 0;
}
'''
RUNTIME_CLOCK = ROOT / 'work/src/reims-vgpu/crates/reims-vgpu-graphics/src/clock/runtime.rs'
HOST_CLOCK = ROOT / 'gpu/host/completion_clock.hpp'
class GpuEndClockTest(unittest.TestCase):
    def test_gpu_host_reads_the_clock_the_records_count(self):
        """A record's GPU times are metal2vulkan's as they are, CLOCK_MONOTONIC on Android, while reims-vgpu's
        PLATFORM is Domain::Device; gpu-host's pair reads that clock. One changed without the other places
        ends off by the two clocks' offset."""
        if not RUNTIME_CLOCK.exists():
            self.skipTest('no reims-vgpu working copy (scripts/gpu-sources.sh)')
        self.assertIn('pub(crate) const PLATFORM: Domain = Domain::Device;', RUNTIME_CLOCK.read_text())
        self.assertIn('clock_gettime(CLOCK_MONOTONIC, &t);', HOST_CLOCK.read_text())
    def test_an_end_is_never_placed_before_the_truth(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = str(Path(temporary) / 'gpu-end-clock')
            subprocess.run([os.environ.get('CXX', 'c++'), '-x', 'c++', '-std=c++17', '-O1', '-Wall', '-Wextra',
                            '-Werror', '-UNDEBUG', '-I', str(ROOT), '-', '-o', output],
                           input=CODE, text=True, check=True, timeout=120)
            subprocess.run([output], check=True, timeout=60)
if __name__ == '__main__':
    unittest.main()
