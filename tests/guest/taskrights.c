// SPDX-License-Identifier: GPL-3.0-or-later

// Who gets at another process: its task port, routines that act on a task called on another port, and the
// device's input queue. Root and entitled programs do; a mobile process does not, and an installed app
// does not whatever its signature says. The same program runs in each part:
//   taskrights                       as root: starts a target and the parts below
//   taskrights refused PID ADDRESS   as mobile, no entitlement
//   taskrights-entitled allowed PID ADDRESS  as mobile, entitled (tests/guest/taskrights.entitlements)
//   …/taskrights.app/taskrights refused PID ADDRESS  the entitled one again, where installed apps are
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "taskrights:%d: %s: %s failed\n", __LINE__, part, #x); exit(1); } } while (0)

extern kern_return_t mach_vm_read(vm_map_t, mach_vm_address_t, mach_vm_size_t, vm_offset_t*, mach_msg_type_number_t*);
extern kern_return_t mach_vm_map(vm_map_t, mach_vm_address_t*, mach_vm_size_t, mach_vm_offset_t, int, mem_entry_name_port_t,
                                 memory_object_offset_t, boolean_t, vm_prot_t, vm_prot_t, vm_inherit_t);

static const char* part = "root";
static volatile uint64_t secret = 0x1122334455667788;
static mach_vm_address_t target_secret;  // where it is in the target

static kern_return_t read_secret(mach_port_t task, mach_vm_address_t at) {
  vm_offset_t data = 0;
  mach_msg_type_number_t count = 0;
  kern_return_t kr = mach_vm_read(task, at, sizeof secret, &data, &count);
  if (kr) return kr;
  CHECK(count == sizeof secret && *(uint64_t*)data == 0x1122334455667788);
  vm_deallocate(mach_task_self(), data, count);
  return KERN_SUCCESS;
}

// Another object's port in place of a task's. The host's stands for the number 0, which is also a task's.
static void other_ports(void) {
  mach_port_t others[] = {mach_host_self(), mach_thread_self()};
  for (int i = 0; i < 2; ++i) {
    mach_port_t port = MACH_PORT_NULL, *ports = NULL;
    mach_msg_type_number_t count = 0;
    mach_vm_address_t at = 0;
    CHECK(read_secret(others[i], (mach_vm_address_t)&secret) != KERN_SUCCESS);
    CHECK(task_get_special_port(others[i], TASK_BOOTSTRAP_PORT, &port) != KERN_SUCCESS && !port);
    CHECK(task_set_special_port(others[i], TASK_BOOTSTRAP_PORT, bootstrap_port) != KERN_SUCCESS);
    CHECK(mach_ports_lookup(others[i], &ports, &count) != KERN_SUCCESS);
    CHECK(mach_vm_map(others[i], &at, 0x4000, 0, VM_FLAGS_ANYWHERE, 0, 0, 0, 3, 3, VM_INHERIT_NONE) != KERN_SUCCESS);
    CHECK(task_suspend(others[i]) != KERN_SUCCESS);
    CHECK(task_resume(others[i]) != KERN_SUCCESS);
  }
}

static kern_return_t open_input(void) {
  io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching("IOHIDEventService"));
  CHECK(service);
  io_connect_t conn = 0;
  kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0x65737563 /* esuc */, &conn);
  if (!kr) IOServiceClose(conn);
  IOObjectRelease(service);
  return kr;
}

static int client(int allowed, pid_t pid, mach_vm_address_t at) {
  target_secret = at;
  mach_port_t task = 0x1234;
  CHECK(geteuid() == 501);
  CHECK(task_for_pid(mach_task_self(), getpid(), &task) == KERN_SUCCESS && task);
  CHECK(read_secret(task, (mach_vm_address_t)&secret) == KERN_SUCCESS);
  other_ports();
  kern_return_t kr = task_for_pid(mach_task_self(), pid, &task);
  if (allowed) {
    CHECK(kr == KERN_SUCCESS && read_secret(task, target_secret) == KERN_SUCCESS);
    CHECK(open_input() == KERN_SUCCESS);
    return 0;
  }
  CHECK(kr == KERN_FAILURE && task == MACH_PORT_NULL);
  // The name of a task is for everybody, and says nothing of its memory.
  CHECK(task_name_for_pid(mach_task_self(), pid, &task) == KERN_SUCCESS && task);
  CHECK(read_secret(task, target_secret) != KERN_SUCCESS);
  CHECK(open_input() == kIOReturnNotPermitted);
  return 0;
}

static void run(const char* program, const char* what, pid_t target) {
  part = program;
  char pid[16], at[32];
  snprintf(pid, sizeof pid, "%d", target);
  snprintf(at, sizeof at, "%p", (void*)&secret);  // the target is a fork, so it has it there too
  pid_t child = fork();
  CHECK(child >= 0);
  if (!child) {
    if (setgid(501) || setuid(501)) _exit(2);
    execl(program, program, what, pid, at, NULL);
    fprintf(stderr, "taskrights: %s: %s\n", program, strerror(errno));
    _exit(3);
  }
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  printf("%s: %s\n", program, what);
}

static int copy(const char* from, const char* to) {
  static char buffer[1 << 16];
  int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  ssize_t n = -1;
  if (in >= 0 && out >= 0)
    while ((n = read(in, buffer, sizeof buffer)) > 0 && write(out, buffer, (size_t)n) == n) {}
  close(in);
  close(out);
  return n == 0;
}

int main(int argc, char** argv) {
  if (argc == 4) {
    part = argv[0];
    return client(!strcmp(argv[1], "allowed"), atoi(argv[2]), strtoull(argv[3], NULL, 16));
  }
  CHECK(geteuid() == 0);
  target_secret = (mach_vm_address_t)&secret;
  pid_t target = fork();
  CHECK(target >= 0);
  if (!target)
    for (;;) pause();
  mach_port_t task = MACH_PORT_NULL;
  CHECK(task_for_pid(mach_task_self(), target, &task) == KERN_SUCCESS && read_secret(task, target_secret) == KERN_SUCCESS);
  other_ports();
  CHECK(open_input() == KERN_SUCCESS);

  char entitled[1024];
  snprintf(entitled, sizeof entitled, "%s-entitled", argv[0]);
  run(argv[0], "refused", target);
  run(entitled, "allowed", target);
  static const char kDir[] = "/private/var/containers/Bundle/Application/taskrights";
  static const char kApp[] = "/private/var/containers/Bundle/Application/taskrights/taskrights.app";
  static const char kProgram[] = "/private/var/containers/Bundle/Application/taskrights/taskrights.app/taskrights";
  mkdir("/private/var/containers/Bundle", 0755);
  mkdir("/private/var/containers/Bundle/Application", 0755);
  mkdir(kDir, 0755);
  mkdir(kApp, 0755);
  CHECK(copy(entitled, kProgram));
  run(kProgram, "refused", target);
  unlink(kProgram);
  rmdir(kApp);
  rmdir(kDir);
  kill(target, SIGKILL);
  waitpid(target, NULL, 0);
  puts("done");
  return 0;
}
