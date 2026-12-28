# SPDX-License-Identifier: GPL-3.0-or-later

# scripts/test-host.sh reads this after iDroid's two lists. Keep the run order on the device
# and on Linux, including the point where a failure stops the run. A new test goes here with
# its build commands below. Fail if an iDroid test we follow has gone away.
vision_after() {
  vision_list=
  vision_found=no
  for vision_test in $HOST_TESTS; do
    vision_list="$vision_list $vision_test"
    if [ "$vision_test" = "$1" ]; then
      vision_list="$vision_list $2"
      vision_found=yes
    fi
  done
  if [ "$vision_found" = no ]; then
    echo "vision-host-tests.sh: no $1 in HOST_TESTS" >&2
    exit 1
  fi
  HOST_TESTS=$vision_list
}

# These two require the NDK. A machine without it needs both binaries.
PREBUILT_TESTS="$PREBUILT_TESTS vulkanmemorytest vulkanmakingtest"

vision_after vmforktest "
  vmusedmaptest
  stdioforktest
"
vision_after frametracetest "
  locknotestest
"
vision_after framepacetest "
  visionhometest
  memorynotestest
  idleexittest
  visionmemorytest
  visionearlyswaptest
  memorystatustest
  visiontablestest
  visionpagemaptest
  visionpicturetest
  visionshedtest
  visiongazeagetest
"
vision_after peerwatchtest "
  mapwatchtest
  surfaceramtest
"
vision_after vulkanadapttest "
  vulkanmemorytest
  vulkanmakingtest
"
vision_after panelreadtest "
  visioninputtest
  visionmadeuptest
  visionposetest
  visiontrackingtest
  visionimutest
  visionmotiontest
  visionservicestest
  visionclaimstest
  visiontracklinktest
  visionfronttest
  waittracetest
  visioneyestest
"
vision_after mmaptailtest "
  workqueue_idle
"

# With the NDK, among test-host.sh's own lines of this kind: link_test, spawn and $OBJ are its.
vision_link_tests() {
  link_test locknotestest  tests/host/locknotestest.cpp
  link_test visionhometest tests/host/visionhometest.cpp
  link_test memorynotestest tests/host/memorynotestest.cpp
  link_test idleexittest   tests/host/idleexittest.cpp
  link_test visionmemorytest tests/host/visionmemorytest.cpp
  link_test visionearlyswaptest tests/host/visionearlyswaptest.cpp
  link_test memorystatustest tests/host/memorystatustest.cpp
  link_test visiontablestest tests/host/visiontablestest.cpp "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
  link_test visionpagemaptest tests/host/visionpagemaptest.cpp
  link_test visionpicturetest tests/host/visionpicturetest.cpp
  link_test visionshedtest tests/host/visionshedtest.cpp "$OBJ/commpage.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/bsd_lock.o" "$OBJ/proc.o" "$OBJ/darwin.o"
  link_test visiongazeagetest tests/host/visiongazeagetest.cpp
  link_test mapwatchtest   tests/host/mapwatchtest.cpp
  link_test surfaceramtest tests/host/surfaceramtest.cpp
  spawn "$(dirname "$CXX")/clang" --target=aarch64-linux-android33 -std=gnu11 -O2 -static \
    tests/host/vulkanmemorytest.c -o build/host/vulkanmemorytest
  spawn "$(dirname "$CXX")/clang" --target=aarch64-linux-android33 -std=gnu11 -O2 -static \
    tests/host/vulkanmakingtest.c -o build/host/vulkanmakingtest
  link_test visioninputtest tests/host/visioninputtest.cpp kernel/vision_input.cpp kernel/vision_eyes.cpp kernel/vision_pose.cpp
  link_test visionmadeuptest tests/host/visionmadeuptest.cpp kernel/vision_pose.cpp
  link_test visionposetest tests/host/visionposetest.cpp kernel/vision_pose.cpp
  link_test visionservicestest tests/host/visionservicestest.cpp kernel/vision_services.cpp
  link_test visionclaimstest tests/host/visionclaimstest.cpp kernel/vision_claims.cpp
  link_test visiontrackingtest tests/host/visiontrackingtest.cpp kernel/vision_tracking.cpp kernel/vision_pose.cpp "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/log.o"
  link_test visionimutest  tests/host/visionimutest.cpp kernel/vision_imu.cpp "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/log.o"
  link_test visionmotiontest tests/host/visionmotiontest.cpp
  link_test visiontracklinktest tests/host/visiontracklinktest.cpp "$OBJ/hostlink.o" "$OBJ/shm.o" "$OBJ/counter.o"
  link_test visionfronttest tests/host/visionfronttest.cpp "$OBJ/hostlink.o" "$OBJ/shm.o" "$OBJ/counter.o"
  link_test waittracetest  tests/host/waittracetest.cpp
  link_test visioneyestest tests/host/visioneyestest.cpp kernel/vision_eyes.cpp kernel/vision_pose.cpp
  link_test vmusedmaptest  tests/host/vmusedmaptest.cpp "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
  link_test stdioforktest  -Wl,--wrap=fopen tests/host/stdioforktest.cpp "$OBJ/host_stdio.o"
  link_test workqueue_idle tests/host/workqueue_idle.cpp
}

# On arm64 Linux without the NDK, each one only if it was not brought from another machine.
vision_local_tests() {
  if [ "$TARGET" = local ] && [ ! -x build/host/locknotestest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/locknotestest.cpp -o build/host/locknotestest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionhometest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visionhometest.cpp -o build/host/visionhometest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/memorynotestest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/memorynotestest.cpp -o build/host/memorynotestest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/idleexittest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/idleexittest.cpp -o build/host/idleexittest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionmemorytest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visionmemorytest.cpp -o build/host/visionmemorytest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionearlyswaptest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visionearlyswaptest.cpp -o build/host/visionearlyswaptest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/memorystatustest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/memorystatustest.cpp -o build/host/memorystatustest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visiontablestest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/visiontablestest.cpp kernel/vm.cpp kernel/shm.cpp kernel/counter.cpp -o build/host/visiontablestest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionpagemaptest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visionpagemaptest.cpp -o build/host/visionpagemaptest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionpicturetest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visionpicturetest.cpp -o build/host/visionpicturetest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visiongazeagetest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visiongazeagetest.cpp -o build/host/visiongazeagetest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/mapwatchtest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      tests/host/mapwatchtest.cpp -o build/host/mapwatchtest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/surfaceramtest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      tests/host/surfaceramtest.cpp -o build/host/surfaceramtest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visioninputtest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/visioninputtest.cpp kernel/vision_input.cpp kernel/vision_eyes.cpp kernel/vision_pose.cpp -o build/host/visioninputtest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionmadeuptest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra \
      tests/host/visionmadeuptest.cpp kernel/vision_pose.cpp -o build/host/visionmadeuptest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionposetest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/visionposetest.cpp kernel/vision_pose.cpp -o build/host/visionposetest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionservicestest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/visionservicestest.cpp kernel/vision_services.cpp -o build/host/visionservicestest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionclaimstest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/visionclaimstest.cpp kernel/vision_claims.cpp -o build/host/visionclaimstest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visiontrackingtest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/visiontrackingtest.cpp kernel/vision_tracking.cpp kernel/vision_pose.cpp kernel/shm.cpp kernel/counter.cpp kernel/log.cpp \
      -o build/host/visiontrackingtest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionimutest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/visionimutest.cpp kernel/vision_imu.cpp kernel/shm.cpp kernel/counter.cpp kernel/log.cpp \
      -o build/host/visionimutest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionmotiontest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/visionmotiontest.cpp -o build/host/visionmotiontest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visiontracklinktest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/visiontracklinktest.cpp kernel/hostlink.cpp kernel/shm.cpp kernel/counter.cpp -o build/host/visiontracklinktest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visionfronttest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/visionfronttest.cpp kernel/hostlink.cpp kernel/shm.cpp kernel/counter.cpp -o build/host/visionfronttest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/waittracetest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/waittracetest.cpp -o build/host/waittracetest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/visioneyestest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -Wall -Wextra -Werror \
      tests/host/visioneyestest.cpp kernel/vision_eyes.cpp kernel/vision_pose.cpp -o build/host/visioneyestest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/vmusedmaptest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      tests/host/vmusedmaptest.cpp kernel/vm.cpp kernel/shm.cpp kernel/counter.cpp -o build/host/vmusedmaptest
  fi
  if [ "$TARGET" = local ] && [ ! -x build/host/stdioforktest ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti -pthread -Wl,--wrap=fopen \
      tests/host/stdioforktest.cpp kernel/host_stdio.cpp -o build/host/stdioforktest
  fi
  # Which idle workqueue threads end when; no firmware or full kernel needed.
  if [ "$TARGET" = local ] && [ ! -x build/host/workqueue_idle ]; then
    "${CXX_HOST:-c++}" -std=gnu++20 -O2 -fno-exceptions -fno-rtti \
      tests/host/workqueue_idle.cpp -o build/host/workqueue_idle
  fi
}
