// SPDX-License-Identifier: GPL-3.0-or-later
// Local, isolated display link: a parent panel and a child host. No Android window.
#include "../../gpu/host/display_socket.hpp"
#include "../../kernel/display_link.h"
#include "../../kernel/display_listen.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/wait.h>

using display_socket::connect_parent;
using display_socket::direct_parent;

static int listen_at(const char* name) {
  int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  assert(fd >= 0);
  sockaddr_un sa = {};
  sa.sun_family = AF_UNIX;
  memcpy(sa.sun_path + 1, name, strlen(name));
  assert(bind(fd, reinterpret_cast<sockaddr*>(&sa), offsetof(sockaddr_un, sun_path) + 1 + strlen(name)) == 0);
  assert(listen(fd, 1) == 0);
  return fd;
}

static void transfer(int fd, DisplayPacket packet, int fence) {
  iovec data = {&packet, sizeof packet};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
  msghdr msg = {};
  msg.msg_iov = &data;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof control;
  auto* c = CMSG_FIRSTHDR(&msg);
  c->cmsg_level = SOL_SOCKET;
  c->cmsg_type = SCM_RIGHTS;
  c->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(c), &fence, sizeof fence);
  assert(sendmsg(fd, &msg, MSG_NOSIGNAL) == sizeof packet);
}

static int receive(int fd, DisplayPacket expected) {
  DisplayPacket packet = {};
  iovec data = {&packet, sizeof packet};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
  msghdr msg = {};
  msg.msg_iov = &data;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof control;
  assert(recvmsg(fd, &msg, MSG_CMSG_CLOEXEC) == sizeof packet);
  assert(!memcmp(&packet, &expected, sizeof packet) && !(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)));
  auto* c = CMSG_FIRSTHDR(&msg);
  assert(c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(int)));
  assert(!CMSG_NXTHDR(&msg, c));
  int fence;
  memcpy(&fence, CMSG_DATA(c), sizeof fence);
  return fence;
}

// Pision: two installed copies, or Pision and iDroid, at the same time. A name of the abstract namespace is every
// app's: with one name for all, the second copy could not listen and its system ran without a picture.
// `own`: the user this copy is of. It listens, is there until the other one listens too, and has a host of its own.
static void copy(unsigned own, bool become, int ready, int go) {
  if (become) assert(setgid(own) == 0 && setuid(own) == 0 && getuid() == own);
  int why = 0;
  const int server = display_link_listen(own, 0, &why);
  assert(server >= 0);
  char b = 1;
  assert(write(ready, &b, 1) == 1 && read(go, &b, 1) == 1);
  const pid_t host = fork();
  assert(host >= 0);
  if (!host) {
    close(server);
    char name[kDisplayLinkName];
    assert(display_link_name(name, become ? getuid() : own) < kDisplayLinkName);
    const auto link = connect_parent(getppid(), name);
    assert(link.fd >= 0 && !link.retry);
    const DisplayPacket p = {kDisplayFrame, own, 0, 0, 0};
    assert(send(link.fd, &p, sizeof p, 0) == sizeof p);
    _exit(0);
  }
  const int fd = accept(server, nullptr, nullptr);
  DisplayPacket p = {};
  assert(fd >= 0 && recv(fd, &p, sizeof p, 0) == sizeof p && p.magic == kDisplayFrame && p.a == own);
  int status = 0;
  assert(waitpid(host, &status, 0) == host && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  _exit(0);
}

static void side_by_side(unsigned one, unsigned other, bool become) {
  char a[kDisplayLinkName], b[kDisplayLinkName];
  assert(display_link_name(a, one) > 0 && display_link_name(b, other) > 0 && strcmp(a, b));
  const int idroid = listen_at("idroid-display");  // iDroid's own: one name for all
  int ready[2], go[2];
  assert(pipe(ready) == 0 && pipe(go) == 0);
  pid_t pids[2];
  for (int i = 0; i < 2; ++i) {
    pids[i] = fork();
    assert(pids[i] >= 0);
    if (!pids[i]) close(idroid), close(ready[0]), close(go[1]), copy(i ? other : one, become, ready[1], go[0]);
  }
  close(ready[1]), close(go[0]);
  char c;
  assert(read(ready[0], &c, 1) == 1 && read(ready[0], &c, 1) == 1);  // both listen, at the same time
  assert(write(go[1], "..", 2) == 2);
  for (pid_t pid : pids) {
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }
  close(ready[0]), close(go[1]), close(idroid);
}

// The same app twice: the second waits as long as it was told to, says why, and has the name once the first is gone.
static void taken() {
  using clock = std::chrono::steady_clock;
  const unsigned own = 900000000u + static_cast<unsigned>(getpid());
  int why = 0;
  const int first = display_link_listen(own, 0, &why);
  assert(first >= 0);
  const auto began = clock::now();
  assert(display_link_listen(own, 200, &why) < 0 && why == EADDRINUSE);
  const auto waited = clock::now() - began;
  assert(waited >= std::chrono::milliseconds(190) && waited < std::chrono::seconds(2));
  const pid_t pid = fork();
  assert(pid >= 0);
  if (!pid) {
    usleep(300000);  // the earlier process, about to be gone
    _exit(0);
  }
  close(first);
  const int second = display_link_listen(own, 3000, &why);
  assert(second >= 0);
  close(second);
  assert(waitpid(pid, nullptr, 0) == pid);
}

int main() {
  alarm(20);
  taken();
  const unsigned some = 800000000u + static_cast<unsigned>(getpid());
  side_by_side(some, some + 1, false);
  if (geteuid() == 0) side_by_side(10163, 10164, true);  // two apps' users, really
  else puts("display socket: not root, so no two real users");
  const char* relay = "/app/libidroidrelay.so";
  assert(!direct_parent(nullptr, relay) && !direct_parent("0", relay));
  assert(!direct_parent("01", relay) && !direct_parent("1", "libidroidrelay.so"));
  assert(!direct_parent("1", "run-as package relay") && !direct_parent("1", "/bin/sh /libidroidrelay.so"));
  char name[80];
  snprintf(name, sizeof name, "display-test-%d", getpid());
  const int server = listen_at(name);
  const pid_t pid = fork();
  assert(pid >= 0);
  if (!pid) {
    close(server);
    const pid_t owner = direct_parent("1", relay);
    assert(owner == getppid());
    // Disabling the opt-in must still select the relay with a matching listener.
    const auto disabled = connect_parent(direct_parent("0", relay), name);
    assert(disabled.fd == -1 && !disabled.retry);
    const auto retired = connect_parent(getpid(), name);
    assert(retired.fd == -1 && !retired.retry);  // Original parent gone: legacy relay.

    // Resource pressure during setup must not select a different transport.
    // Limit just this child, restoring the soft limit before testing recovery.
    struct rlimit saved;
    assert(getrlimit(RLIMIT_NOFILE, &saved) == 0);
    const struct rlimit limited = {0, saved.rlim_max};
    assert(setrlimit(RLIMIT_NOFILE, &limited) == 0);
    const auto unavailable = connect_parent(owner, name);
    assert(setrlimit(RLIMIT_NOFILE, &saved) == 0);
    assert(unavailable.fd == -1 && unavailable.retry);
    char too_long[sizeof(sockaddr_un::sun_path) + 1];
    memset(too_long, 'x', sizeof too_long - 1);
    too_long[sizeof too_long - 1] = 0;
    assert(connect_parent(owner, too_long).retry);

    // A different process with the right UID must get neither frames nor a relay fallback.
    char other[80];
    snprintf(other, sizeof other, "display-other-%d", getpid());
    assert(connect_parent(owner, other).retry);  // No listener yet.
    const int sibling = listen_at(other);
    const auto wrong = connect_parent(owner, other);
    assert(wrong.fd == -1 && wrong.retry);
    int rejected = accept(sibling, nullptr, nullptr);
    char b;
    assert(rejected >= 0 && recv(rejected, &b, 1, 0) == 0);
    close(rejected);
    close(sibling);

    for (unsigned i = 1; i <= 2; ++i) {
      auto link = connect_parent(owner, name);
      assert(link.fd >= 0 && !link.retry && (fcntl(link.fd, F_GETFD) & FD_CLOEXEC));
      assert(!(fcntl(link.fd, F_GETFL) & O_NONBLOCK));
      int fence = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
      assert(fence >= 0);
      transfer(link.fd, {kDisplayFrame, 1, 2, i, kDisplayAcquireFence | kDisplayReleaseFences}, fence);
      close(fence);
      int released = receive(link.fd, {kDisplayReleased, i, kDisplayReleaseFence, 0, 0});
      assert(eventfd_write(released, i) == 0);
      close(released);
      assert(recv(link.fd, &b, 1, 0) == 0);
      close(link.fd);
    }
    const auto rollback = connect_parent(direct_parent(nullptr, relay), name);
    assert(rollback.fd == -1 && !rollback.retry);
    _exit(0);
  }
  for (unsigned i = 1; i <= 2; ++i) {
    int fd = accept(server, nullptr, nullptr);
    assert(fd >= 0);
    int acquired = receive(fd, {kDisplayFrame, 1, 2, i, kDisplayAcquireFence | kDisplayReleaseFences});
    eventfd_t value;
    assert(eventfd_read(acquired, &value) < 0 && errno == EAGAIN);
    close(acquired);
    int release = eventfd(0, EFD_CLOEXEC);
    transfer(fd, {kDisplayReleased, i, kDisplayReleaseFence, 0, 0}, release);
    assert(eventfd_read(release, &value) == 0 && value == i);
    close(release);
    close(fd);
  }
  close(server);
  int status = 0;
  assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  puts("display socket: ok");
}
