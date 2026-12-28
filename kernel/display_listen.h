// SPDX-License-Identifier: GPL-3.0-or-later

// The app's end of the display link's name (display_link.h), apart from what is Android's, so that
// tests/host/displaysockettest.cpp runs it on any Linux.
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "display_link.h"

// The socket at which the app of user `uid` listens for its host, or -1 with errno in *why. A name that is in use is
// tried again for `patience_ms`.
static inline int display_link_listen(unsigned uid, int patience_ms, int* why) {
  char name[kDisplayLinkName];
  const size_t n = (size_t)display_link_name(name, uid);
  struct sockaddr_un sa;
  memset(&sa, 0, sizeof sa);
  sa.sun_family = AF_UNIX;
  memcpy(sa.sun_path + 1, name, n);
  const socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    *why = errno;
    return -1;
  }
  const struct timespec pause = {0, 50 * 1000000};
  for (int waited = 0;; waited += 50) {
    if (bind(fd, (const struct sockaddr*)&sa, length) == 0) break;
    if (errno == EADDRINUSE && waited < patience_ms) {
      nanosleep(&pause, NULL);
      continue;
    }
    *why = errno;
    close(fd);
    return -1;
  }
  if (listen(fd, 1) == 0) return fd;
  *why = errno;
  close(fd);
  return -1;
}
