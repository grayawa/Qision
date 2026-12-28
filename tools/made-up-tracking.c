// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: a headset that is none. Joins the panel link of an ikernel that draws for two eyes (--vision-eyes) and sends made-up tracking
// (guest/vision/tracking-test/made_up.h) for as long as visionOS asks for a kind of it, to test the way through arkitd
// to an app without a wearer. The test app makes the same hands again and says how far off it got them.
//   cc -O2 -o build/host/made-up-tracking tools/made-up-tracking.c -lm
//   build/host/made-up-tracking [PORT [SECONDS [RATE]]]     27042, until stopped, 90
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../guest/vision/tracking-test/made_up.h"

enum { kWant = 0x57545849 /* 'IXTW' */, kNow = 0x4e485849 /* 'IXHN' */, kNowBeat = 5000000 /* ns */ };

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
// Where the made-up path is at a moment of now_ns. It goes by the time of day, which is the same for whoever compares:
// visionOS's clock begins with its start.
static double path_time(uint64_t ns) {
  static int64_t between;
  if (!between) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    between = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec - (int64_t)now_ns();
  }
  const int64_t day = (int64_t)ns + between, round = (int64_t)kMadeUpSeconds * 1000000000;
  return (double)(day % round) / 1e9;
}
static int join(int port) {
  struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  // Otherwise TCP holds small records back and sends them in bunches.
  const int now = 1;
  if (fd >= 0) setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &now, sizeof now);
  if (fd >= 0 && !connect(fd, (struct sockaddr*)&to, sizeof to)) return fd;
  close(fd);
  return -1;
}

static int send_now(int fd) {
  struct {
    uint32_t magic, flags;
    uint64_t time_ns;
    uint32_t room;
    float head[13];
  } m = {.magic = kNow, .flags = 0x3f, .time_ns = now_ns(), .room = 1};
  _Static_assert(sizeof m == 72, "'IXHN'");
  made_up_moving_head(path_time(m.time_ns), m.head);
  return send(fd, &m, sizeof m, 0) == sizeof m;
}

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  setvbuf(stdout, NULL, _IOLBF, 0);
  const int port = argc > 1 ? atoi(argv[1]) : 27042, seconds = argc > 2 ? atoi(argv[2]) : 0, rate = argc > 3 ? atoi(argv[3]) : 90;
  const uint64_t end = seconds ? now_ns() + (uint64_t)seconds * 1000000000u : UINT64_MAX, beat = 1000000000u / (uint64_t)(rate > 0 ? rate : 90);
  uint32_t number = 0;
  while (now_ns() < end) {
    const int fd = join(port);
    if (fd < 0) {
      sleep(1);
      continue;
    }
    const uint32_t says[5] = {kWant, kIdtrVersion};
    uint32_t kinds = 0, sent = 0;
    uint8_t in[65536], word[16];
    size_t have = 0;
    uint64_t next = now_ns(), next_now = next;
    int open = send(fd, says, sizeof says, 0) == sizeof says;
    puts("joined");
    while (open && now_ns() < end) {
      // What comes besides 'IXTW' is of no interest. It is looked for in the bytes, whatever they belong to.
      struct pollfd p = {fd, POLLIN, 0};
      const uint64_t first = kinds & kIdtrNow && next_now < next ? next_now : next;
      const int64_t left = (int64_t)(first - now_ns());
      if (poll(&p, 1, kinds ? (left > 0 ? (int)(left / 1000000) : 0) : 100) > 0) {
        const ssize_t n = recv(fd, in, sizeof in, 0);
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
          if (have < 4 && in[i] != ((const uint8_t*)"IXTW")[have]) have = in[i] == 'I';
          else word[have++] = in[i], word[0] = 'I';
          if (have < sizeof word) continue;
          have = 0;
          uint32_t w[4];
          memcpy(w, word, sizeof w);
          if (w[2] != kIdtrVersion || w[1] > 15 || w[1] == kinds) continue;
          kinds = w[1];
          printf("wanted:%s%s%s%s%s (%u sent so far)\n", kinds & kIdtrHead ? " head" : "", kinds & kIdtrHands ? " hands" : "",
                 kinds & kIdtrGaze ? " gaze" : "", kinds & kIdtrNow ? " the head now" : "",
                 kinds ? "" : " nothing", sent);
          next = next_now = now_ns();
        }
      }
      if (sent && kinds & kIdtrNow && now_ns() >= next_now) {  // a record comes first
        open = send_now(fd);
        next_now += kNowBeat;
        if (now_ns() > next_now + 4 * kNowBeat) next_now = now_ns();
      }
      if (!open || !kinds || now_ns() < next) continue;
      IdtrRecord r;
      // For a moment to come, as a headset's are.
      const uint64_t at = now_ns() + 25000000u;
      made_up_record(path_time(at), kinds & ~(uint32_t)kIdtrNow, &r);
      r.number = ++number, r.time_ns = at, r.made_ns = now_ns();
      open = send(fd, &r, sizeof r, 0) == sizeof r;
      ++sent;
      next += beat;
      if (now_ns() > next + 4 * beat) next = now_ns();
    }
    printf("left after %u records\n", sent);
    close(fd);
    sleep(1);
  }
  return 0;
}
