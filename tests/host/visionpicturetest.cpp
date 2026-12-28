// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of what counts as visionOS's first picture (kernel/vision_picture.h).
//   scripts/test-host.sh
#include <cstdint>
#include <cstdio>
#include <vector>

#include <cstring>
#include <unistd.h>

namespace idroid::vision {
static int attempts, reads, seen;
// Fail publication once. The temporary file goes to /dev/null.
static int rename(const char*, const char*) { return ++attempts == 1 ? -1 : 0; }
}
#include "../../kernel/vision_picture.cpp"

namespace idroid {
bool identity::vision() { return true; }
void iosurface::cpu_reads(uint32_t) { ++vision::reads; }
bool vision::home_see() { return ++seen == 1; }
bool vision::home_seen() { return seen != 0; }
void logf(const char*, ...) {}
int path::resolve(const char* guest, bool, char* out, char*, const char*, bool) {
  strcpy(out, strstr(guest, ".part") ? "/dev/null" : "/dev/null/ready");
  return 0;
}
}  // namespace idroid

namespace {

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr uint32_t kWidth = 2560, kHeight = 1440;
constexpr uint64_t kStride = kWidth * 4 + 64;  // rows are padded, and the padding is no picture

struct Screen {
  std::vector<uint8_t> pixels = std::vector<uint8_t>(kStride * kHeight, 0);
  Screen() {
    for (uint32_t y = 0; y < kHeight; ++y)
      for (uint32_t x = kWidth * 4; x < kStride; ++x) pixels[y * kStride + x] = 0xff;
  }
  void fill(uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t blue, uint8_t alpha = 0xff) {
    for (uint32_t y = y0; y < y0 + h; ++y)
      for (uint32_t x = x0; x < x0 + w; ++x) {
        uint8_t* p = &pixels[y * kStride + uint64_t{x} * 4];
        p[0] = blue;
        p[3] = alpha;
      }
  }
  idroid::hostlink::Picture picture() const { return {pixels.data(), kWidth, kHeight, kStride, false}; }
};

}  // namespace

int main() {
  using namespace idroid::vision;
  {
    Screen s;
    s.fill(0, 0, kWidth, kHeight, kBlack);
    check(lit_points(s.picture()) == 0, "opaque black, and nearly black, is no picture");
  }
  {
    Screen s;
    s.fill(1230, 670, 100, 100, 0x40);
    const uint32_t lit = lit_points(s.picture());
    check(lit > 0 && !is_picture(lit), "a small mark in the middle is no picture yet");
  }
  {
    // Fifteen round icons and their names light about a twenty-fifth of the screen.
    Screen s;
    for (uint32_t row = 0; row < 3; ++row)
      for (uint32_t column = 0; column < 5; ++column) s.fill(880 + column * 170, 470 + row * 170, 90, 100, 0xc0);
    check(is_picture(lit_points(s.picture())), "a page of icons on black is a picture");
  }
  {
    Screen s;
    s.fill(0, 0, kWidth, kHeight, 0xff);
    check(lit_points(s.picture()) == kColumns * kRows, "a full screen lights every point");
    idroid::hostlink::Picture p = s.picture();
    p.pixels = nullptr;
    check(lit_points(p) == 0, "no pixels are not read");
  }
  {
    // Half floats: red, green, blue, alpha.
    std::vector<uint16_t> pixels(kWidth * kHeight * 4, 0);
    const idroid::hostlink::Picture p{reinterpret_cast<const uint8_t*>(pixels.data()), kWidth, kHeight, kWidth * 8,
                                      true};
    auto fill = [&](uint16_t blue) {
      for (size_t i = 0; i < pixels.size(); i += 4) pixels[i + 2] = blue, pixels[i + 3] = 0x3c00;
    };
    fill(kBlackHalf);
    check(lit_points(p) == 0, "half floats: opaque black, and nearly black, is no picture");
    fill(0x3800);
    check(lit_points(p) == kColumns * kRows, "half floats: a half of white lights every point");
    fill(0x4400);
    check(lit_points(p) == kColumns * kRows, "half floats: and brighter than white too");
    fill(0xbc00);
    check(lit_points(p) == 0, "half floats: less than nothing is black");
  }
  {
    std::atomic<uint64_t> last{0};
    check(look_due(5'000'000, last), "the first picture is looked at");
    check(!look_due(5'000'000 + kLookEveryMs - 1, last), "not every one");
    check(look_due(5'000'000 + kLookEveryMs, last), "one after a while is");
    check(look_due(5'060'000, last) && !look_due(5'060'016, last), "however few came before it");
  }
  {
    Screen s;
    s.fill(0, 0, kWidth, kHeight, 0xff);
    picture_shown(1, s.picture());
    check(home_seen() && attempts == 1, "a failed rename does not arm the Home key again");
    for (int i = 0; i < 10; ++i) picture_shown(1, {});
    check(attempts == 1, "no retry on each frame");
    usleep((kLookEveryMs + 10) * 1000);
    picture_shown(1, {});
    check(attempts == 2 && reads == 1 && seen == 1, "same compositor retries without another look");
    usleep((kLookEveryMs + 10) * 1000);
    picture_shown(1, {});
    check(attempts == 2, "no writes after success");
  }
  printf("%s\n", failures ? "FAILED" : "done");
  return failures != 0;
}
