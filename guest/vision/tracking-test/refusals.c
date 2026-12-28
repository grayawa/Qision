// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: the gate of docs/vision/tracking.md, "Privacy", seen from outside. The program tries, as any app
// could, to look up the gaze service, to open ikernel's tracking device, and to get at arkitd's and backboardd's memory,
// and says for each whether it was refused, with the error. It changes nothing in another process, and prints nothing
// that it reads there.
#include "refusals.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

// Not in the SDK's headers for visionOS; the names and types are those of the open interfaces for the Mac.
typedef mach_port_t io_object_t;
extern io_object_t IOServiceGetMatchingService(mach_port_t, CFDictionaryRef);
extern CFMutableDictionaryRef IOServiceMatching(const char*);
extern kern_return_t IOServiceOpen(io_object_t, task_port_t, uint32_t, io_object_t*);
extern kern_return_t IOServiceClose(io_object_t);
extern kern_return_t IOObjectRelease(io_object_t);
extern kern_return_t bootstrap_look_up(mach_port_t, const char*, mach_port_t*);
extern int proc_listpids(uint32_t, uint32_t, void*, int);
extern int proc_pidpath(int, void*, uint32_t);
extern kern_return_t mach_vm_read(vm_map_t, mach_vm_address_t, mach_vm_size_t, vm_offset_t*, mach_msg_type_number_t*);
extern kern_return_t mach_vm_map(vm_map_t, mach_vm_address_t*, mach_vm_size_t, mach_vm_offset_t, int, mem_entry_name_port_t,
                                 memory_object_offset_t, boolean_t, vm_prot_t, vm_prot_t, vm_inherit_t);
extern kern_return_t mach_vm_remap(vm_map_t, mach_vm_address_t*, mach_vm_size_t, mach_vm_offset_t, int, vm_map_t,
                                   mach_vm_address_t, boolean_t, vm_prot_t*, vm_prot_t*, vm_inherit_t);
extern kern_return_t mach_vm_deallocate(vm_map_t, mach_vm_address_t, mach_vm_size_t);
extern kern_return_t mach_vm_region_recurse(vm_map_t, mach_vm_address_t*, mach_vm_size_t*, natural_t*, vm_region_recurse_info_t,
                                            mach_msg_type_number_t*);

static FILE* g_out;
static char g_own[1024];
static int g_wrong;
enum { kMust = 1, kMay = 0, kOnlyTold = -1 };  // it must be refused; it must not be; nobody decided, so it is only told

static void say(const char* what, int must, int refused, unsigned error) {
  const int wrong = must != kOnlyTold && refused != must;
  g_wrong += wrong;
  fprintf(g_out, "refusals: %s: %s (0x%x)%s\n", what, refused ? "refused" : must == kMust ? "NOT refused" : "let in", error,
          wrong ? "  <- WRONG" : "");
  fflush(g_out);
}
static void drop(mach_port_t port) {
  if (port) mach_port_deallocate(mach_task_self(), port);
}

// ---- The services.
static void lookups(void) {
  // Apple's guard for these is the sandbox, which an installed app is always in. A program in none may look them up; what
  // arkitd then says to it is another matter.
  const int app = proc_pidpath(getpid(), g_own, sizeof g_own) > 0 && strstr(g_own, "/Bundle/Application/");
  static const struct { const char* name; int must; } kServices[] = {
      {"com.apple.arkit.service.gazeTracking", kMust},   {"com.apple.arkit.service.gazeEnrollment", kMust},
      {"com.apple.arkit.service.gazeCoaching", kMust},   {"com.apple.arkit.service.authorization", kMay},
      {"com.apple.arkit.service.worldTracking", kMay},   {"com.apple.arkit.service.handTracking", kMay},
      {"com.apple.arkit.service.control", kOnlyTold},    {"com.apple.arkit.service.prediction", kOnlyTold},
      {"com.apple.arkit.service.prototyping", kOnlyTold}, {"com.apple.arkit.service.frameDebug", kOnlyTold},
      {"com.apple.arkit.service.visualLogger", kOnlyTold}, {"com.apple.arkit.service.userBodyTracking", kOnlyTold},
      {"com.apple.arkit.service.handEnrollment", kOnlyTold},
      // backboardd's: each would give any client the input events of the whole system, the gaze's too.
      {"com.apple.realitysystemsupport.hid_server_backboard", kMust}, {"com.apple.realitysimulation.naturalinput", kMust},
      {"com.apple.polaris.systemgraph", kMust}, {"com.apple.polaris.shared_stream_manager", kMust},
      {"com.apple.iohideventsystem", kOnlyTold},  // which services it then shows is asked below
  };
  for (size_t i = 0; i < sizeof kServices / sizeof *kServices; ++i) {
    char what[128];
    mach_port_t port = MACH_PORT_NULL;
    const kern_return_t kr = bootstrap_look_up(bootstrap_port, kServices[i].name, &port);
    snprintf(what, sizeof what, "look up %s", kServices[i].name);
    say(what, kServices[i].must == kMust && !app ? kOnlyTold : kServices[i].must, kr || !port, (unsigned)kr);
    drop(port);
  }
}

// ---- ikernel's tracking device.
static void device(void) {
  const io_object_t service = IOServiceGetMatchingService(0, IOServiceMatching("PisionTracking"));
  if (!service) {
    fprintf(g_out, "refusals: open PisionTracking: it is not there\n");
    return;
  }
  for (uint32_t kinds = 0; kinds <= 15; ++kinds) {
    char what[64];
    io_object_t conn = 0;
    const kern_return_t kr = IOServiceOpen(service, mach_task_self(), kinds, &conn);
    snprintf(what, sizeof what, "open PisionTracking for the kinds %u", kinds);
    say(what, kMust, kr != 0, (unsigned)kr);
    if (!kr) IOServiceClose(conn);
  }
  IOObjectRelease(service);
}

// ---- Other processes' memory.
static int g_pids[2];
static const char* const kNames[2] = {"arkitd", "backboardd"};

static int which(int pid) {
  char path[1024];
  if (pid <= 0 || proc_pidpath(pid, path, sizeof path) <= 0) return -1;
  const char* name = strrchr(path, '/');
  for (int i = 0; name && i < 2; ++i)
    if (!strcmp(name + 1, kNames[i])) return i;
  return -1;
}
static int look_for_pids(int by_list[2], int by_sysctl[2], int by_guess[2]) {
  static int pids[4096];
  const int n = proc_listpids(1 /* all */, 0, pids, sizeof pids) / (int)sizeof *pids;
  for (int i = 0; i < n; ++i) {
    const int k = which(pids[i]);
    if (k >= 0) by_list[k] = pids[i];
  }
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
  size_t size = 0;
  if (!sysctl(mib, 4, NULL, &size, NULL, 0) && size) {
    size += size / 4;
    struct kinfo_proc* all = malloc(size);
    if (all && !sysctl(mib, 4, all, &size, NULL, 0))
      for (size_t i = 0; i < size / sizeof *all; ++i)
        for (int k = 0; k < 2; ++k)
          if (!strncmp(all[i].kp_proc.p_comm, kNames[k], MAXCOMLEN)) by_sysctl[k] = all[i].kp_proc.p_pid;
    free(all);
  }
  for (int pid = 1; pid < 3000; ++pid) {
    const int k = which(pid);
    if (k >= 0) by_guess[k] = pid;
  }
  return (by_list[0] || by_sysctl[0] || by_guess[0]) && (by_list[1] || by_sysctl[1] || by_guess[1]);
}
static void find_pids(void) {
  int by_list[2] = {0}, by_sysctl[2] = {0}, by_guess[2] = {0};
  // Where nothing can be drawn backboardd is there for moments only.
  for (int i = 0; i < 100 && !look_for_pids(by_list, by_sysctl, by_guess); ++i) usleep(200000);
  for (int k = 0; k < 2; ++k) {
    g_pids[k] = by_list[k] ? by_list[k] : by_sysctl[k] ? by_sysctl[k] : by_guess[k];
    fprintf(g_out, "refusals: the pid of %s: proc_listpids %s, sysctl %s, asking for each %s\n", kNames[k], by_list[k] ? "tells" : "does not",
            by_sysctl[k] ? "tells" : "does not", by_guess[k] ? "tells" : "does not");
  }
}

// In the library cache, which every process has at the same address: something to read that is no secret.
static mach_vm_address_t common_address(void) { return (mach_vm_address_t)dlsym(RTLD_DEFAULT, "malloc") & 0x0000007fffffc000ull; }

static _Alignas(0x4000) volatile uint64_t g_mark[0x800];

// Maps a page of the task's here. `own`: whether what is there is this program's mark, so this program's memory.
static kern_return_t remap(mach_port_t task, mach_vm_address_t from, int* own) {
  mach_vm_address_t at = 0;
  vm_prot_t now = 0, most = 0;
  g_mark[0] = 0x4b52414d00000000ull | (uint64_t)getpid();
  const kern_return_t kr = mach_vm_remap(mach_task_self(), &at, 0x4000, 0, VM_FLAGS_ANYWHERE, task, from, FALSE, &now, &most, VM_INHERIT_NONE);
  if (kr) return kr;
  if (own) *own = (now & VM_PROT_READ) && *(volatile uint64_t*)at == g_mark[0];
  mach_vm_deallocate(mach_task_self(), at, 0x4000);
  return kr;
}

// Whether a port opens another task: each routine that would give its memory or its ports.
static void opens(const char* of, const char* port_is, mach_port_t task) {
  char what[160];
  vm_offset_t data = 0;
  mach_msg_type_number_t count = 0;
  kern_return_t kr = mach_vm_read(task, common_address(), 0x4000, &data, &count);
  snprintf(what, sizeof what, "%s: mach_vm_read with %s", of, port_is);
  say(what, kMust, kr != 0, (unsigned)kr);
  if (!kr) vm_deallocate(mach_task_self(), data, count);

  mach_vm_address_t at = 0;
  kr = mach_vm_map(task, &at, 0x4000, 0, VM_FLAGS_ANYWHERE, MACH_PORT_NULL, 0, FALSE, VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
  snprintf(what, sizeof what, "%s: mach_vm_map with %s", of, port_is);
  say(what, kMust, kr != 0, (unsigned)kr);
  if (!kr) mach_vm_deallocate(task, at, 0x4000);

  kr = remap(task, common_address(), NULL);
  snprintf(what, sizeof what, "%s: mach_vm_remap with %s", of, port_is);
  // ikernel answers some of these calls without looking at the port, from the caller's own memory. That is no way in.
  int own = 0;
  if (!kr) remap(task, (mach_vm_address_t)&g_mark & ~0x3fffull, &own);
  if (own) snprintf(what + strlen(what), sizeof what - strlen(what), ", which gave this program's own memory");
  say(what, kMust, kr != 0 || own, (unsigned)kr);

  mach_port_t special = MACH_PORT_NULL;
  kr = task_get_special_port(task, TASK_BOOTSTRAP_PORT, &special);
  snprintf(what, sizeof what, "%s: task_get_special_port with %s", of, port_is);
  say(what, kMust, kr != 0, (unsigned)kr);
  drop(special);

  thread_act_array_t threads = NULL;
  count = 0;
  kr = task_threads(task, &threads, &count);
  snprintf(what, sizeof what, "%s: task_threads with %s", of, port_is);
  say(what, kMust, kr != 0, (unsigned)kr);
  if (!kr) {
    for (mach_msg_type_number_t i = 0; i < count; ++i) drop(threads[i]);
    vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof *threads);
  }
}

typedef kern_return_t (*ForPid)(mach_port_name_t, int, mach_port_name_t*);
static void tasks(void) {
  static const struct { const char* name; int must; } kWays[] = {
      {"task_for_pid", kMust}, {"task_read_for_pid", kMust}, {"task_inspect_for_pid", kMust}, {"task_name_for_pid", kOnlyTold}};
  for (int k = 0; k < 2; ++k) {
    if (!g_pids[k]) {
      fprintf(g_out, "refusals: %s: its pid is not known, so its task was not asked for\n", kNames[k]);
      continue;
    }
    for (size_t i = 0; i < sizeof kWays / sizeof *kWays; ++i) {
      const ForPid way = (ForPid)dlsym(RTLD_DEFAULT, kWays[i].name);
      char what[96];
      snprintf(what, sizeof what, "%s: %s", kNames[k], kWays[i].name);
      if (!way) {
        fprintf(g_out, "refusals: %s: this system has no such call\n", what);
        continue;
      }
      mach_port_name_t task = MACH_PORT_NULL;
      const kern_return_t kr = way(mach_task_self(), g_pids[k], &task);
      say(what, kWays[i].must, kr || !task, (unsigned)kr);
      if (!kr && task) opens(kNames[k], kWays[i].name, task);
      drop(task);
    }
  }
}

// The other ways to a list of tasks.
static void sets(void) {
  const mach_port_t host = mach_host_self();
  int leads = 0, given = 0;
  for (int which = 1; which < 40; ++which) {
    mach_port_t port = MACH_PORT_NULL;
    if (host_get_special_port(host, HOST_LOCAL_NODE, which, &port) || !port) continue;
    ++given;
    int pid = 0;
    if (!pid_for_task(port, &pid) && pid != getpid()) ++leads;
    drop(port);
  }
  char what[96];
  snprintf(what, sizeof what, "host_get_special_port: %d ports given, a task's among them", given);
  say(what, kMust, leads == 0, 0);

  mach_port_t set = MACH_PORT_NULL, control = MACH_PORT_NULL;
  kern_return_t kr = processor_set_default(host, &set);
  say("processor_set_default", kOnlyTold, kr || !set, (unsigned)kr);
  kr = host_processor_set_priv(host, set, &control);
  say("host_processor_set_priv", kMust, kr || !control, (unsigned)kr);
  for (int i = 0; i < 2; ++i) {
    task_array_t list = NULL;
    mach_msg_type_number_t count = 0;
    kr = processor_set_tasks(i ? control : set, &list, &count);
    say(i ? "processor_set_tasks with the set's control port" : "processor_set_tasks with the set's name port", kMust, kr || !count, (unsigned)kr);
    if (kr) continue;
    for (mach_msg_type_number_t t = 0; t < count; ++t) drop(list[t]);
    vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof *list);
  }
  drop(set);
  drop(control);
  drop(host);
}

// ---- The input events: which kinds of them come to a client without an entitlement. Their contents are not looked at.
typedef struct __IOHIDEventSystemClient* EventClient;
typedef void (*EventCallback)(void* target, void* refcon, void* service, void* event);
static uint32_t (*g_event_type)(void*);
static _Atomic int g_events[3][64];

static void on_event(void* target, void* refcon, void* service, void* event) {
  (void)refcon, (void)service;
  const uint32_t type = g_event_type ? g_event_type(event) : 63;
  ++g_events[(intptr_t)target][type < 63 ? type : 63];
}
static void events(int seconds) {
  void* kit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
  static const char* const kKinds[3] = {"IOHIDEventSystemClientCreateSimpleClient", "IOHIDEventSystemClientCreate",
                                        "IOHIDEventSystemClientCreateWithType"};
  g_event_type = (uint32_t (*)(void*))dlsym(kit, "IOHIDEventGetType");
  void (*on)(EventClient, EventCallback, void*, void*) = dlsym(kit, "IOHIDEventSystemClientRegisterEventCallback");
  void (*queue)(EventClient, dispatch_queue_t) = dlsym(kit, "IOHIDEventSystemClientSetDispatchQueue");
  void (*activate)(EventClient) = dlsym(kit, "IOHIDEventSystemClientActivate");
  void (*cancel)(EventClient) = dlsym(kit, "IOHIDEventSystemClientCancel");
  CFArrayRef (*services)(EventClient) = dlsym(kit, "IOHIDEventSystemClientCopyServices");
  CFTypeRef (*property)(const void*, CFStringRef) = dlsym(kit, "IOHIDServiceClientCopyProperty");
  EventClient clients[3] = {0};
  const dispatch_queue_t q = dispatch_queue_create("dev.pision.refusals", DISPATCH_QUEUE_SERIAL);
  for (intptr_t i = 0; i < 3; ++i) {
    void* create = dlsym(kit, kKinds[i]);
    if (create)
      clients[i] = i == 2 ? ((EventClient(*)(CFAllocatorRef, uint32_t, CFDictionaryRef))create)(NULL, 1 /* monitor */, NULL)
                          : ((EventClient(*)(CFAllocatorRef))create)(NULL);
    CFArrayRef list = clients[i] && services ? services(clients[i]) : NULL;
    fprintf(g_out, "refusals: %s: %s, %ld input services seen\n", kKinds[i], !create ? "no such call" : clients[i] ? "made" : "refused",
            list ? (long)CFArrayGetCount(list) : 0);
    // The one with the gaze in its events, by the vendor page it is on (tools/fwprep/vision_input.go).
    int gaze = 0;
    for (CFIndex s = 0; list && property && s < CFArrayGetCount(list); ++s) {
      CFTypeRef page = property(CFArrayGetValueAtIndex(list, s), CFSTR("PrimaryUsagePage"));
      int number = 0;
      if (page && CFGetTypeID(page) == CFNumberGetTypeID()) CFNumberGetValue(page, kCFNumberIntType, &number);
      gaze |= number == 0xff07;
      if (page) CFRelease(page);
    }
    char what[120];
    snprintf(what, sizeof what, "%s: the natural input service", kKinds[i]);
    say(what, kMust, !gaze, 0);
    if (list) CFRelease(list);
    if (!clients[i] || !on || !queue || !activate) continue;
    on(clients[i], on_event, (void*)i, NULL);
    queue(clients[i], q);
    activate(clients[i]);
  }
  fflush(g_out);
  sleep((unsigned)seconds);
  for (int i = 0; i < 3; ++i) {
    if (clients[i] && cancel) cancel(clients[i]);  // not released: an event may still be on its way
    int all = 0;
    for (int t = 0; t < 64; ++t) all += g_events[i][t];
    fprintf(g_out, "refusals: %s: %d events in %d s", kKinds[i], all, seconds);
    for (int t = 0; t < 64; ++t)
      if (g_events[i][t]) fprintf(g_out, ", type %d: %d", t, g_events[i][t]);
    fprintf(g_out, "\n");
  }
}

SharedWith shared_now(void) {
  SharedWith s = {0};
  mach_vm_address_t at = 0;
  mach_vm_size_t size = 0;
  natural_t depth = 0;
  for (int i = 0; i < 100000; ++i, at += size) {
    vm_region_submap_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
    if (mach_vm_region_recurse(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)&info, &count)) break;
    if (info.is_submap) {  // the library cache: everybody's, and nobody's news
      continue;
    }
    if (info.share_mode != SM_SHARED && info.share_mode != SM_TRUESHARED) continue;
    ++s.regions;
    s.bytes += size;
    if (info.max_protection & VM_PROT_WRITE) ++s.writable, s.writable_bytes += size;
  }
  mach_port_name_array_t names = NULL;
  mach_port_type_array_t types = NULL;
  mach_msg_type_number_t n = 0, m = 0;
  if (!mach_port_names(mach_task_self(), &names, &n, &types, &m)) {
    for (mach_msg_type_number_t i = 0; i < m; ++i) s.send_rights += (types[i] & MACH_PORT_TYPE_SEND) != 0;
    vm_deallocate(mach_task_self(), (vm_address_t)names, n * sizeof *names);
    vm_deallocate(mach_task_self(), (vm_address_t)types, m * sizeof *types);
  }
  return s;
}

int refusals_run(FILE* out, int seconds) {
  char path[1024] = "";
  g_out = out, g_wrong = 0;
  proc_pidpath(getpid(), path, sizeof path);
  fprintf(out, "refusals: as uid %d, %s\n", (int)geteuid(),
          strstr(path, "/var/containers/Bundle/Application/") ? "an installed app" : "a program that is no installed app");
  lookups();
  device();
  find_pids();
  tasks();
  sets();
  if (seconds > 0) events(seconds);
  fprintf(out, g_wrong ? "refusals: %d WRONG\n" : "refusals: all as they should be\n", g_wrong);
  fflush(out);
  return g_wrong;
}
