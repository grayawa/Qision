# SPDX-License-Identifier: GPL-3.0-or-later
"""gpu-host's control ring: a message of any size up to the whole ring is placed whole."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]
CODE = r'''
#include "gpu/host/ring_place.hpp"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
void check(bool ok) { if (!ok) std::abort(); }
int main() {
  constexpr uint64_t kData = 32768;
  unsigned alone = 0, padded = 0;
  // Every place on the ring, and sizes on both sides of half of it and up to all of it.
  for (uint64_t at = 0; at < kData; at += 8) {
    for (uint64_t size : {24, 4096, 16376, 16384, 16392, 24576, 32760, 32768}) {
      uint64_t produced = 5 * kData + at;
      const idroid::RingPlace place = idroid::place_on_ring(produced, size, kData);
      check(place.pad % 8 == 0 && place.pad < size);
      // What is waited for at once always fits: a wait for more would never end.
      check(place.alone ? place.pad <= kData : place.pad + size <= kData);
      check(place.pad == 0 || (produced + place.pad) % kData == 0);
      produced += place.pad;
      check(produced % kData + size <= kData);  // the message does not wrap
      if (size <= kData / 2) check(!place.alone);  // as before for every other message
      padded += place.pad != 0;
      alone += place.alone;
    }
  }
  check(alone != 0 && alone < padded);
  std::puts("control ring places: every size up to the ring is placed whole");
}
'''
class RingPlaceTest(unittest.TestCase):
    def test_every_size_is_placed_whole(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = str(Path(temporary) / 'ring-place')
            subprocess.run([os.environ.get('CXX', 'c++'), '-x', 'c++', '-std=c++17',
                            '-UNDEBUG', '-I', str(ROOT), '-', '-o', output],
                           input=CODE, text=True, check=True, timeout=60)
            subprocess.run([output], check=True, timeout=10)
if __name__ == '__main__':
    unittest.main()
