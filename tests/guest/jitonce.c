// SPDX-License-Identifier: GPL-3.0-or-later

// A program has one JIT region in its life: a second mmap with MAP_JIT is refused, beside the first and after it is gone.
// WebKit ends the process of a page without JIT if it is not (JSC's ExecutableAllocator::disableJIT). A Mac has no record
// of it for tests/abi: macOS allows several.
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void* map(int flags) {
  errno = 0;
  return mmap(NULL, 1, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | flags, 0x40000000, 0);
}

int main(int argc, char** argv) {
  int bad = 0;
  void* first = map(MAP_JIT);
  printf("first: %s\n", first != MAP_FAILED ? "mapped" : "refused");
  bad += first == MAP_FAILED;
  if (argc > 1) return bad;  // the program started below

  void* beside = map(MAP_JIT);
  printf("beside it: %s, errno %d\n", beside != MAP_FAILED ? "mapped" : "refused", errno);
  bad += beside != MAP_FAILED;
  if (first != MAP_FAILED) munmap(first, 1);
  void* after = map(MAP_JIT);
  printf("after it: %s, errno %d\n", after != MAP_FAILED ? "mapped" : "refused", errno);
  bad += after != MAP_FAILED;

  errno = 0;
  void* plain = mmap(NULL, 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  printf("memory without JIT: %s\n", plain != MAP_FAILED ? "mapped" : "refused");
  bad += plain == MAP_FAILED;

  char* const args[] = {argv[0], "again", NULL};
  char* const env[] = {NULL};
  pid_t child = 0;
  int status = -1;
  const int e = posix_spawn(&child, argv[0], NULL, NULL, args, env);
  if (!e) waitpid(child, &status, 0);
  printf("another program: %s\n", !e && status == 0 ? "has its own" : "FAILED");
  bad += e || status != 0;

  if (!bad) puts("done");
  return bad;
}
