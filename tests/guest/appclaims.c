// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: what a program's signature claims, as others are told of it (kernel/vision_claims.h). On visionOS a program
// that is none of the firmware's keeps its claims except the ones to Apple's own rights; everywhere else, and for every
// program of the firmware, the signature is told as it is. The program looks at itself, from four places:
//   appclaims                                        where programs of the firmware are
//   …/Bundle/Application/appclaims/appclaims.app/…   where installed apps are
//   /private/var/mobile/Documents/…                  where an app can write a program, and become it
//   …/Bundle/Application/UUID/…                      an app of the firmware's there, which fwprep lists as one
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "appclaims:%d: %s: %s failed\n", __LINE__, part, #x); exit(1); } } while (0)

int csops(pid_t pid, unsigned int ops, void* at, size_t size);
xpc_object_t xpc_copy_entitlements_for_self(void);

static const char* part = "firmware";

static int has(const uint8_t* blob, size_t len, const char* name) { return memmem(blob, len, name, strlen(name)) != NULL; }

static void look(int private_ones) {
  static const char* const kPrivate[] = {"com.apple.private.arkit.authorization", "com.apple.private.hid.client.service-protected",
                                         "com.apple.security.exception.mach-lookup.global-name"};
  static const char* const kOthers[] = {"application-identifier", "com.apple.developer.example",
                                        "com.apple.security.application-groups", "zz.last"};
  // The two forms, XML and DER, as Security reads them.
  for (int form = 0; form < 2; ++form) {
    static uint8_t blob[1 << 14];
    memset(blob, 0, sizeof blob);
    CHECK(csops(getpid(), form ? 16 : 7, blob, sizeof blob) == 0);
    const size_t len = (size_t)blob[4] << 24 | (size_t)blob[5] << 16 | (size_t)blob[6] << 8 | blob[7];
    CHECK(len > 8 && len <= sizeof blob);
    for (int i = 0; i < 3; ++i) CHECK(has(blob, len, kPrivate[i]) == private_ones);
    for (int i = 0; i < 4; ++i) CHECK(has(blob, len, kOthers[i]));
  }
  // The same through libxpc, whose parser takes a form only if it is whole.
  xpc_object_t all = xpc_copy_entitlements_for_self();
  CHECK(all && xpc_get_type(all) == XPC_TYPE_DICTIONARY);
  for (int i = 0; i < 3; ++i) CHECK((xpc_dictionary_get_value(all, kPrivate[i]) != NULL) == private_ones);
  for (int i = 0; i < 4; ++i) CHECK(xpc_dictionary_get_value(all, kOthers[i]));
  CHECK(xpc_dictionary_get_count(all) == (private_ones ? 7u : 4u));
  xpc_object_t two = xpc_dictionary_get_value(all, "com.apple.developer.example");
  CHECK(xpc_get_type(two) == XPC_TYPE_ARRAY && xpc_array_get_count(two) == 2 && !strcmp(xpc_array_get_string(two, 1), "two"));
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

static void run(const char* self, const char* dir, const char* what) {
  part = what;
  char path[1024], at[1024];
  snprintf(at, sizeof at, "%s", dir);
  for (char* p = at + 1; (p = strchr(p, '/')); ++p) *p = 0, mkdir(at, 0755), *p = '/';
  mkdir(at, 0755);
  snprintf(path, sizeof path, "%s/appclaims", dir);
  CHECK(copy(self, path));
  pid_t child = fork();
  CHECK(child >= 0);
  if (!child) {
    if (setgid(501) || setuid(501)) _exit(2);
    execl(path, path, what, NULL);
    _exit(3);
  }
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  unlink(path);
  rmdir(dir);
  printf("%s: ok\n", what);
}

// fwprep's list of the containers with the firmware's apps, with one more line; back to what it was with none.
static void list(const char* uuid) {
  static const char kList[] = "/System/Library/Caches/idroid/firmware-apps";
  static char was[1 << 14];
  static ssize_t had = -2;  // -1: there was none
  if (had == -2) {
    const int fd = open(kList, O_RDONLY);
    had = fd < 0 ? -1 : read(fd, was, sizeof was);
    close(fd);
  }
  if (!uuid && had < 0) {
    unlink(kList);
    return;
  }
  mkdir("/System/Library/Caches/idroid", 0755);
  FILE* f = fopen(kList, "w");
  CHECK(f);
  if (had > 0) fwrite(was, 1, (size_t)had, f);
  if (uuid) fprintf(f, "%s\n", uuid);
  fclose(f);
}

int main(int argc, char** argv) {
  char product[64] = "";
  size_t size = sizeof product;
  CHECK(sysctlbyname("hw.product", product, &size, NULL, 0) == 0);
  const int vision = !strncmp(product, "RealityDevice", 13);
  if (argc == 2) {
    part = argv[1];
    look(!vision || !strcmp(part, "listed"));
    return 0;
  }
  look(1);
  run(argv[0], "/private/var/containers/Bundle/Application/appclaims/appclaims.app", "installed");
  run(argv[0], "/private/var/mobile/Documents/appclaims", "written");
  static const char kUuid[] = "00000000-0000-4000-8000-00000000A991";
  char app[256];
  snprintf(app, sizeof app, "/private/var/containers/Bundle/Application/%s", kUuid);
  run(argv[0], app, "unlisted");
  list(kUuid);
  run(argv[0], app, "listed");
  list(NULL);
  run(argv[0], app, "unlisted");
  puts("done");
  return 0;
}
