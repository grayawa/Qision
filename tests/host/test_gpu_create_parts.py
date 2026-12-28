# SPDX-License-Identifier: GPL-3.0-or-later
"""gpu-host's control ring: a pipeline create larger than the ring goes there in parts."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[2]
CODE = r'''
#include "gpu/host/create_parts.hpp"
#include "gpu/host/ring_place.hpp"
#include <cstdio>
#include <cstdlib>
void check(bool ok) { if (!ok) std::abort(); }
int main() {
  constexpr uint32_t kData = RGFX_CONTROL_RING_DATA_SIZE;
  static_assert(RGFX_PIPELINE_CREATE_MAX > kData);
  for (uint32_t size : {kData + 8, 55480u, 65528u, uint32_t{RGFX_PIPELINE_CREATE_MAX}}) {
    std::vector<uint8_t> create(size);
    for (uint32_t i = 0; i < size; i++) create[i] = static_cast<uint8_t>(i / 8 + i);
    const RgfxMsgHeader asked = {RGFX_CMD_RENDER_PIPELINE_CREATE, 0, 0};
    const uint64_t obj_id = (uint64_t{3} << 40) | 7;
    memcpy(create.data(), &asked, sizeof asked);
    memcpy(create.data() + sizeof asked, &obj_id, sizeof obj_id);
    const std::vector<uint8_t> before = create;
    std::vector<uint8_t> whole;
    unsigned parts = 0;
    uint64_t produced = 5 * kData + 24;
    idroid::for_each_create_part(create.data(), size, 41, kData / 2, [&](const uint8_t* part, uint32_t n) {
      RgfxPipelineCreatePart head;
      memcpy(&head, part, sizeof head);
      check(head.header.type == RGFX_CMD_PIPELINE_CREATE_PART && head.header.size == n && head.header.seqno == 41);
      check(n > sizeof head && n % 8 == 0 && n <= kData / 2);
      check(head.obj_id == obj_id && head.total == size && head.offset == whole.size());
      whole.insert(whole.end(), part + sizeof head, part + n);
      // Half the ring at most: its pad and the part always fit the ring together.
      const idroid::RingPlace place = idroid::place_on_ring(produced, n, kData);
      check(!place.alone);
      produced += place.pad + n;
      parts++;
    });
    check(parts == (size + kData / 2 - sizeof(RgfxPipelineCreatePart) - 1) / (kData / 2 - sizeof(RgfxPipelineCreatePart)));
    check(create == before);  // the caller's bytes are its own
    const RgfxMsgHeader stamped = {RGFX_CMD_RENDER_PIPELINE_CREATE, size, 41};
    memcpy(create.data(), &stamped, sizeof stamped);
    check(whole == create);
  }
  std::puts("create parts: every create larger than the ring is whole again");
}
'''
class CreatePartsTest(unittest.TestCase):
    def test_the_parts_are_the_create(self):
        wire = ROOT / 'work/src/reims-vgpu/crates/reims-vgpu-graphics/include'
        self.assertTrue((wire / 'reims_graphics_wire.h').exists(),
                        'run scripts/gpu-sources.sh first: the message is reims-vgpu\'s')
        with tempfile.TemporaryDirectory() as temporary:
            output = str(Path(temporary) / 'create-parts')
            subprocess.run([os.environ.get('CXX', 'c++'), '-x', 'c++', '-std=c++20',
                            '-UNDEBUG', '-I', str(ROOT), '-I', str(wire), '-', '-o', output],
                           input=CODE, text=True, check=True, timeout=60)
            subprocess.run([output], check=True, timeout=10)
if __name__ == '__main__':
    unittest.main()
