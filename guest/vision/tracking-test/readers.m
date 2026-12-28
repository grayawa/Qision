// SPDX-License-Identifier: GPL-3.0-or-later
// A test client for the hand service that visionOS's natural input takes (tools/fwprep/vision.go, ARCHandServiceCreate). It
// makes and lets go of its reader for the hands and the gaze, as backboardd does whenever no input has come for 5 seconds,
// and counts the threads that stay behind: one that waits for a service that never starts stays for good. Then it takes
// such a service itself and counts the hands that come. Counts only, never a place.
//   readers [ROUNDS]     3 readers a round
//
// The names are visionOS 27.3's (24N311): NISARCReader of NaturalInputSupport, and ARKitCore's exported C calls.
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach/mach.h>

@interface NSObject (NISARCReader)
- (instancetype)initWithConfigurationDelegate:(id)delegate;
@end

static unsigned threads(void) {
  thread_act_array_t list;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &list, &n)) return 0;
  for (unsigned i = 0; i < n; i++) mach_port_deallocate(mach_task_self(), list[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof *list);
  return n;
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  const int rounds = argc > 1 && atoi(argv[1]) > 0 ? atoi(argv[1]) : 4;
  enum { kReaders = 3 };
  dlopen("/System/Library/PrivateFrameworks/NaturalInputSupport.framework/NaturalInputSupport", RTLD_NOW);
  dlopen("/System/Library/PrivateFrameworks/ARKitCore.framework/ARKitCore", RTLD_NOW);
  Class reader = NSClassFromString(@"NISARCReader");
  void *(*create)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "ARCHandServiceCreate");
  bool (*pop)(void *, void *, void *, uint64_t *) =
      (bool (*)(void *, void *, void *, uint64_t *))dlsym(RTLD_DEFAULT, "ARCHandServicePopWorldAndPerceivedHandsAndMessageId");
  if (!reader || !create || !pop) {
    printf("readers: this visionOS has not the names\n");
    return 2;
  }
  for (int r = 0; r <= rounds; r++) {
    int made = 0;
    @autoreleasepool {
      NSMutableArray *open = [NSMutableArray new];
      for (int i = 0; r && i < kReaders; i++) {
        id one = [[reader alloc] initWithConfigurationDelegate:nil];
        if (one) [open addObject:one];
      }
      made = (int)open.count;
      sleep(1);
    }
    // The work queues' own threads end after 5 seconds without work.
    sleep(r == 0 || r == rounds ? 8 : 1);
    printf("round %d: %d readers made and let go, %u threads\n", r, made, threads());
  }
  void *service = create();
  unsigned hands = 0;
  uint64_t id = 0;
  // Room for what one call copies, twice 0x1748 bytes.
  static uint8_t world[0x4000], perceived[0x4000];
  for (int i = 0; service && i < 5000; i++) {
    while (pop(service, world, perceived, &id)) hands++;
    usleep(1000);
  }
  printf("readers: hand service %s, %u hands in 5 s\n", service ? "there" : "not there", hands);
  return 0;
}
