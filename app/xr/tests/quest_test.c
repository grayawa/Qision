// SPDX-License-Identifier: GPL-3.0-or-later

// Checks the Quest 3's choices in the OpenXR host (app/xr/jni/xr_quest.h) on a computer:
//   cc -O1 -Wall -o /tmp/quest_test app/xr/tests/quest_test.c && /tmp/quest_test
#include <stdio.h>

#include "../jni/xr_quest.h"

static int failures;

#define CHECK(cond)                                                 \
  do {                                                              \
    if (!(cond)) {                                                  \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond);    \
      ++failures;                                                   \
    }                                                               \
  } while (0)

int main(void) {
  CHECK(xq_names("Oculus OpenXR Runtime", "oculus"));
  CHECK(xq_names("Horizon OS Meta runtime", "meta"));
  CHECK(!xq_names("PICO OpenXR Runtime", "oculus"));
  CHECK(!xq_names(NULL, "oculus"));
  CHECK(xq_runtime_meta("Oculus"));
  CHECK(xq_runtime_meta("Meta"));
  CHECK(!xq_runtime_meta("PICO"));
  CHECK(!xq_runtime_meta(""));

  const float pico[] = {60, 72, 90};
  const float quest[] = {72, 80, 90, 120};
  const float sparse[] = {72, 120};
  const float slow[] = {60, 72};
  CHECK(xq_refresh_rate(pico, 3, false) == 90);
  CHECK(xq_refresh_rate(quest, 4, true) == 90);
  CHECK(xq_refresh_rate(quest, 4, false) == 120);
  CHECK(xq_refresh_rate(sparse, 2, true) == 72);
  CHECK(xq_refresh_rate(slow, 2, true) == 72);
  CHECK(xq_refresh_rate(NULL, 0, true) == 0);
  if (failures) return fprintf(stderr, "quest_test: %d failed\n", failures), 1;
  puts("quest_test: ok");
  return 0;
}
