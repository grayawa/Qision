// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: who may look up arkitd's services on visionOS, by the question launchd asks the Sandbox policy for each
// lookup (kernel/vision_services.h). On other systems nobody is refused. The same program runs in each part:
//   servicerights                       as root: starts the parts below
//   servicerights free                  as mobile, in no sandbox
//   servicerights sandboxed             as mobile, in one, with no exception
//   servicerights-entitled excepted     the same with an exception for the gaze service (servicerights.entitlements)
//   …/servicerights.app/servicerights installed   the entitled one again, where installed apps are
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "servicerights:%d: %s: %s failed\n", __LINE__, part, #x); exit(1); } } while (0)
#define ARKIT "com.apple.arkit.service."

int sandbox_check(pid_t pid, const char* operation, int type, ...);
int sandbox_init(const char* profile, uint64_t flags, char** errorbuf);

static const char* part = "root";
static int vision;

// launchd's own filter for a service's name is 6 in this firmware; 2 is the one in the open interface.
static int may(const char* service) {
  const int by_name = sandbox_check(getpid(), "mach-lookup", 2, service), as_launchd = sandbox_check(getpid(), "mach-lookup", 6, service);
  CHECK(by_name == as_launchd);
  return by_name == 0;
}

static void ask(int gaze, int enrollment) {
  const int firmware = strcmp(part, "installed") != 0;
  CHECK(may("com.apple.realitysystemsupport.hid_server_backboard") == (firmware || !vision));
  CHECK(may("com.apple.polaris.systemgraph") == (firmware || !vision));
  CHECK(may(ARKIT "gazeTracking") == (gaze || !vision));
  CHECK(may(ARKIT "gazeEnrollment") == (enrollment || !vision));
  CHECK(may(ARKIT "gazeCoaching") == (enrollment || !vision));
  CHECK(may(ARKIT "gazeTracking2") == (enrollment || !vision));  // one that nobody knows is no public one
  CHECK(may(ARKIT "authorization") && may(ARKIT "worldTracking") && may(ARKIT "handTracking"));
  CHECK(may("com.apple.cfprefsd.daemon"));  // no service of arkitd's
}

static void run(const char* program, const char* what) {
  part = what;
  pid_t child = fork();
  CHECK(child >= 0);
  if (!child) {
    if (setgid(501) || setuid(501)) _exit(2);
    execl(program, program, what, NULL);
    fprintf(stderr, "servicerights: %s: %s\n", program, strerror(errno));
    _exit(3);
  }
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  printf("%s: ok\n", what);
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
  char product[64] = "";
  size_t size = sizeof product;
  CHECK(sysctlbyname("hw.product", product, &size, NULL, 0) == 0);
  vision = !strncmp(product, "RealityDevice", 13);
  if (argc == 2) {
    part = argv[1];
    CHECK(geteuid() == 501);
    if (!strcmp(part, "sandboxed") || !strcmp(part, "excepted")) {
      char* error = NULL;
      sandbox_init("pure-computation", 1 /* a named profile */, &error);
      CHECK(sandbox_check(getpid(), NULL, 0));
    }
    const int free = !strcmp(part, "free");
    ask(free || !strcmp(part, "excepted"), free);
    return 0;
  }
  CHECK(geteuid() == 0);
  ask(1, 1);
  char entitled[1024];
  snprintf(entitled, sizeof entitled, "%s-entitled", argv[0]);
  run(argv[0], "free");
  run(argv[0], "sandboxed");
  run(entitled, "excepted");
  static const char kDir[] = "/private/var/containers/Bundle/Application/servicerights";
  static const char kApp[] = "/private/var/containers/Bundle/Application/servicerights/servicerights.app";
  static const char kProgram[] = "/private/var/containers/Bundle/Application/servicerights/servicerights.app/servicerights";
  mkdir("/private/var/containers/Bundle", 0755);
  mkdir("/private/var/containers/Bundle/Application", 0755);
  mkdir(kDir, 0755);
  mkdir(kApp, 0755);
  CHECK(copy(entitled, kProgram));
  run(kProgram, "installed");
  unlink(kProgram);
  rmdir(kApp);
  rmdir(kDir);
  puts("done");
  return 0;
}
