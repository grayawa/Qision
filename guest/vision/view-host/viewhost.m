// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: asks a view service for its view controller as an app's UIKit does for a document picker, a share sheet or
// any other interface that another process draws inside the app, and says how far that gets: the extension found
// (pkd, LaunchServices), the service started and answering (PlugInKit, RunningBoard), the view controller handed over
// (the scene of the service, FrontBoard), or an error, or no answer, and then where each of its threads waits. It is no
// app and shows nothing: it tells whether the chain holds up to the hand-over, which no picture is needed for. For
// tests: it runs in visionOS as the test job (tools/fwprep/vision_testapp.go) in place of the installer, from
// scripts/vision-view-service.sh on a headset and scripts/test-view-service.sh in a container.
//   vision-install DIRECTORY     DIRECTORY/ident: the extension's identifier (default: the document picker's service)
//                                DIRECTORY/wait: seconds before it asks (default 0); DIRECTORY/patience: seconds it
//                                waits for the answer (default 45). The last line is "trial done: ..."
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <unistd.h>

// Foundation's, not in the SDK: what UIKit asks a view service through.
@interface NSExtension : NSObject
+ (instancetype)extensionWithIdentifier:(NSString*)ident error:(NSError**)error;
- (void)instantiateViewControllerWithInputItems:(NSArray*)items
                              connectionHandler:(void (^)(id<NSCopying> request, UIViewController* vc, NSError* error))handler;
@end

static void say(NSString* fmt, ...) NS_FORMAT_FUNCTION(1, 2);
static void say(NSString* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  NSString* s = [[NSString alloc] initWithFormat:fmt arguments:a];
  va_end(a);
  printf("%.1f viewhost: %s\n", NSDate.date.timeIntervalSince1970, s.UTF8String);
  fflush(stdout);
}

static NSString* word(NSString* dir, NSString* name) {
  NSString* s = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:name] encoding:NSUTF8StringEncoding error:nil];
  return [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

// Where every other thread is: the addresses of its frames, each with its image (scripts/sym.sh names them). Read
// with the thread stopped and through the kernel, so a stack that is no stack ends the list and not the program.
static void where_threads_are(void) {
  thread_act_array_t threads = NULL;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS) return say(@"threads: not listed");
  thread_t me = mach_thread_self();
  for (mach_msg_type_number_t i = 0; i < n; ++i) {
    if (threads[i] == me || thread_suspend(threads[i]) != KERN_SUCCESS) continue;
    arm_thread_state64_t st;
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    NSMutableString* line = [NSMutableString string];
    if (thread_get_state(threads[i], ARM_THREAD_STATE64, (thread_state_t)&st, &count) == KERN_SUCCESS) {
      uint64_t frames[40], fp = arm_thread_state64_get_fp(st);
      int depth = 0;
      frames[depth++] = arm_thread_state64_get_pc(st);
      frames[depth++] = arm_thread_state64_get_lr(st);
      while (depth < 40 && fp && !(fp & 7)) {
        uint64_t pair[2];
        vm_size_t got = 0;
        if (vm_read_overwrite(mach_task_self(), fp, sizeof pair, (vm_address_t)pair, &got) != KERN_SUCCESS || got != sizeof pair) break;
        if (pair[0] <= fp) break;
        frames[depth++] = pair[1];
        fp = pair[0];
      }
      for (int k = 0; k < depth; ++k) {
        uint64_t pc = frames[k] & 0xfffffffffULL;  // without the signature in the upper bits
        Dl_info info = {0};
        const char* image = dladdr((void*)pc, &info) && info.dli_fname ? strrchr(info.dli_fname, '/') : NULL;
        [line appendFormat:@" 0x%llx(%s)", pc, image ? image + 1 : "?"];
      }
    } else {
      [line appendString:@" state not given"];
    }
    thread_resume(threads[i]);
    say(@"thread %u:%@", i, line);
  }
  mach_port_deallocate(mach_task_self(), me);
  for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), threads[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)threads, n * sizeof *threads);
}

// Whether the kernel has this program down as one with something to do (libproc's proc_get_dirty, PROC_DIRTY_IS_DIRTY).
static BOOL busy(void) {
  int (*get)(pid_t, uint32_t*) = (int (*)(pid_t, uint32_t*))dlsym(RTLD_DEFAULT, "proc_get_dirty");
  uint32_t flags = 0;
  return get && get(getpid(), &flags) == 0 && (flags & 0x4);
}

int main(int argc, char** argv) {
  if (getuid() == 0) {
    // Nobody waits for this program, so it is an idle service, and ikernel ends it while it waits
    // (docs/vision/memory.md), unless it holds a transaction. That is taken here: libxpc enrols the program
    // with the kernel as it starts as the job, and not again after the execv, where a transaction reaches nobody.
    void (*hold)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "xpc_transaction_begin");
    if (hold) hold();
    // The job runs as root, and an extension is asked for by a user's program: go on as mobile, from the start, with
    // the system's log lines on the standard error output (they tell what UIKit and PlugInKit make of it).
    setenv("HOME", "/private/var/mobile", 1);
    setenv("CFFIXED_USER_HOME", "/private/var/mobile", 1);
    setenv("OS_ACTIVITY_DT_MODE", "1", 1);
    if (setgid(501) == 0 && setuid(501) == 0) execv(argv[0], argv);
    perror("viewhost: not as mobile");
    return 1;
  }
  @autoreleasepool {
    NSString* dir = argc > 1 ? @(argv[1]) : @"/private/var/pision";
    NSString* ident = word(dir, @"ident");
    if (!ident.length) ident = @"com.apple.DocumentManagerUICore.Service";
    int wait = word(dir, @"wait").intValue;
    int patience = word(dir, @"patience").intValue ?: 45;
    say(@"pid %d uid %d, extension %@, asking in %d s; %@", getpid(), getuid(), ident, wait,
        busy() ? @"busy to the kernel" : @"IDLE to the kernel, which may end it before that");
    sleep((unsigned)wait);
    NSExtension* ext = nil;
    for (int i = 0; i < 30 && !ext; ++i) {
      NSError* why = nil;
      ext = [NSClassFromString(@"NSExtension") extensionWithIdentifier:ident error:&why];
      if (!ext) {
        say(@"no extension yet: %@", why);
        sleep(2);
      }
    }
    if (!ext) return say(@"trial done: no extension"), 1;
    say(@"extension: %@", ext);
    __block BOOL answered = NO;
    dispatch_async(dispatch_get_main_queue(), ^{
      [ext instantiateViewControllerWithInputItems:@[]
                                 connectionHandler:^(id<NSCopying> request, UIViewController* vc, NSError* error) {
                                   answered = YES;
                                   say(@"handler: request %@, view controller %@, error %@", request, vc, error);
                                   say(@"trial done: %@", vc ? @"connected" : @"refused");
                                 }];
      say(@"asked");
    });
    // Not on the main queue: it is the main thread that may be the one that waits.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, patience * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      if (answered) return;
      where_threads_are();
      say(@"trial done: no answer in %d s", patience);
    });
    CFRunLoopRun();
  }
  return 0;
}
