// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of what is written down of the memory (kernel/vision_memory.h), of the programs started again and
// again (kernel/vision_starts.h) and of what a start spends its time on (kernel/vision_start_cpu.h).
//   scripts/test-host.sh
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../kernel/vision_memory.h"
#include "../../kernel/vision_start_cpu.h"
#include "../../kernel/vision_starts.h"

namespace {

using namespace idroid::vision;

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

std::vector<std::string> kills(uint32_t* said) {
  std::vector<std::string> out;
  memory_kills(said, [&out](const char* text) { out.push_back(text); });
  return out;
}

// A process of its own that takes on these programs and ends, or is killed.
void run(std::vector<std::pair<const char*, const char*>> programs, int status, bool killed = false) {
  const pid_t child = fork();
  if (!child) {
    for (auto [path, first] : programs) started(path, first);
    if (!killed) ended(status);
    _exit(0);
  }
  waitpid(child, nullptr, 0);
}

std::vector<std::string> often() {
  std::vector<std::string> out;
  starts_often([&out](const char* text) {
    std::string line = text;
    if (const size_t after = line.rfind(" after "); after != std::string::npos) line.resize(after);  // not the time
    out.push_back(line);
  });
  return out;
}

void starts() {
  started("/usr/libexec/x", nullptr);
  check(often().empty(), "no starts are counted on another system than visionOS");
  g_starts = static_cast<StartsShared*>(
      mmap(nullptr, sizeof(StartsShared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  started("/sbin/launchd", nullptr);
  const char* proxy = "/usr/libexec/xpcproxy";
  for (int i = 0; i < 6; ++i) run({{proxy, "com.apple.food"}, {"/usr/libexec/food", nullptr}}, 1 << 8);
  for (int i = 0; i < 5; ++i) run({{proxy, "com.apple.gone"}}, 5);
  for (int i = 0; i < 5; ++i) run({{"/usr/bin/tool", "word"}}, 0, true);
  for (int i = 0; i < 4; ++i) run({{proxy, "com.apple.fine"}, {"/usr/libexec/fine", nullptr}}, 0);
  auto got = often();
  auto has = [&got](const char* line) { return std::find(got.begin(), got.end(), line) != got.end(); };
  check(got.size() == 3, "only programs with many starts are said");
  check(has("STARTED com.apple.food (food) 6 times in a minute; 6 ended by themselves, the last with exit status 1"),
        "a job counts once under its label, with its program and how it ended");
  check(has("STARTED com.apple.gone 5 times in a minute; 5 ended by themselves, the last with signal 5"),
        "one that never became a program too");
  check(has("STARTED tool 5 times in a minute; 0 ended by themselves"), "another program counts under its own name");
  check(often().empty(), "the next minute counts anew");
  for (int i = 0; i < 5; ++i) {
    const pid_t slow = fork();
    if (!slow) {
      started(proxy, "com.apple.slow");
      started("/usr/libexec/slow", nullptr);
      usleep(120'000);
      ended(0);
      _exit(0);
    }
    waitpid(slow, nullptr, 0);
  }
  unsigned lived = 0;
  starts_often([&lived](const char* text) { sscanf(strstr(text, " after "), " after %u ms", &lived); });
  check(lived >= 120 && lived < 2000, "how long the last one lived is said");
  const pid_t child = fork();  // one that only forks and ends is no end of its parent's program
  if (!child) {
    ended(0);
    _exit(0);
  }
  waitpid(child, nullptr, 0);
  check(starts_place("launchd")->ends.load() == 0, "a fork's end is not its parent's");
  for (uint32_t i = 0; i < StartsShared::kNames + 100; ++i) run({{("/p/" + std::to_string(i)).c_str(), nullptr}}, 0);
  got = often();
  check(got.size() == 1 && got[0].ends_with("programs that found no place in the count"), "a full count says so");
}

void start_cpu() {
  StartTicks t{};
  check(start_ticks("58 (a) b) R 1 2 3 4 5 6 7 8 9 10 120 30 0 0 20 0 4 0 99", &t) && t.user == 120 && t.system == 30,
        "a process's processor time is read, whatever its name");
  check(!start_ticks("", &t) && !start_ticks("58 (x) Z 1", &t), "one that has ended has none");
  StartThread thread{};
  check(start_thread("1500000000 2500000000 77\n", &thread) && thread.ran == 1'500'000'000 && thread.waited == 2'500'000'000,
        "a thread's time without a CPU is read");
  check(!start_thread("", &thread), "or is not there");

  static StartSeen seen;
  t = seen.since(58, {120, 30});
  check(t.user == 120 && t.system == 30, "a new process counts whole");
  t = seen.since(58 + 2048, {7, 1});
  check(t.user == 7 && t.system == 1, "another in the same place too");
  t = seen.since(58, {150, 31});
  check(t.user == 30 && t.system == 1, "then what it took since");
  t = seen.since(58, {4, 0});
  check(t.user == 4 && t.system == 0, "a host pid that came again is new");

  StartCpuLine l{};
  l.cpus = 6;
  const char* names[] = {"a", "b", "c", "d", "e", "f"};
  const uint64_t took[] = {100, 300, 0, 200, 50, 60};
  for (int i = 0; i < 6; ++i) l.guest(names[i], {took[i], i == 1 ? 290u : 0u});
  l.host = {80, 20};
  l.waited[0] = {true, {1'200'000'000, 2'600'000'000}};
  l.waited[1] = {true, {300'000'000, 0}};
  char text[600];
  start_cpu_text(l, 100, text, sizeof text);
  check(!strcmp(text, "CPU on 6 CPUs: visionOS 10.0 s (2.9 of it in the kernel), gpu-host 1.0 s; most b 5.9 d 2.0 a 1.0 f 0.6 "
                      "e 0.5 | backboardd ran 1.2, waited for a CPU 2.6 | SurfBoard ran 0.3, waited for a CPU 0.0 | no "
                      "RealityLauncher"),
        "a line says it in seconds, the largest first");
  start_cpu_text(l, 100, text, 40);
  check(strlen(text) == 39, "a short buffer is not overrun");
}

}  // namespace

int main() {
  starts();
  start_cpu();
  MemoryUse use{};
  check(memory_use("Name:\tx\nVmPTE:\t    2600 kB\nVmHWM:\t 9 kB\nRssAnon:\t    1024 kB\nVmSwap:\t  4096 kB\n", &use) &&
            use.anon == 1024 && use.swap == 4096 && use.tables == 2600,
        "a process's own memory is read");
  check(!memory_use("Name:\tx\nState:\tZ (zombie)\n", &use), "one that has ended has none");

  char text[400];
  memory_text({2048 << 10, 512 << 10, 4096 << 10, 290, {900 << 10, 1200 << 10, 740 << 10}, "SurfBoard", 120 << 10,
               {100 << 10, 250 << 10, 10 << 10}, {-1, 0, 0}, 1200 << 10, 1070 << 10},
              text, sizeof text);
  check(!strcmp(text, "available 2048, free 512, swapped 4096 | 290 processes: in memory 900, swapped 1200, page tables 740, "
                      "most SurfBoard 120 | gpu-host 360, no app | not to be swapped 1200, graphics 1070"),
        "a line says it in MiB");
  memory_text({0, 0, 0, 0, {}, nullptr, 0, {-1, 0, 0}, {-1, 0, 0}, 5 << 10, -1}, text, sizeof text);
  check(strstr(text, "no gpu-host, no app | not to be swapped 5") && !strstr(text, "graphics"),
        "a kernel that does not tell the graphics memory");

  uint32_t said = 0;
  memory_killed("/usr/libexec/x", MemoryKill::kHost, 9);
  check(kills(&said).empty(), "nothing is noted on another system than visionOS");
  static MemoryShared shared;
  g_memory = &shared;
  memory_killed("/Applications/Safari.app/Safari", MemoryKill::kHost, 9);
  memory_killed("chronod", MemoryKill::kShed, 11);
  auto got = kills(&said);
  check(got.size() == 2 && got[0] == "ENDED Safari: signal 9 from outside visionOS" &&
            got[1] == "ENDED chronod: shed by ikernel at memory level 11",
        "who ended a process is said, in order");
  check(kills(&said).empty(), "and once");
  for (int i = 0; i < 70; ++i) memory_killed(("/p/" + std::to_string(i)).c_str(), MemoryKill::kHost, 9);
  got = kills(&said);
  check(got.size() == 65 && got[0] == "6 more were ended" && got[1] == "ENDED 6: signal 9 from outside visionOS" &&
            got[64] == "ENDED 69: signal 9 from outside visionOS",
        "more than fit are counted, the newest named");
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([] { for (int i = 0; i < 15; ++i) memory_killed("/p/same", MemoryKill::kShed, 5); });
  for (auto& t : threads) t.join();
  got = kills(&said);
  bool whole = got.size() == 60;
  for (const auto& line : got) whole = whole && line == "ENDED same: shed by ikernel at memory level 5";
  check(whole, "kills noted at the same time are all there");

  int pair[2];
  check(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0, "a connection");
  memory_host(pair[0]);
  check(shared.host.load() == getpid(), "gpu-host's process is known from a connection to it");
  printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures != 0;
}
