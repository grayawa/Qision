// SPDX-License-Identifier: GPL-3.0-or-later
// Plays a look, a pinch or a drag on the device where ikernel runs (tools/panel.py brings it there):
//   panel-play PORT    reads "MS HEX" lines to their end, then sends each record to the panel link at its time from here.
//                      A line without HEX is only waited for.
// It ends with 0 once ikernel has taken them all, and with 1 if one went out so late that a pinch would not count.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { kRecords = 20000, kBytes = 88 };
struct Record {
  double ms;
  int size;
  uint8_t bytes[kBytes];
};
static struct Record g_records[kRecords];

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int fail(const char* what) {
  fprintf(stderr, "panel-play: %s\n", what);
  return 1;
}

// Reads what ikernel sends (its pictures, which nobody wants here) until `end`, or until it closes: 1.
static int drain(int s, double end) {
  static uint8_t b[1 << 18];
  for (;;) {
    const double left = end - now_ms();
    if (left <= 0) return 0;
    if (left < 1) {
      usleep((useconds_t)(left * 1000));
      return 0;
    }
    struct pollfd p = {.fd = s, .events = POLLIN};
    if (poll(&p, 1, (int)left) <= 0) continue;
    const ssize_t n = recv(s, b, sizeof b, 0);
    if (n == 0 || (n < 0 && errno != EINTR)) return 1;
  }
}

int main(int argc, char** argv) {
  if (argc != 2) return fail("PORT");
  signal(SIGPIPE, SIG_IGN);
  int count = 0;
  char line[2 * kBytes + 64], hex[2 * kBytes + 1];
  while (fgets(line, sizeof line, stdin)) {
    if (count == kRecords) return fail("too many records");
    struct Record* r = &g_records[count++];
    hex[0] = 0;
    if (sscanf(line, "%lf %176s", &r->ms, hex) < 1) return fail("not a record");
    for (; hex[2 * r->size]; ++r->size) {
      unsigned byte;
      if (sscanf(hex + 2 * r->size, "%2x", &byte) != 1) return fail("not a record");
      r->bytes[r->size] = (uint8_t)byte;
    }
  }
  const int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(argv[1])), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  if (connect(s, (struct sockaddr*)&a, sizeof a)) return fail("nobody serves the panel link");
  const double begin = now_ms();
  double late = 0;
  int sent = 0;
  for (int i = 0; i < count; ++i) {
    const struct Record* r = &g_records[i];
    if (drain(s, begin + r->ms)) return fail("ikernel closed the panel link");
    if (!r->size) continue;
    if (send(s, r->bytes, (size_t)r->size, 0) != r->size) return fail("ikernel closed the panel link");
    const double by = now_ms() - begin - r->ms;
    if (by > late) late = by;
    ++sent;
  }
  // ikernel closes the link once it has read to the end of it.
  shutdown(s, SHUT_WR);
  const double end = now_ms();
  if (!drain(s, end + 5000)) return fail("ikernel did not take all of it");
  // visionOS's natural input takes a pinch that was held up for 0.2 s, and none from 0.35 s on (docs/vision/tracking.md).
  if (late > 250) return fprintf(stderr, "panel-play: held up for %.0f ms on the device itself\n", late), 1;
  printf("%d records played on the device in %.2f s, at most %.0f ms late\n", sent, (end - begin) / 1000, late);
  return 0;
}
