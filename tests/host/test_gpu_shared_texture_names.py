# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise gpu-host's own export and unname of shared textures' names: each name taken is let go of once."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = (ROOT / 'gpu/host/gpu-host.cpp').read_text()


def method(source, head):
    start = source.index(head)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


PREAMBLE = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <vector>
#define VERBOSE(...) ((void)0)
constexpr int32_t kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOReturnBadArgument = 2,
                  kIOReturnExclusiveAccess = 3, kIOReturnNoResources = 4, kIOReturnAborted = 5;
constexpr uint32_t RGFX_STATUS_OK = 0, RGFX_STATUS_REFUSED = 9, RGFX_EVT_COMPLETE = 1;
constexpr uint64_t RGFX_FEATURE_EXT_SHARED_TEXTURE_NAMES = 1;
constexpr size_t kRgfxSharedTextureNamesMax = 2;
struct Client { bool has_context = true; uint64_t context = 1; };
struct Message { bool unname; uint64_t name; };
Message rgfxSharedTextureNameMessage(uint64_t, uint64_t name) { return {false, name}; }
Message rgfxSharedTextureUnnameMessage(uint64_t name) { return {true, name}; }
bool rgfxShtexIdInContext(uint64_t, uint64_t) { return true; }
Message bytes_of(Message m) { return m; }
uint32_t status_of(const std::vector<uint8_t>& reply) { return reply.at(0); }
void say(const char*, ...) {}
struct Host {
  std::mutex lock_;
  uint64_t features_ext_ = 1, texture_name_seq_ = 0, texture_refusals_ = 0;
  std::unordered_map<uint32_t, uint64_t> texture_names_;
  std::vector<uint64_t> unnamed;
  std::function<void()> during = [] {};
  int32_t result = kIOReturnSuccess;
  uint8_t status = RGFX_STATUS_OK;
  int32_t post(Message m) {
    assert(m.unname);
    unnamed.push_back(m.name);
    return kIOReturnSuccess;
  }
  template <typename Gone>
  int32_t post(Message m, uint32_t, std::vector<uint8_t>* reply, void*, Gone) {
    assert(!m.unname);
    during();
    reply->assign(1, status);
    return result;
  }
"""
TESTS = r"""
};
int main() {
  using Names = std::vector<uint64_t>;
  Client c;
  uint64_t status = 0;
  auto stays = [] { return false; };
  {
    Host h;
    assert(!h.texture_export(c, 1, 5, 40, &status, stays) && status == RGFX_STATUS_OK);
    assert(h.texture_export(c, 1, 5, 40, &status, stays) == kIOReturnExclusiveAccess);
    assert(h.unnamed.empty());
    h.texture_unname(41);  // never named
    assert(h.unnamed.empty() && h.texture_names_.size() == 1);
    h.texture_unname(40);
    h.texture_unname(40);
    assert(h.unnamed == Names{1} && h.texture_names_.empty());
    // The table has room again.
    for (uint32_t token = 50; token < 60; ++token) {
      assert(!h.texture_export(c, 1, 5, token, &status, stays));
      h.texture_unname(token);
    }
    assert(h.unnamed.size() == 11 && h.texture_names_.empty());
  }
  {
    // The token goes while the device is still asked.
    Host h;
    h.during = [&] { h.texture_unname(40); assert(h.unnamed.empty()); };
    assert(!h.texture_export(c, 1, 5, 40, &status, stays));
    assert(h.unnamed == Names{1} && h.texture_names_.empty());
  }
  for (bool aborted : {false, true}) {
    // Refused, or not answered.
    Host h;
    if (aborted) h.result = kIOReturnAborted;
    else h.status = RGFX_STATUS_REFUSED;
    h.texture_export(c, 1, 5, 40, &status, stays);
    assert(status == RGFX_STATUS_REFUSED && h.unnamed == Names{1} && h.texture_names_.empty());
    h.texture_unname(40);
    assert(h.unnamed == Names{1});
  }
}
"""


class SharedTextureNames(unittest.TestCase):
    def test_each_name_goes_once(self):
        code = (PREAMBLE + method(SOURCE, '  template <typename Gone>\n  int32_t texture_export(') +
                '\n' + method(SOURCE, '  void texture_unname(uint32_t token)') + TESTS)
        with tempfile.TemporaryDirectory() as temporary:
            binary = str(Path(temporary) / 'texture-names')
            subprocess.run([os.environ.get('CXX', 'c++'), '-x', 'c++', '-std=c++17', '-O1',
                            '-UNDEBUG', '-pthread', '-Wall', '-Wextra', '-Werror', '-', '-o', binary],
                           input=code, text=True, check=True, timeout=60)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
