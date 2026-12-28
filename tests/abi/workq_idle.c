// SPDX-License-Identifier: GPL-3.0-or-later

// Idle workqueue threads end. XNU keeps the thread of a process's workqueue that parked last
// and ends the others once they have been idle for a few seconds (five, fewer when many are
// idle), each through libpthread's exit, so that the destructors of its keys run. A program
// sees it in the threads its task has; a thread that stayed would keep its stack and its
// pthread for as long as the process lives.
//
// Eight blocks at once, each on a serial queue of its own, have a thread each (a serial queue's
// thread is not counted against the processors). When they are done the
// test waits until all but a few of those threads are gone (XNU takes about five seconds;
// it gives up after a minute), and records that, that their destructors ran, and that the
// queue still runs a block afterwards.

#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

#include "abi.h"

enum { kBlocks = 8, kLeftAtMost = 2 };

static _Atomic int running, destroyed;
static pthread_key_t key;

static void destroy(void* value) {
  (void)value;
  atomic_fetch_add(&destroyed, 1);
}

static int threads_now(void) {
  thread_act_array_t list = NULL;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return -1;
  for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), list[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof *list);
  return (int)n;
}

int main(void) {
  pthread_key_create(&key, destroy);
  const int before = threads_now();
  dispatch_queue_t q[kBlocks];
  dispatch_semaphore_t go = dispatch_semaphore_create(0);
  dispatch_group_t all = dispatch_group_create();
  for (int i = 0; i < kBlocks; ++i) {
    q[i] = dispatch_queue_create("abi.workq_idle", DISPATCH_QUEUE_SERIAL);
    dispatch_group_async(all, q[i], ^{
      pthread_setspecific(key, (void*)1);
      atomic_fetch_add(&running, 1);
      dispatch_semaphore_wait(go, DISPATCH_TIME_FOREVER);
    });
  }
  while (atomic_load(&running) < kBlocks) usleep(1000);
  REC("eight blocks at once have a thread each", "%s", threads_now() >= before + kBlocks ? "yes" : "no");
  for (int i = 0; i < kBlocks; ++i) dispatch_semaphore_signal(go);
  dispatch_group_wait(all, DISPATCH_TIME_FOREVER);

  int left = 0;
  for (int ms = 0; ms < 60000; ms += 50) {
    left = threads_now() - before;
    if (left <= kLeftAtMost && atomic_load(&destroyed) >= kBlocks - kLeftAtMost) break;
    usleep(50000);
  }
  REC("idle threads end", "%s", left <= kLeftAtMost ? "all but a few" : "no");
  REC("the destructors of their keys run", "%s", atomic_load(&destroyed) >= kBlocks - kLeftAtMost ? "yes" : "no");

  dispatch_group_async(all, q[0], ^{
    atomic_fetch_add(&running, 1);
  });
  dispatch_group_wait(all, DISPATCH_TIME_FOREVER);
  REC("a block after that runs", "%s", atomic_load(&running) == kBlocks + 1 ? "yes" : "no");
  ABI_END();
  return 0;
}
