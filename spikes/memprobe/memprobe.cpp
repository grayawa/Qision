// SPDX-License-Identifier: GPL-3.0-or-later

// memprobe: can one piece of memory serve a guest program's processor and the host's GPU at
// once on this device? Today a picture a guest draws into lies twice in memory: once in the
// guest's own (a memfd) and once in the GPU's (a Vulkan image), and is copied between them.
// The probe measures the two ways Android offers to memory both can use, a buffer of
// /dev/dma_heap/system and an AHardwareBuffer (BLOB and RGBA8), inside an app's own process:
//
//   opens   which heaps this process may open
//   cpu     how fast the processor writes and reads each kind of memory
//   types   Vulkan's memory types and the processor's speed in each
//   buffer  a dma-buf and a BLOB brought into Vulkan as a buffer: what a flush costs, and
//           whether one side sees what the other wrote without one
//   image   a linear image laid over a dma-buf, an image of an AHardwareBuffer: the same
//   place   several linear images at places inside one dma-buf
//   stride  the row length the system gives an AHardwareBuffer picture
//   draw    drawing into and sampling from those images, against an ordinary image
//   alloc   time and memory of 60 allocations of a window's size, of each kind
//
// And one question that has nothing to do with pictures, asked here because it needs the
// same thing, an app's own process on the device:
//
//   thp     a file's text mapped by 2 MiB entries, which need no page tables
//
// Build and run: spikes/memprobe/build.sh (an APK run by "am instrument"; see there).
// On Linux (build.sh dry) the same file runs against a software Vulkan, without the
// AHardwareBuffer parts: that checks the program, it measures nothing.
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <jni.h>
#else
#include <linux/udmabuf.h>
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {

// One window's picture: 2048 x 1536 RGBA8 is 12 MiB.
constexpr uint32_t kW = 2048, kH = 1536;
constexpr size_t kLen = static_cast<size_t>(kW) * kH * 4;
constexpr int kMany = 60;

const uint32_t kFullVert[] =
#include "full.vert.inc"
    ;
const uint32_t kTexFrag[] =
#include "tex.frag.inc"
    ;

std::string g_out;
FILE* g_file;
std::string g_what;

__attribute__((format(printf, 1, 2))) void say(const char* fmt, ...) {
  char line[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  g_out += line;
  g_out += '\n';
  if (g_file) {
    fputs(line, g_file);
    fputc('\n', g_file);
    fflush(g_file);
  }
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "memprobe", "%s", line);
#else
  puts(line);
  fflush(stdout);
#endif
}

bool wanted(const char* section) {
  if (g_what == "all") return true;
  std::string list = "," + g_what + ",";
  return list.find("," + std::string(section) + ",") != std::string::npos;
}

double now_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

// Runs f n times: the shortest and the middle time, in ms.
template <class F>
void timed(int n, F f, double* best, double* middle) {
  std::vector<double> t;
  for (int i = 0; i < n; i++) {
    double a = now_ms();
    f();
    t.push_back(now_ms() - a);
  }
  std::sort(t.begin(), t.end());
  *best = t.front();
  *middle = t[t.size() / 2];
}

double mib_s(size_t len, double ms) {
  return ms > 0 ? static_cast<double>(len) / 1048576.0 / (ms / 1e3) : 0;
}

// ---- memory readings -------------------------------------------------------------------

typedef std::vector<std::pair<std::string, long>> Lines;

Lines read_kb(const char* path) {
  Lines out;
  FILE* f = fopen(path, "r");
  if (!f) return out;
  char line[256];
  while (fgets(line, sizeof line, f)) {
    char* colon = strchr(line, ':');
    if (!colon) continue;
    *colon = 0;
    out.emplace_back(line, strtol(colon + 1, nullptr, 10));
  }
  fclose(f);
  return out;
}

long kb_of(const Lines& lines, const char* key) {
  for (auto& l : lines)
    if (l.first == key) return l.second;
  return -1;
}

long number_in(const char* path) {
  FILE* f = fopen(path, "r");
  if (!f) return -1;
  long v = -1;
  if (fscanf(f, "%ld", &v) != 1) v = -1;
  fclose(f);
  return v;
}

struct Mem {
  Lines info;
  long available = -1, pss = -1, rss = -1;
  long dmabuf = -1;  // kB of dma-bufs this process holds, where the kernel counts them
};

Mem mem_now() {
  usleep(300 * 1000);  // freed pages and the kernel's counters settle
  Mem m;
  m.info = read_kb("/proc/meminfo");
  m.available = kb_of(m.info, "MemAvailable");
  Lines own = read_kb("/proc/self/smaps_rollup");
  m.pss = kb_of(own, "Pss");
  m.rss = kb_of(own, "Rss");
  long bytes = number_in("/proc/self/dmabuf_rss");
  m.dmabuf = bytes < 0 ? -1 : bytes / 1024;
  return m;
}

// The lines of /proc/meminfo that moved by 64 MiB or more, as "Name +123".
std::string moved(const Mem& a, const Mem& b) {
  std::string out;
  for (auto& l : b.info) {
    long before = kb_of(a.info, l.first.c_str());
    long d = l.second - before;
    if (before < 0 || labs(d) < 64 * 1024) continue;
    char one[96];
    snprintf(one, sizeof one, " %s %+ld", l.first.c_str(), d / 1024);
    out += one;
  }
  return out.empty() ? " none" : out;
}

// ---- plain memory ----------------------------------------------------------------------

uint8_t* anon(size_t len) {
  void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
}

uint8_t* map_fd(int fd, size_t len) {
  void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
}

int memfd(size_t len) {
  int fd = static_cast<int>(syscall(__NR_memfd_create, "memprobe", 3u /* CLOEXEC, ALLOW_SEALING */));
  if (fd >= 0 && ftruncate(fd, static_cast<off_t>(len)) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

int g_heap = -1;
#ifndef __ANDROID__
int g_udmabuf = -1;
#endif

// A dma-buf of the system heap. In the Linux dry run, where there is no heap: a udmabuf of
// a memfd, or the memfd itself.
int heap_alloc(size_t len) {
  if (g_heap >= 0) {
    dma_heap_allocation_data d = {};
    d.len = len;
    d.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(g_heap, DMA_HEAP_IOCTL_ALLOC, &d) < 0) return -1;
    return static_cast<int>(d.fd);
  }
#ifndef __ANDROID__
  int m = memfd(len);
  if (m < 0 || g_udmabuf < 0) return m;
  fcntl(m, F_ADD_SEALS, F_SEAL_SHRINK);
  udmabuf_create c = {};
  c.memfd = static_cast<uint32_t>(m);
  c.flags = UDMABUF_FLAGS_CLOEXEC;
  c.size = len;
  int d = ioctl(g_udmabuf, UDMABUF_CREATE, &c);
  close(m);
  return d;
#else
  errno = ENODEV;
  return -1;
#endif
}

// What the kernel says of a dma-buf descriptor: its exporter and size.
std::string fd_about(int fd) {
  char path[64], line[256], link[128] = "";
  std::string out;
  snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
  ssize_t n = readlink(path, link, sizeof link - 1);
  if (n > 0) {
    link[n] = 0;
    out += link;
  }
  snprintf(path, sizeof path, "/proc/self/fdinfo/%d", fd);
  FILE* f = fopen(path, "r");
  if (!f) return out;
  while (fgets(line, sizeof line, f)) {
    if (strncmp(line, "exp_name:", 9) && strncmp(line, "size:", 5) && strncmp(line, "name:", 5)) continue;
    line[strcspn(line, "\n")] = 0;
    for (char* c = line; *c; c++)
      if (*c == '\t') *c = ' ';
    out += ", ";
    out += line;
  }
  fclose(f);
  return out;
}

void dma_sync(int fd, bool start, bool write) {
  dma_buf_sync s = {};
  s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | (write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ);
  static bool told;
  if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &s) < 0 && !told) {
    told = true;
    say("  DMA_BUF_IOCTL_SYNC: %s", strerror(errno));
  }
}

// ---- patterns --------------------------------------------------------------------------

uint64_t g_seed = 1;

void fill(uint8_t* p, size_t n, uint64_t seed) {
  uint64_t* q = reinterpret_cast<uint64_t*>(p);
  uint64_t base = seed * 0x9E3779B97F4A7C15ull;
  for (size_t i = 0; i < n / 8; i++) q[i] = base + i;
}

// The 64-byte lines of p that do not hold the pattern.
size_t stale(const uint8_t* p, size_t n, uint64_t seed) {
  const uint64_t* q = reinterpret_cast<const uint64_t*>(p);
  uint64_t base = seed * 0x9E3779B97F4A7C15ull;
  size_t bad = 0;
  for (size_t line = 0; line < n / 64; line++) {
    bool ok = true;
    for (size_t i = line * 8; i < line * 8 + 8; i++) ok &= q[i] == base + i;
    bad += !ok;
  }
  return bad;
}

uint64_t touch(const uint8_t* p, size_t n) {
  uint64_t sum = 0;
  for (size_t i = 0; i < n; i += 64) sum += p[i];
  return sum;
}

uint8_t* g_hot;   // a picture's worth of ordinary memory holding a pattern
uint8_t* g_cold;  // and one to read into

void cpu_speed(const char* name, uint8_t* p, size_t len) {
  if (!p) {
    say("  %-44s no pointer", name);
    return;
  }
  double wb, wm, rb, rm;
  timed(5, [&] { memcpy(p, g_hot, len); }, &wb, &wm);
  timed(5, [&] { memcpy(g_cold, p, len); }, &rb, &rm);
  say("  %-44s write %6.0f MiB/s, read %6.0f MiB/s (best of 5 over %zu MiB)", name, mib_s(len, wb),
      mib_s(len, rb), len >> 20);
}

// ---- AHardwareBuffer -------------------------------------------------------------------

#ifdef __ANDROID__
AHardwareBuffer* ahb_blob(size_t len, int* error = nullptr) {
  AHardwareBuffer_Desc d = {};
  d.width = static_cast<uint32_t>(len);
  d.height = 1;
  d.layers = 1;
  d.format = AHARDWAREBUFFER_FORMAT_BLOB;
  d.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN |
            AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
  AHardwareBuffer* b = nullptr;
  int r = AHardwareBuffer_allocate(&d, &b);
  if (error) *error = r;
  return r == 0 ? b : nullptr;
}

const uint64_t kAhbCpu = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
const uint64_t kAhbGpu = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;

AHardwareBuffer* ahb_image(uint64_t usage, int* error = nullptr) {
  AHardwareBuffer_Desc d = {};
  d.width = kW;
  d.height = kH;
  d.layers = 1;
  d.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  d.usage = usage;
  AHardwareBuffer* b = nullptr;
  int r = AHardwareBuffer_allocate(&d, &b);
  if (error) *error = r;
  return r == 0 ? b : nullptr;
}

uint8_t* ahb_lock(AHardwareBuffer* b, bool write) {
  void* p = nullptr;
  int r = AHardwareBuffer_lock(
      b, write ? AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN : AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &p);
  static bool told;
  if (r != 0 && !told) {
    told = true;
    say("  AHardwareBuffer_lock: %d", r);
  }
  return r == 0 ? static_cast<uint8_t*>(p) : nullptr;
}

// The descriptors a buffer is made of, as they travel to another process: a program without
// Android's libraries (ikernel is static) gets no further than these.
int ahb_fds(AHardwareBuffer* b, int* fds, int max) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) return -1;
  int count = -1;
  if (AHardwareBuffer_sendHandleToUnixSocket(b, sv[0]) == 0) {
    char data[4096];
    char control[CMSG_SPACE(sizeof(int) * 16)];
    iovec iov = {data, sizeof data};
    msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    if (recvmsg(sv[1], &msg, MSG_CMSG_CLOEXEC) >= 0) {
      count = 0;
      for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
        int n = static_cast<int>((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < n; i++) {
          int fd;
          memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
          if (count < max) fds[count++] = fd;
          else close(fd);
        }
      }
    }
  }
  close(sv[0]);
  close(sv[1]);
  return count;
}
#endif

// The speeds are those of the fastest cores this process may run on (a process without a
// window is kept off some).
void pin() {
  char cpuset[128] = "?";
  FILE* f = fopen("/proc/self/cpuset", "r");
  if (f) {
    if (fgets(cpuset, sizeof cpuset, f)) cpuset[strcspn(cpuset, "\n")] = 0;
    fclose(f);
  }
  cpu_set_t may, set;
  CPU_ZERO(&may);
  CPU_ZERO(&set);
  sched_getaffinity(0, sizeof may, &may);
  long best = 0, top = 0;
  for (int cpu = 0; cpu < 32; cpu++) {
    char path[96];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    long khz = number_in(path);
    top = std::max(top, khz);
    if (khz <= 0 || !CPU_ISSET(cpu, &may)) continue;
    if (khz > best) {
      best = khz;
      CPU_ZERO(&set);
    }
    if (khz == best) CPU_SET(cpu, &set);
  }
  int r = best ? sched_setaffinity(0, sizeof set, &set) : -1;
  int error = errno;
  say("  cpuset %s, %d cores allowed; kept to its fastest (%ld kHz, the device's fastest %ld): %s; on cpu %d now",
      cpuset, CPU_COUNT(&may), best, top, r == 0 ? "yes" : best ? strerror(error) : "speeds not readable",
      sched_getcpu());
}

// ---- section: opens --------------------------------------------------------------------

void try_open(const char* path, int flags) {
  int fd = open(path, flags | O_CLOEXEC);
  say("  %-32s %s", path, fd >= 0 ? "opens" : strerror(errno));
  if (fd >= 0) close(fd);
}

void opens() {
  say("== opens (uid %d)", static_cast<int>(getuid()));
  FILE* f = fopen("/proc/self/attr/current", "r");
  if (f) {
    char label[256] = "";
    if (fgets(label, sizeof label, f)) say("  SELinux: %s", label);
    fclose(f);
  }
  DIR* d = opendir("/dev/dma_heap");
  if (!d) {
    say("  /dev/dma_heap: %s", strerror(errno));
  } else {
    while (dirent* e = readdir(d)) {
      if (e->d_name[0] == '.') continue;
      char path[300];
      snprintf(path, sizeof path, "/dev/dma_heap/%s", e->d_name);
      int fd = open(path, O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        say("  %-32s %s", path, strerror(errno));
        continue;
      }
      dma_heap_allocation_data a = {};
      a.len = 4096;
      a.fd_flags = O_RDWR | O_CLOEXEC;
      int r = ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &a);
      say("  %-32s opens, a page of it: %s", path, r < 0 ? strerror(errno) : "given");
      if (r >= 0) close(static_cast<int>(a.fd));
      close(fd);
    }
    closedir(d);
  }
  try_open("/dev/udmabuf", O_RDWR);
  try_open("/dev/ion", O_RDONLY);
  try_open("/dev/kgsl-3d0", O_RDWR);
  try_open("/proc/self/dmabuf_rss", O_RDONLY);
  try_open("/sys/kernel/dmabuf/buffers", O_RDONLY);
  try_open("/sys/class/kgsl/kgsl/page_alloc", O_RDONLY);
  g_heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
#ifndef __ANDROID__
  if (g_heap < 0) {
    g_udmabuf = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    say("  dry run: no system heap, %s stands in", g_udmabuf >= 0 ? "a udmabuf" : "a memfd");
  }
#endif
}

// ---- section: cpu ----------------------------------------------------------------------

void cpu() {
  say("== cpu: the processor's speed in each kind of memory");
  // Each kind is given back before the next: the probe never holds more than it measures.
  uint8_t* plain = anon(kLen);
  cpu_speed("anonymous memory", plain, kLen);
  if (plain) munmap(plain, kLen);
  int m = memfd(kLen);
  uint8_t* shared = m >= 0 ? map_fd(m, kLen) : nullptr;
  cpu_speed("memfd (guest memory today)", shared, kLen);
  if (shared) munmap(shared, kLen);
  if (m >= 0) close(m);
  double a = now_ms();
  int h = heap_alloc(kLen);
  double b = now_ms();
  if (h < 0) {
    say("  dma heap: no buffer: %s", strerror(errno));
  } else {
    uint8_t* p = map_fd(h, kLen);
    double c = now_ms();
    if (p) memset(p, 1, kLen);
    double e = now_ms();
    say("  dma heap buffer: %s; allocate %.2f ms, map %.2f ms, first write %.2f ms", fd_about(h).c_str(), b - a,
        c - b, e - c);
    cpu_speed("dma heap buffer, own mapping", p, kLen);
    // Does a sync cost anything while no device holds the buffer?
    double sb, sm;
    timed(9, [&] {
      dma_sync(h, true, true);
      dma_sync(h, false, true);
    }, &sb, &sm);
    say("  dma heap buffer, sync start + end with no device attached: %.3f ms (middle of 9)", sm);
    if (p) munmap(p, kLen);
    close(h);
  }
#ifdef __ANDROID__
  int error = 0;
  a = now_ms();
  AHardwareBuffer* blob = ahb_blob(kLen, &error);
  b = now_ms();
  if (!blob) {
    say("  AHardwareBuffer BLOB: not allocated: %d", error);
  } else {
    uint8_t* p = ahb_lock(blob, true);
    double c = now_ms();
    if (p) memset(p, 1, kLen);
    double e = now_ms();
    say("  AHardwareBuffer BLOB: allocate %.2f ms, lock %.2f ms, first write %.2f ms", b - a, c - b, e - c);
    cpu_speed("AHardwareBuffer BLOB, locked pointer", p, kLen);
    if (p) AHardwareBuffer_unlock(blob, nullptr);
    double lb, lm;
    timed(9, [&] {
      if (ahb_lock(blob, true)) AHardwareBuffer_unlock(blob, nullptr);
    }, &lb, &lm);
    say("  AHardwareBuffer BLOB, lock + unlock with no device attached: %.3f ms (middle of 9)", lm);
    int fds[16];
    int n = ahb_fds(blob, fds, 16);
    say("  AHardwareBuffer BLOB travels as %d descriptors", n);
    for (int i = 0; i < n; i++) say("    %d: %s", i, fd_about(fds[i]).c_str());
    if (n > 0) {
      uint8_t* raw = map_fd(fds[0], kLen);
      if (!raw) {
        say("    its first descriptor does not map: %s", strerror(errno));
      } else {
        uint8_t* q = ahb_lock(blob, true);
        bool same = false;
        if (q) {
          fill(q, 4096, 77);
          same = stale(raw, 4096, 77) == 0;
          fill(raw + 8192, 4096, 78);
          same = same && stale(q + 8192, 4096, 78) == 0;
          AHardwareBuffer_unlock(blob, nullptr);
        }
        say("    its first descriptor maps without Android's libraries: %s",
            same ? "the same memory" : "NOT the same memory");
        cpu_speed("AHardwareBuffer BLOB, descriptor mapped", raw, kLen);
        munmap(raw, kLen);
      }
    }
    for (int i = 0; i < n; i++) close(fds[i]);
    AHardwareBuffer_release(blob);
  }
#endif
}

// ---- Vulkan ----------------------------------------------------------------------------

struct Vk {
  VkInstance inst = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties mp = {};
  bool ext_fd = false, ext_dmabuf = false, ext_ahb = false;
  VkExternalMemoryHandleTypeFlagBits fd_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  PFN_vkGetMemoryFdPropertiesKHR fd_properties = nullptr;
#ifdef __ANDROID__
  PFN_vkGetAndroidHardwareBufferPropertiesANDROID ahb_properties = nullptr;
#endif
};

std::string flags_of(VkMemoryPropertyFlags f) {
  std::string s;
  if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) s += " device-local";
  if (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) s += " host-visible";
  if (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) s += " host-coherent";
  if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) s += " host-cached";
  if (f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) s += " lazy";
  if (f & VK_MEMORY_PROPERTY_PROTECTED_BIT) s += " protected";
  return s.empty() ? " (none)" : s;
}

bool vk_open(Vk& v) {
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "memprobe";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  const char* layer = "VK_LAYER_KHRONOS_validation";
  if (getenv("MEMPROBE_VALIDATE")) {
    ici.enabledLayerCount = 1;
    ici.ppEnabledLayerNames = &layer;
  }
  VkResult r = vkCreateInstance(&ici, nullptr, &v.inst);
  if (r != VK_SUCCESS) {
    say("  vkCreateInstance: %d", r);
    return false;
  }
  uint32_t n = 1;
  r = vkEnumeratePhysicalDevices(v.inst, &n, &v.phys);
  if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) {
    say("  no Vulkan device: %d", r);
    return false;
  }
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(v.phys, &props);
  say("  device: %s, Vulkan %u.%u.%u, driver 0x%x", props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
      VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion), props.driverVersion);
  uint32_t en = 0;
  vkEnumerateDeviceExtensionProperties(v.phys, nullptr, &en, nullptr);
  std::vector<VkExtensionProperties> ext(en);
  vkEnumerateDeviceExtensionProperties(v.phys, nullptr, &en, ext.data());
  auto has = [&](const char* name) {
    for (auto& e : ext)
      if (!strcmp(e.extensionName, name)) return true;
    return false;
  };
  std::vector<const char*> enable;
  auto want = [&](const char* name) {
    bool yes = has(name);
    say("  %-52s %s", name, yes ? "present" : "MISSING");
    if (yes) enable.push_back(name);
    return yes;
  };
  v.ext_fd = want("VK_KHR_external_memory_fd");
  v.ext_dmabuf = want("VK_EXT_external_memory_dma_buf") && v.ext_fd;
  v.ext_ahb = want("VK_ANDROID_external_memory_android_hardware_buffer");
  want("VK_EXT_queue_family_foreign");
  say("  %-52s %s", "VK_EXT_external_memory_host", has("VK_EXT_external_memory_host") ? "present" : "MISSING");
  say("  %-52s %s", "VK_EXT_host_image_copy", has("VK_EXT_host_image_copy") ? "present" : "MISSING");
  if (v.ext_dmabuf) v.fd_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(v.phys, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(v.phys, &qn, qf.data());
  v.family = UINT32_MAX;
  for (uint32_t i = 0; i < qn; i++)
    if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && v.family == UINT32_MAX) v.family = i;
  if (v.family == UINT32_MAX) {
    say("  no graphics queue");
    return false;
  }
  float priority = 1;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = v.family;
  qci.queueCount = 1;
  qci.pQueuePriorities = &priority;
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = static_cast<uint32_t>(enable.size());
  dci.ppEnabledExtensionNames = enable.data();
  r = vkCreateDevice(v.phys, &dci, nullptr, &v.dev);
  if (r != VK_SUCCESS) {
    say("  vkCreateDevice: %d", r);
    return false;
  }
  vkGetDeviceQueue(v.dev, v.family, 0, &v.queue);
  VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.queueFamilyIndex = v.family;
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  vkCreateCommandPool(v.dev, &pci, nullptr, &v.pool);
  VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  vkCreateFence(v.dev, &fci, nullptr, &v.fence);
  vkGetPhysicalDeviceMemoryProperties(v.phys, &v.mp);
  if (v.ext_fd)
    v.fd_properties =
        reinterpret_cast<PFN_vkGetMemoryFdPropertiesKHR>(vkGetDeviceProcAddr(v.dev, "vkGetMemoryFdPropertiesKHR"));
#ifdef __ANDROID__
  if (v.ext_ahb)
    v.ahb_properties = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
        vkGetDeviceProcAddr(v.dev, "vkGetAndroidHardwareBufferPropertiesANDROID"));
#endif
  return true;
}

int find_type(const Vk& v, uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < v.mp.memoryTypeCount; i++)
    if ((bits & (1u << i)) && (v.mp.memoryTypes[i].propertyFlags & want) == want) return static_cast<int>(i);
  return -1;
}

VkCommandBuffer cb_begin(Vk& v) {
  VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = v.pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cb = VK_NULL_HANDLE;
  vkAllocateCommandBuffers(v.dev, &ai, &cb);
  VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bi);
  return cb;
}

// Ends, submits and waits for the GPU to be done with it: the time from submit to done.
double cb_run(Vk& v, VkCommandBuffer cb) {
  vkEndCommandBuffer(cb);
  VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  double a = now_ms();
  VkResult r = vkQueueSubmit(v.queue, 1, &si, v.fence);
  if (r == VK_SUCCESS) r = vkWaitForFences(v.dev, 1, &v.fence, VK_TRUE, 20ull * 1000 * 1000 * 1000);
  double b = now_ms();
  static bool told;
  if (r != VK_SUCCESS && !told) {
    told = true;
    say("  submit or wait: %d", r);
  }
  vkResetFences(v.dev, 1, &v.fence);
  vkFreeCommandBuffers(v.dev, v.pool, 1, &cb);
  return b - a;
}

struct Buf {
  VkBuffer buf = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  uint8_t* map = nullptr;  // Vulkan's own mapping, if it gave one
  VkDeviceSize size = 0;
  uint32_t type = 0;
};

const VkBufferUsageFlags kBufUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

bool make_vk_buffer(Vk& v, Buf& b, VkDeviceSize size, VkExternalMemoryHandleTypeFlags external) {
  VkExternalMemoryBufferCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  ext.handleTypes = external;
  VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  if (external) ci.pNext = &ext;
  ci.size = size;
  ci.usage = kBufUsage;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  b.size = size;
  VkResult r = vkCreateBuffer(v.dev, &ci, nullptr, &b.buf);
  if (r != VK_SUCCESS) say("  vkCreateBuffer (external 0x%x): %d", external, r);
  return r == VK_SUCCESS;
}

void flush(Vk& v, const Buf& b) {
  VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
  range.memory = b.mem;
  range.size = VK_WHOLE_SIZE;
  vkFlushMappedMemoryRanges(v.dev, 1, &range);
}

void invalidate(Vk& v, const Buf& b) {
  VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
  range.memory = b.mem;
  range.size = VK_WHOLE_SIZE;
  vkInvalidateMappedMemoryRanges(v.dev, 1, &range);
}

// A buffer in Vulkan's own memory, mapped: of the given type, or of the first that the
// processor can read fast.
bool plain_buffer(Vk& v, Buf& b, VkDeviceSize size, int type = -1) {
  if (!make_vk_buffer(v, b, size, 0)) return false;
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(v.dev, b.buf, &req);
  if (type < 0)
    type = find_type(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  if (type < 0) type = find_type(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
  if (type < 0 || !(req.memoryTypeBits & (1u << type))) return false;
  VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = static_cast<uint32_t>(type);
  b.type = ai.memoryTypeIndex;
  VkResult r = vkAllocateMemory(v.dev, &ai, nullptr, &b.mem);
  if (r != VK_SUCCESS) {
    say("  vkAllocateMemory (type %d, %llu bytes): %d", type, static_cast<unsigned long long>(req.size), r);
    return false;
  }
  vkBindBufferMemory(v.dev, b.buf, b.mem, 0);
  void* p = nullptr;
  r = vkMapMemory(v.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p);
  if (r != VK_SUCCESS) {
    say("  vkMapMemory (type %d): %d", type, r);
    return false;
  }
  b.map = static_cast<uint8_t*>(p);
  return true;
}

void drop(Vk& v, Buf& b) {
  if (b.buf) vkDestroyBuffer(v.dev, b.buf, nullptr);
  if (b.mem) vkFreeMemory(v.dev, b.mem, nullptr);
  b = Buf();
}

uint32_t fd_type_bits(Vk& v, int fd) {
  if (v.fd_type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT || !v.fd_properties) return ~0u;
  VkMemoryFdPropertiesKHR p = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  VkResult r = v.fd_properties(v.dev, v.fd_type, fd, &p);
  if (r != VK_SUCCESS) {
    say("  vkGetMemoryFdPropertiesKHR: %d", r);
    return 0;
  }
  return p.memoryTypeBits;
}

// Vulkan takes the descriptor it is given, so it gets a copy.
VkResult import_fd(Vk& v, int fd, VkDeviceSize size, uint32_t type, VkDeviceMemory* mem,
                   VkImage dedicated_image = VK_NULL_HANDLE) {
  int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  ded.image = dedicated_image;
  VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
  if (dedicated_image) imp.pNext = &ded;
  imp.handleType = v.fd_type;
  imp.fd = copy;
  VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.pNext = &imp;
  ai.allocationSize = size;
  ai.memoryTypeIndex = type;
  VkResult r = vkAllocateMemory(v.dev, &ai, nullptr, mem);
  if (r != VK_SUCCESS) close(copy);
  return r;
}

// ---- section: types --------------------------------------------------------------------

void types(Vk& v) {
  say("== types: Vulkan's memory, and the processor's speed in it");
  for (uint32_t i = 0; i < v.mp.memoryTypeCount; i++) {
    VkMemoryPropertyFlags f = v.mp.memoryTypes[i].propertyFlags;
    say("  type %u (heap %u, %llu MiB):%s", i, v.mp.memoryTypes[i].heapIndex,
        static_cast<unsigned long long>(v.mp.memoryHeaps[v.mp.memoryTypes[i].heapIndex].size >> 20),
        flags_of(f).c_str());
    if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) || (f & VK_MEMORY_PROPERTY_PROTECTED_BIT)) continue;
    Buf b;
    char name[64];
    snprintf(name, sizeof name, "Vulkan type %u, vkMapMemory", i);
    if (plain_buffer(v, b, kLen, static_cast<int>(i))) {
      memset(b.map, 1, kLen);
      cpu_speed(name, b.map, kLen);
      double fb, fm, ib, im;
      timed(9, [&] { flush(v, b); }, &fb, &fm);
      timed(9, [&] { invalidate(v, b); }, &ib, &im);
      say("  %-44s flush %.3f ms, invalidate %.3f ms (middle of 9, %zu MiB)", name, fm, im, kLen >> 20);
    } else {
      say("  %-44s no buffer of it", name);
    }
    drop(v, b);
  }
  struct { const char* name; VkExternalMemoryHandleTypeFlagBits type; } handles[] = {
      {"dma-buf", VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT},
      {"opaque fd", VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT},
      {"AHardwareBuffer", VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID},
  };
  for (auto& h : handles) {
    VkPhysicalDeviceExternalBufferInfo info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    info.usage = kBufUsage;
    info.handleType = h.type;
    VkExternalBufferProperties p = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(v.phys, &info, &p);
    VkExternalMemoryFeatureFlags f = p.externalMemoryProperties.externalMemoryFeatures;
    say("  a buffer from %-16s%s%s%s%s", h.name, f & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT ? " importable" : "",
        f & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT ? " exportable" : "",
        f & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT ? " dedicated-only" : "", f ? "" : " not offered");
  }
}

// ---- coherence -------------------------------------------------------------------------

// A way for the processor to reach the memory: begin gives the pointer (and tells the
// system what is about to happen), end tells it the access is over.
struct Way {
  std::string name;
  std::function<uint8_t*(bool write)> begin;
  std::function<void(bool write)> end;
};

// What the GPU does with the memory: copies its first n bytes into the reference buffer,
// or the reference buffer's into it.
struct Res {
  std::function<void(size_t n)> to_ref, from_ref;
};

// Does the GPU see what the processor wrote, and the processor what the GPU wrote? Small
// pieces stay in the processor's cache, which is where a missing flush shows.
void coherence(Vk& v, Buf& ref, const char* what, const Res& res, const Way& way) {
  const int rounds = 8;
  for (size_t n : {static_cast<size_t>(64 * 1024), kLen}) {
    size_t to_gpu = 0, to_cpu = 0;
    bool ok = true;
    double a = now_ms();
    for (int i = 0; i < rounds && ok; i++) {
      uint64_t seed = ++g_seed;
      uint8_t* p = way.begin(true);
      if (!p) {
        ok = false;
        break;
      }
      fill(p, n, seed);
      way.end(true);
      res.to_ref(n);
      invalidate(v, ref);
      to_gpu += stale(ref.map, n, seed);
    }
    double b = now_ms();
    volatile uint64_t sink = 0;
    for (int i = 0; i < rounds && ok; i++) {
      uint64_t seed = ++g_seed;
      uint8_t* p = way.begin(false);
      if (!p) {
        ok = false;
        break;
      }
      sink = sink + touch(p, n);  // the old contents are in the processor's cache now
      way.end(false);
      fill(ref.map, n, seed);
      flush(v, ref);
      res.from_ref(n);
      p = way.begin(false);
      if (p) to_cpu += stale(p, n, seed);
      way.end(false);
    }
    double c = now_ms();
    if (!ok) {
      say("  %s, %s: no pointer", what, way.name.c_str());
      return;
    }
    size_t lines = n / 64 * rounds;
    say("  %s, %s, %zu KiB x %d: processor to GPU %zu of %zu lines stale (%.1f ms a round), GPU to processor %zu "
        "stale (%.1f ms a round)",
        what, way.name.c_str(), n >> 10, rounds, to_gpu, lines, (b - a) / rounds, to_cpu, (c - b) / rounds);
  }
}

Res buffer_res(Vk& v, Buf& ref, Buf& b) {
  Res r;
  VkBuffer mine = b.buf, other = ref.buf;
  r.to_ref = [&v, mine, other](size_t n) {
    VkCommandBuffer cb = cb_begin(v);
    VkBufferCopy region = {0, 0, n};
    vkCmdCopyBuffer(cb, mine, other, 1, &region);
    cb_run(v, cb);
  };
  r.from_ref = [&v, mine, other](size_t n) {
    VkCommandBuffer cb = cb_begin(v);
    VkBufferCopy region = {0, 0, n};
    vkCmdCopyBuffer(cb, other, mine, 1, &region);
    cb_run(v, cb);
  };
  return r;
}

// ---- section: buffer -------------------------------------------------------------------

void sync_cost(Vk& v, size_t len) {
  int fd = heap_alloc(len);
  uint8_t* p = fd >= 0 ? map_fd(fd, len) : nullptr;
  if (!p) {
    say("  %zu KiB: no heap buffer: %s", len >> 10, strerror(errno));
    return;
  }
  auto pair = [&](bool dirty, bool write) {
    std::vector<double> t;
    for (int i = 0; i < 7; i++) {
      if (dirty) memset(p, i + 1, len);
      double a = now_ms();
      dma_sync(fd, true, write);
      dma_sync(fd, false, write);
      t.push_back(now_ms() - a);
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
  };
  double before = pair(true, true);
  Buf b;
  double after_write = -1, after_read = -1, clean = -1;
  if (make_vk_buffer(v, b, len, v.fd_type)) {
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(v.dev, b.buf, &req);
    uint32_t bits = fd_type_bits(v, fd) & req.memoryTypeBits;
    for (uint32_t i = 0; i < v.mp.memoryTypeCount && !b.mem; i++)
      if (bits & (1u << i)) import_fd(v, fd, len, i, &b.mem);
    if (b.mem && vkBindBufferMemory(v.dev, b.buf, b.mem, 0) == VK_SUCCESS) {
      after_write = pair(true, true);
      after_read = pair(true, false);
      clean = pair(false, true);
    }
  }
  say("  dma heap %6zu KiB: sync start + end after writing all of it: %.3f ms alone, %.3f ms once Vulkan holds "
      "it (for reading %.3f ms, nothing written %.3f ms)",
      len >> 10, before, after_write, after_read, clean);
  drop(v, b);
  munmap(p, len);
  close(fd);
#ifdef __ANDROID__
  AHardwareBuffer* blob = ahb_blob(len);
  if (!blob) return;
  auto lock_pair = [&](bool write) {
    std::vector<double> t;
    for (int i = 0; i < 7; i++) {
      uint8_t* q = ahb_lock(blob, true);
      if (q) {
        memset(q, i + 1, len);
        AHardwareBuffer_unlock(blob, nullptr);
      }
      double a = now_ms();
      q = ahb_lock(blob, write);
      if (q) AHardwareBuffer_unlock(blob, nullptr);
      t.push_back(now_ms() - a);
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
  };
  double alone = lock_pair(true), held_write = -1, held_read = -1;
  Buf ab;
  if (v.ahb_properties &&
      make_vk_buffer(v, ab, len, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID)) {
    VkAndroidHardwareBufferPropertiesANDROID props = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (v.ahb_properties(v.dev, blob, &props) == VK_SUCCESS) {
      VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
      imp.buffer = blob;
      VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      ai.pNext = &imp;
      ai.allocationSize = props.allocationSize;
      int type = find_type(v, props.memoryTypeBits, 0);
      ai.memoryTypeIndex = static_cast<uint32_t>(type < 0 ? 0 : type);
      if (vkAllocateMemory(v.dev, &ai, nullptr, &ab.mem) == VK_SUCCESS &&
          vkBindBufferMemory(v.dev, ab.buf, ab.mem, 0) == VK_SUCCESS) {
        held_write = lock_pair(true);
        held_read = lock_pair(false);
      }
    }
  }
  say("  BLOB     %6zu KiB: lock + unlock after writing all of it: %.3f ms alone, %.3f ms once Vulkan holds it "
      "(for reading %.3f ms)",
      len >> 10, alone, held_write, held_read);
  drop(v, ab);
  AHardwareBuffer_release(blob);
#endif
}

void buffer(Vk& v, Buf& ref) {
  say("== buffer: a dma-buf and a BLOB as a Vulkan buffer");
  say("  what a flush costs, by size (the whole buffer is flushed each time: there is no flush of a part)");
  for (size_t len : {static_cast<size_t>(64) << 10, static_cast<size_t>(1) << 20, kLen, static_cast<size_t>(64) << 20})
    sync_cost(v, len);

  // The dma-buf in each memory type Vulkan names for it.
  int fd = heap_alloc(kLen);
  uint8_t* own = fd >= 0 ? map_fd(fd, kLen) : nullptr;
  if (!own) {
    say("  no heap buffer: %s", strerror(errno));
  } else {
    memset(own, 1, kLen);
    Buf probe;
    make_vk_buffer(v, probe, kLen, v.fd_type);
    VkMemoryRequirements req = {};
    if (probe.buf) vkGetBufferMemoryRequirements(v.dev, probe.buf, &req);
    uint32_t named = fd_type_bits(v, fd);
    say("  dma-buf: Vulkan names memory types 0x%x for it, the buffer takes 0x%x (%llu bytes, alignment %llu)", named,
        req.memoryTypeBits, static_cast<unsigned long long>(req.size), static_cast<unsigned long long>(req.alignment));
    drop(v, probe);
    for (uint32_t i = 0; i < v.mp.memoryTypeCount; i++) {
      if (!(named & req.memoryTypeBits & (1u << i))) continue;
      Buf b;
      if (!make_vk_buffer(v, b, kLen, v.fd_type)) continue;
      VkResult r = import_fd(v, fd, kLen, i, &b.mem);
      if (r == VK_SUCCESS) r = vkBindBufferMemory(v.dev, b.buf, b.mem, 0);
      say("  dma-buf as type %u (%s ): %s", i, flags_of(v.mp.memoryTypes[i].propertyFlags).c_str(),
          r == VK_SUCCESS ? "imported and bound" : "REFUSED");
      if (r != VK_SUCCESS) {
        say("    result %d", r);
        drop(v, b);
        continue;
      }
      char what[48];
      snprintf(what, sizeof what, "dma-buf as type %u", i);
      Res res = buffer_res(v, ref, b);
      Way none = {"own mapping, no sync", [own](bool) { return own; }, [](bool) {}};
      Way sync = {"own mapping, dma sync", [own, fd](bool write) {
                    dma_sync(fd, true, write);
                    return own;
                  },
                  [fd](bool write) { dma_sync(fd, false, write); }};
      coherence(v, ref, what, res, none);
      coherence(v, ref, what, res, sync);
      if (v.mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        void* p = nullptr;
        r = vkMapMemory(v.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p);
        if (r != VK_SUCCESS) {
          say("    vkMapMemory of the imported memory: %d", r);
        } else {
          b.map = static_cast<uint8_t*>(p);
          cpu_speed("  the import, Vulkan's mapping", b.map, kLen);
          uint8_t* vp = b.map;
          Buf* bp = &b;
          Way plain = {"Vulkan's mapping, no flush", [vp](bool) { return vp; }, [](bool) {}};
          Way flushed = {"Vulkan's mapping, flush and invalidate",
                         [&v, bp, vp](bool write) {
                           if (!write) invalidate(v, *bp);
                           return vp;
                         },
                         [&v, bp](bool write) {
                           if (write) flush(v, *bp);
                         }};
          coherence(v, ref, what, res, plain);
          coherence(v, ref, what, res, flushed);
          // What the one sync Vulkan has costs here, after a full write.
          std::vector<double> t;
          for (int k = 0; k < 7; k++) {
            memset(vp, k + 1, kLen);
            double a = now_ms();
            flush(v, b);
            t.push_back(now_ms() - a);
          }
          std::sort(t.begin(), t.end());
          say("    vkFlushMappedMemoryRanges of the import after writing %zu MiB: %.3f ms", kLen >> 20, t[3]);
        }
      }
      drop(v, b);
    }
    munmap(own, kLen);
    close(fd);
  }

#ifdef __ANDROID__
  int error = 0;
  AHardwareBuffer* blob = ahb_blob(kLen, &error);
  if (!blob || !v.ahb_properties) {
    say("  BLOB: %s (%d)", blob ? "Vulkan has no AHardwareBuffer import" : "not allocated", error);
    return;
  }
  VkAndroidHardwareBufferPropertiesANDROID props = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
  VkResult r = v.ahb_properties(v.dev, blob, &props);
  say("  BLOB: vkGetAndroidHardwareBufferProperties %d: %llu bytes, memory types 0x%x", r,
      static_cast<unsigned long long>(props.allocationSize), props.memoryTypeBits);
  if (r != VK_SUCCESS) return;
  Buf b;
  if (!make_vk_buffer(v, b, kLen, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID)) return;
  int type = find_type(v, props.memoryTypeBits, 0);
  VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
  imp.buffer = blob;
  VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.pNext = &imp;
  ai.allocationSize = props.allocationSize;
  ai.memoryTypeIndex = static_cast<uint32_t>(type < 0 ? 0 : type);
  r = vkAllocateMemory(v.dev, &ai, nullptr, &b.mem);
  if (r == VK_SUCCESS) r = vkBindBufferMemory(v.dev, b.buf, b.mem, 0);
  say("  BLOB as type %d (%s ): %s (%d)", type, type < 0 ? "" : flags_of(v.mp.memoryTypes[type].propertyFlags).c_str(),
      r == VK_SUCCESS ? "imported and bound" : "REFUSED", r);
  if (r != VK_SUCCESS) return;
  Res res = buffer_res(v, ref, b);
  Way locked = {"lock and unlock each time", [blob](bool write) { return ahb_lock(blob, write); },
                [blob](bool) { AHardwareBuffer_unlock(blob, nullptr); }};
  coherence(v, ref, "BLOB", res, locked);
  int fds[16];
  int n = ahb_fds(blob, fds, 16);
  uint8_t* raw = n > 0 ? map_fd(fds[0], kLen) : nullptr;
  if (raw) {
    int rawfd = fds[0];
    Way none = {"its descriptor mapped, no sync", [raw](bool) { return raw; }, [](bool) {}};
    Way sync = {"its descriptor mapped, dma sync", [raw, rawfd](bool write) {
                  dma_sync(rawfd, true, write);
                  return raw;
                },
                [rawfd](bool write) { dma_sync(rawfd, false, write); }};
    coherence(v, ref, "BLOB", res, none);
    coherence(v, ref, "BLOB", res, sync);
  } else {
    say("  BLOB: its descriptor does not map (%d descriptors)", n);
  }
  // Last, because the lock is never given back: one pointer kept for good, as a guest's
  // memory would be.
  uint8_t* kept = ahb_lock(blob, true);
  Way keep = {"one lock kept for good", [kept](bool) { return kept; }, [](bool) {}};
  coherence(v, ref, "BLOB", res, keep);
#endif
}

// ---- images ----------------------------------------------------------------------------

enum Kind { kOptimal, kLinearOwn, kLinearDma, kAhb };

const char* kind_name(Kind k) {
  switch (k) {
    case kOptimal: return "ordinary image (optimal tiling, GPU memory)";
    case kLinearOwn: return "linear image in Vulkan's own mapped memory";
    case kLinearDma: return "linear image over a dma heap buffer";
    case kAhb: return "image of an AHardwareBuffer";
  }
  return "?";
}

struct Img {
  Kind kind = kOptimal;
  VkImage img = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFramebuffer fb = VK_NULL_HANDLE;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  int fd = -1;              // the dma-buf under it
  uint8_t* map = nullptr;   // the processor's own pointer to its memory (not for kAhb: locked each time)
  size_t maplen = 0;
  bool vk_mapped = false;
  VkSubresourceLayout sl = {};
  uint32_t type = 0;
  VkDeviceSize size = 0;
  bool dedicated = false;   // the import named the image
#ifdef __ANDROID__
  AHardwareBuffer* ahb = nullptr;
  uint32_t stride = 0;
#endif
};

const VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;
const VkImageUsageFlags kTransfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
const VkImageUsageFlags kSource = kTransfer | VK_IMAGE_USAGE_SAMPLED_BIT;
const VkImageUsageFlags kTarget = kTransfer | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

void drop(Vk& v, Img& m) {
  if (m.fb) vkDestroyFramebuffer(v.dev, m.fb, nullptr);
  if (m.view) vkDestroyImageView(v.dev, m.view, nullptr);
  if (m.img) vkDestroyImage(v.dev, m.img, nullptr);
  if (m.mem) vkFreeMemory(v.dev, m.mem, nullptr);
  if (m.map && !m.vk_mapped) munmap(m.map, m.maplen);
  if (m.fd >= 0) close(m.fd);
#ifdef __ANDROID__
  if (m.ahb) AHardwareBuffer_release(m.ahb);
#endif
  m = Img();
}

// Makes an image of the kind; quiet for the 60 of the allocation count. On failure says why
// (once per reason is enough: the caller stops at the first).
bool make_image(Vk& v, Img& m, Kind kind, VkImageUsageFlags usage, bool quiet = false) {
  m.kind = kind;
  VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = kFormat;
  ci.extent = {kW, kH, 1};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = kind == kLinearOwn || kind == kLinearDma ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
  ci.usage = usage;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkResult r = VK_SUCCESS;
  const char* step = "";
#ifdef __ANDROID__
  VkAndroidHardwareBufferPropertiesANDROID props = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
  VkAndroidHardwareBufferFormatPropertiesANDROID format = {
      VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
  if (kind == kAhb) {
    if (!v.ahb_properties) return false;
    uint64_t gpu = 0;
    if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) gpu |= AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) gpu |= AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
    int error = 0;
    m.ahb = ahb_image(gpu | kAhbCpu, &error);
    if (!m.ahb) {
      if (!quiet) say("  AHardwareBuffer RGBA8 for the GPU and the processor: not allocated (%d)", error);
      return false;
    }
    AHardwareBuffer_Desc d = {};
    AHardwareBuffer_describe(m.ahb, &d);
    m.stride = d.stride;
    props.pNext = &format;
    r = v.ahb_properties(v.dev, m.ahb, &props);
    if (r != VK_SUCCESS || format.format != kFormat) {
      if (!quiet) say("  AHardwareBuffer image: properties %d, format %d", r, format.format);
      drop(v, m);
      return false;
    }
    if (!quiet)
      say("  AHardwareBuffer image: stride %u pixels, %llu bytes, memory types 0x%x, format features 0x%x", d.stride,
          static_cast<unsigned long long>(props.allocationSize), props.memoryTypeBits, format.formatFeatures);
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    ci.pNext = &ext;
  }
#else
  if (kind == kAhb) return false;
#endif
  if (kind == kLinearDma) {
    if (!v.ext_fd) return false;
    ext.handleTypes = v.fd_type;
    ci.pNext = &ext;
  }
  step = "vkCreateImage";
  r = vkCreateImage(v.dev, &ci, nullptr, &m.img);
  if (r == VK_SUCCESS && kind == kAhb) {
#ifdef __ANDROID__
    step = "import of the AHardwareBuffer";
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = m.img;
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
    imp.pNext = &ded;
    imp.buffer = m.ahb;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.pNext = &imp;
    ai.allocationSize = props.allocationSize;
    int type = find_type(v, props.memoryTypeBits, 0);
    ai.memoryTypeIndex = m.type = static_cast<uint32_t>(type < 0 ? 0 : type);
    m.size = props.allocationSize;
    r = vkAllocateMemory(v.dev, &ai, nullptr, &m.mem);
#endif
  } else if (r == VK_SUCCESS) {
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(v.dev, m.img, &req);
    m.size = req.size;
    if (kind == kLinearDma) {
      step = "dma heap buffer";
      m.maplen = (req.size + 4095) & ~static_cast<VkDeviceSize>(4095);
      m.fd = heap_alloc(m.maplen);
      m.map = m.fd >= 0 ? map_fd(m.fd, m.maplen) : nullptr;
      if (!m.map) {
        r = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        step = "import of the dma-buf";
        uint32_t bits = fd_type_bits(v, m.fd) & req.memoryTypeBits;
        r = VK_ERROR_FORMAT_NOT_SUPPORTED;
        if (!bits && !quiet)
          say("  linear image over a dma-buf: no memory type serves both (image 0x%x)", req.memoryTypeBits);
        for (uint32_t i = 0; i < v.mp.memoryTypeCount && r != VK_SUCCESS; i++) {
          if (!(bits & (1u << i))) continue;
          r = import_fd(v, m.fd, m.maplen, i, &m.mem);
          if (r != VK_SUCCESS) {
            r = import_fd(v, m.fd, m.maplen, i, &m.mem, m.img);
            m.dedicated = r == VK_SUCCESS;
          }
          m.type = i;
        }
      }
    } else {
      step = "vkAllocateMemory";
      int type = kind == kOptimal ? find_type(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                  : find_type(v, req.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      if (type < 0 && kind == kLinearOwn) type = find_type(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
      if (type < 0) type = find_type(v, req.memoryTypeBits, 0);
      VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      ai.allocationSize = req.size;
      ai.memoryTypeIndex = m.type = static_cast<uint32_t>(type);
      r = vkAllocateMemory(v.dev, &ai, nullptr, &m.mem);
      if (r == VK_SUCCESS && kind == kLinearOwn) {
        step = "vkMapMemory";
        void* p = nullptr;
        r = vkMapMemory(v.dev, m.mem, 0, VK_WHOLE_SIZE, 0, &p);
        m.map = static_cast<uint8_t*>(p);
        m.maplen = req.size;
        m.vk_mapped = true;
      }
    }
  }
  if (r == VK_SUCCESS) {
    step = "vkBindImageMemory";
    r = vkBindImageMemory(v.dev, m.img, m.mem, 0);
  }
  if (r == VK_SUCCESS && ci.tiling == VK_IMAGE_TILING_LINEAR) {
    VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    vkGetImageSubresourceLayout(v.dev, m.img, &sub, &m.sl);
  }
  if (r == VK_SUCCESS) {
    step = "vkCreateImageView";
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = m.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = kFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    r = vkCreateImageView(v.dev, &vi, nullptr, &m.view);
  }
  if (r != VK_SUCCESS) {
    if (!quiet) say("  %s (usage 0x%x): %s FAILED: %d", kind_name(kind), usage, step, r);
    drop(v, m);
    return false;
  }
  if (!quiet)
    say("  %s (usage 0x%x): made; %llu bytes of type %u (%s ), offset %llu, row pitch %llu%s", kind_name(kind), usage,
        static_cast<unsigned long long>(m.size), m.type, flags_of(v.mp.memoryTypes[m.type].propertyFlags).c_str(),
        static_cast<unsigned long long>(m.sl.offset), static_cast<unsigned long long>(m.sl.rowPitch),
        kind != kLinearDma ? "" : m.dedicated ? ", import naming the image" : ", plain import");
  return true;
}

void to_layout(VkCommandBuffer cb, Img& m, VkImageLayout layout) {
  if (m.layout == layout) return;
  VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.oldLayout = m.layout;
  b.newLayout = layout;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = m.img;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
  m.layout = layout;
}

void settle(Vk& v, Img& m, VkImageLayout layout) {
  VkCommandBuffer cb = cb_begin(v);
  to_layout(cb, m, layout);
  cb_run(v, cb);
}

VkBufferImageCopy rows(size_t n) {
  VkBufferImageCopy region = {};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {kW, static_cast<uint32_t>(n / (kW * 4)), 1};
  return region;
}

double image_to_buffer(Vk& v, Img& m, VkBuffer buf, size_t n) {
  VkCommandBuffer cb = cb_begin(v);
  to_layout(cb, m, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  VkBufferImageCopy region = rows(n);
  vkCmdCopyImageToBuffer(cb, m.img, m.layout, buf, 1, &region);
  return cb_run(v, cb);
}

double buffer_to_image(Vk& v, VkBuffer buf, Img& m, size_t n) {
  VkCommandBuffer cb = cb_begin(v);
  to_layout(cb, m, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  VkBufferImageCopy region = rows(n);
  vkCmdCopyBufferToImage(cb, buf, m.img, m.layout, 1, &region);
  return cb_run(v, cb);
}

Res image_res(Vk& v, Buf& ref, Img& m) {
  Res r;
  Img* mp = &m;
  VkBuffer other = ref.buf;
  r.to_ref = [&v, mp, other](size_t n) { image_to_buffer(v, *mp, other, n); };
  r.from_ref = [&v, mp, other](size_t n) { buffer_to_image(v, other, *mp, n); };
  return r;
}

void image_props(Vk& v, VkFormat format, const char* format_name, VkImageTiling tiling, VkImageUsageFlags usage,
                 const char* usage_name, VkExternalMemoryHandleTypeFlagBits handle, const char* handle_name) {
  VkPhysicalDeviceExternalImageFormatInfo ext = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
  ext.handleType = handle;
  VkPhysicalDeviceImageFormatInfo2 info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
  if (handle) info.pNext = &ext;
  info.format = format;
  info.type = VK_IMAGE_TYPE_2D;
  info.tiling = tiling;
  info.usage = usage;
  VkExternalImageFormatProperties eprops = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  VkImageFormatProperties2 props = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
  if (handle) props.pNext = &eprops;
  VkResult r = vkGetPhysicalDeviceImageFormatProperties2(v.phys, &info, &props);
  VkExternalMemoryFeatureFlags f = eprops.externalMemoryProperties.externalMemoryFeatures;
  if (r != VK_SUCCESS) {
    say("  %-8s %-7s %-22s %-16s not offered (%d)", format_name,
        tiling == VK_IMAGE_TILING_LINEAR ? "linear" : "optimal", usage_name, handle_name, r);
    return;
  }
  say("  %-8s %-7s %-22s %-16s up to %u x %u%s%s%s", format_name,
      tiling == VK_IMAGE_TILING_LINEAR ? "linear" : "optimal", usage_name, handle_name,
      props.imageFormatProperties.maxExtent.width,
      props.imageFormatProperties.maxExtent.height, f & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT ? ", importable" : "",
      f & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT ? ", exportable" : "",
      f & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT ? ", dedicated-only" : "");
}

// The processor's ways to an image's memory.
std::vector<Way> image_ways(Vk& v, Img& m) {
  std::vector<Way> ways;
  Img* mp = &m;
  (void)v;
  if (m.kind == kLinearDma && m.map && m.sl.rowPitch == kW * 4) {
    uint8_t* p = m.map + m.sl.offset;
    int fd = m.fd;
    ways.push_back({"own mapping, no sync", [p](bool) { return p; }, [](bool) {}});
    ways.push_back({"own mapping, dma sync", [p, fd](bool write) {
                      dma_sync(fd, true, write);
                      return p;
                    },
                    [fd](bool write) { dma_sync(fd, false, write); }});
  }
#ifdef __ANDROID__
  if (m.kind == kAhb && m.stride == kW)
    ways.push_back({"lock and unlock each time", [mp](bool write) { return ahb_lock(mp->ahb, write); },
                    [mp](bool) { AHardwareBuffer_unlock(mp->ahb, nullptr); }});
#else
  (void)mp;
#endif
  return ways;
}

void image(Vk& v, Buf& ref) {
  say("== image: a picture both sides can use");
  struct { VkImageUsageFlags usage; const char* name; } usages[] = {
      {kSource, "sampled"}, {kTarget, "colour attachment"}, {kSource | kTarget, "sampled + attachment"}};
  struct { VkExternalMemoryHandleTypeFlagBits type; const char* name; } handles[] = {
      {static_cast<VkExternalMemoryHandleTypeFlagBits>(0), "own memory"},
      {VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "dma-buf"},
      {VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID, "AHardwareBuffer"}};
  for (auto& h : handles)
    for (VkImageTiling tiling : {VK_IMAGE_TILING_LINEAR, VK_IMAGE_TILING_OPTIMAL})
      for (auto& u : usages) image_props(v, kFormat, "RGBA8", tiling, u.usage, u.name, h.type, h.name);
  // The other formats guests' surfaces have: only whether a linear image over a dma-buf is offered.
  struct { VkFormat format; const char* name; } others[] = {{VK_FORMAT_B8G8R8A8_UNORM, "BGRA8"},
                                                            {VK_FORMAT_A2B10G10R10_UNORM_PACK32, "A2BGR10"},
                                                            {VK_FORMAT_A2R10G10B10_UNORM_PACK32, "A2RGB10"},
                                                            {VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F"},
                                                            {VK_FORMAT_R8_UNORM, "R8"}};
  for (auto& o : others)
    for (auto& u : usages)
      image_props(v, o.format, o.name, VK_IMAGE_TILING_LINEAR, u.usage, u.name,
                  VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "dma-buf");

  for (Kind kind : {kLinearDma, kAhb}) {
    for (auto& u : usages) {
      Img m;
      if (!make_image(v, m, kind, u.usage)) continue;
      settle(v, m, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      std::vector<Way> ways = image_ways(v, m);
      if (ways.empty()) say("  %s: no pointer the probe can compare through", kind_name(kind));
      Res res = image_res(v, ref, m);
      char what[96];
      snprintf(what, sizeof what, "%s, %s", kind == kLinearDma ? "linear over dma-buf" : "AHardwareBuffer image",
               u.name);
      // Once per kind is enough for the comparison: the widest usage that was made.
      if (u.usage == (kSource | kTarget) || u.usage == kSource)
        for (auto& w : ways) coherence(v, ref, what, res, w);
      if (m.map) cpu_speed("  its memory, own mapping", m.map, kLen);
      drop(v, m);
    }
  }
}

// ---- section: draw ---------------------------------------------------------------------

struct Gfx {
  VkRenderPass pass = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
};

bool gfx_open(Vk& v, Gfx& g) {
  VkAttachmentDescription att = {};
  att.format = kFormat;
  att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub = {};
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;
  VkRenderPassCreateInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rp.attachmentCount = 1;
  rp.pAttachments = &att;
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  if (vkCreateRenderPass(v.dev, &rp, nullptr, &g.pass) != VK_SUCCESS) return false;

  VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                          nullptr};
  VkDescriptorSetLayoutCreateInfo sl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  sl.bindingCount = 1;
  sl.pBindings = &binding;
  vkCreateDescriptorSetLayout(v.dev, &sl, nullptr, &g.set_layout);
  VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};
  VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pl.setLayoutCount = 1;
  pl.pSetLayouts = &g.set_layout;
  pl.pushConstantRangeCount = 1;
  pl.pPushConstantRanges = &push;
  vkCreatePipelineLayout(v.dev, &pl, nullptr, &g.layout);
  VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
  VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dp.maxSets = 8;
  dp.poolSizeCount = 1;
  dp.pPoolSizes = &size;
  vkCreateDescriptorPool(v.dev, &dp, nullptr, &g.pool);
  VkSamplerCreateInfo sa = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sa.magFilter = sa.minFilter = VK_FILTER_LINEAR;
  sa.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  sa.addressModeU = sa.addressModeV = sa.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  vkCreateSampler(v.dev, &sa, nullptr, &g.sampler);

  VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
  VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  sm.codeSize = sizeof kFullVert;
  sm.pCode = kFullVert;
  vkCreateShaderModule(v.dev, &sm, nullptr, &vert);
  sm.codeSize = sizeof kTexFrag;
  sm.pCode = kTexFrag;
  vkCreateShaderModule(v.dev, &sm, nullptr, &frag);
  VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                               {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vert;
  stages[0].pName = "main";
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = frag;
  stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkViewport viewport = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0, 1};
  VkRect2D scissor = {{0, 0}, {kW, kH}};
  VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = 1;
  vp.pViewports = &viewport;
  vp.scissorCount = 1;
  vp.pScissors = &scissor;
  VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend = {};
  blend.blendEnable = VK_TRUE;
  blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  blend.colorBlendOp = VK_BLEND_OP_ADD;
  blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  blend.alphaBlendOp = VK_BLEND_OP_ADD;
  blend.colorWriteMask = 0xf;
  VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cbs.attachmentCount = 1;
  cbs.pAttachments = &blend;
  VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gp.stageCount = 2;
  gp.pStages = stages;
  gp.pVertexInputState = &vi;
  gp.pInputAssemblyState = &ia;
  gp.pViewportState = &vp;
  gp.pRasterizationState = &rs;
  gp.pMultisampleState = &ms;
  gp.pColorBlendState = &cbs;
  gp.layout = g.layout;
  gp.renderPass = g.pass;
  VkResult r = vkCreateGraphicsPipelines(v.dev, VK_NULL_HANDLE, 1, &gp, nullptr, &g.pipeline);
  vkDestroyShaderModule(v.dev, vert, nullptr);
  vkDestroyShaderModule(v.dev, frag, nullptr);
  if (r != VK_SUCCESS) say("  vkCreateGraphicsPipelines: %d", r);
  return r == VK_SUCCESS;
}

bool as_target(Vk& v, Gfx& g, Img& m) {
  VkFramebufferCreateInfo fb = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fb.renderPass = g.pass;
  fb.attachmentCount = 1;
  fb.pAttachments = &m.view;
  fb.width = kW;
  fb.height = kH;
  fb.layers = 1;
  VkResult r = vkCreateFramebuffer(v.dev, &fb, nullptr, &m.fb);
  if (r != VK_SUCCESS) say("  vkCreateFramebuffer on %s: %d", kind_name(m.kind), r);
  return r == VK_SUCCESS;
}

VkDescriptorSet as_source(Vk& v, Gfx& g, Img& m, Buf& noise) {
  buffer_to_image(v, noise.buf, m, kLen);
  settle(v, m, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = g.pool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &g.set_layout;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (vkAllocateDescriptorSets(v.dev, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
  VkDescriptorImageInfo info = {g.sampler, m.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = set;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = &info;
  vkUpdateDescriptorSets(v.dev, 1, &w, 0, nullptr);
  return set;
}

// Clears the target and lays n blended pictures of the whole target's size over it, each
// sampling the source. One picture shows what the target itself costs (its clear and its
// store), thirty show the sampling.
double draw(Vk& v, Gfx& g, Img& target, VkDescriptorSet source, int n, float scale, float alpha = 0.5f) {
  VkCommandBuffer cb = cb_begin(v);
  VkClearValue clear = {};
  clear.color.float32[0] = 0.1f;
  clear.color.float32[3] = 1;
  VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  rb.renderPass = g.pass;
  rb.framebuffer = target.fb;
  rb.renderArea = {{0, 0}, {kW, kH}};
  rb.clearValueCount = 1;
  rb.pClearValues = &clear;
  vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &source, 0, nullptr);
  for (int i = 0; i < n; i++) {
    float push[5] = {scale, scale, static_cast<float>(i) * 0.013f, static_cast<float>(i) * 0.007f, alpha};
    vkCmdPushConstants(cb, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, push);
    vkCmdDraw(cb, 3, 1, 0, 0);
  }
  vkCmdEndRenderPass(cb);
  target.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  return cb_run(v, cb);
}

struct Case {
  int target, source, n;
  float scale;
  std::vector<double> t;
};

void draws(Vk& v) {
  say("== draw: %u x %u RGBA8, blended pictures of the whole size (submit to done)", kW, kH);
  Gfx g;
  if (!gfx_open(v, g)) return;
  Buf noise;
  if (!plain_buffer(v, noise, kLen)) return;
  for (size_t i = 0; i < kLen; i++) noise.map[i] = static_cast<uint8_t>((i * 2654435761u) >> 13);
  flush(v, noise);

  const Kind kinds[] = {kOptimal, kLinearOwn, kLinearDma, kAhb};
  Img targets[4], sources[4];
  VkDescriptorSet sets[4] = {};
  for (int k = 0; k < 4; k++) {
    if (make_image(v, targets[k], kinds[k], kTarget) && !as_target(v, g, targets[k])) drop(v, targets[k]);
    if (make_image(v, sources[k], kinds[k], kSource)) {
      sets[k] = as_source(v, g, sources[k], noise);
      if (!sets[k]) drop(v, sources[k]);
    }
  }
  if (!targets[0].img || !sources[0].img) {
    say("  no ordinary image: nothing to compare with");
    return;
  }
  // The GPU's clock follows its load, so the cases are not timed one after the other: after
  // two seconds of drawing, every round goes through all of them (every second round from
  // the end), three draws each of which the shortest counts.
  std::vector<Case> cases;
  for (int k = 0; k < 4; k++) {
    if (!targets[k].img) continue;
    cases.push_back({k, 0, 1, 1.0f, {}});
    cases.push_back({k, 0, 30, 1.0f, {}});
  }
  for (float scale : {1.0f, 0.3f, 3.7f})
    for (int k = 0; k < 4; k++)
      if (sources[k].img && !(k == 0 && scale == 1.0f)) cases.push_back({0, k, 30, scale, {}});
  for (int k = 1; k < 4; k++)
    if (sources[k].img) cases.push_back({0, k, 1, 1.0f, {}});
  // The pair a one-memory picture would really be: its own kind as target and as source.
  for (int k = 1; k < 4; k++)
    if (targets[k].img && sources[k].img) cases.push_back({k, k, 30, 1.0f, {}});
  double until = now_ms() + 2000;
  while (now_ms() < until) draw(v, g, targets[0], sets[0], 30, 1.0f);
  const int rounds = 7;
  for (int round = 0; round < rounds; round++) {
    for (size_t i = 0; i < cases.size(); i++) {
      Case& c = cases[round & 1 ? cases.size() - 1 - i : i];
      double best = 1e9;
      for (int k = 0; k < 3; k++) best = std::min(best, draw(v, g, targets[c.target], sets[c.source], c.n, c.scale));
      c.t.push_back(best);
    }
  }
  for (Case& c : cases) {
    std::sort(c.t.begin(), c.t.end());
    say("  into %-44s from %-44s %2d pictures, scale %.1f: %.2f ms (middle of %d rounds; %.2f to %.2f)",
        kind_name(targets[c.target].kind), kind_name(sources[c.source].kind), c.n, static_cast<double>(c.scale),
        c.t[c.t.size() / 2], rounds, c.t.front(), c.t.back());
  }

  // Does the GPU sample what the processor has just written, with no sync? One picture drawn
  // as it is (scale 1, opaque) into an ordinary image, which is then read back.
  if (sources[2].img && sources[2].map && sources[2].sl.rowPitch == kW * 4) {
    Img& src = sources[2];
    Buf back;
    if (plain_buffer(v, back, kLen)) {
      for (size_t n : {static_cast<size_t>(64 * 1024), kLen}) {
        size_t wrong = 0, lines = 0;
        for (int round = 0; round < 6; round++) {
          uint64_t seed = ++g_seed;
          uint8_t* p = src.map + src.sl.offset;
          fill(p, n, seed);
          draw(v, g, targets[0], sets[2], 1, 1.0f, 1.0f);
          image_to_buffer(v, targets[0], back.buf, n);
          invalidate(v, back);
          // Alpha is the draw's own; a colour may be off by one where the filter rounds.
          for (size_t line = 0; line < n / 64; line++, lines++) {
            bool ok = true;
            for (size_t i = line * 64; i < line * 64 + 64; i++)
              if ((i & 3) != 3) ok &= abs(static_cast<int>(back.map[i]) - static_cast<int>(p[i])) <= 1;
            wrong += !ok;
          }
        }
        say("  sampling what the processor wrote into the linear image a moment before, no sync, %zu KiB x 6: %zu of "
            "%zu lines are not what was written", n >> 10, wrong, lines);
      }
      // The pattern is gone: the timings below want the noise back.
      memcpy(src.map + src.sl.offset, noise.map, kLen);
      drop(v, back);
    }
  }

  // What the processor finds after a draw, without and with the sync.
  if (targets[2].img && targets[2].map && targets[2].sl.rowPitch == kW * 4) {
    Img& t = targets[2];
    const uint8_t* p = t.map + t.sl.offset;
    int wrong_plain = 0, wrong_sync = 0;
    for (int round = 0; round < 8; round++) {
      // Alternate between two results the processor can tell apart: no picture, 30 pictures.
      memset(t.map + t.sl.offset, 0x5a, 64 * 1024);
      volatile uint64_t sink = touch(p, 64 * 1024);
      (void)sink;
      draw(v, g, t, sets[0], round & 1 ? 30 : 0, 1.0f);
      for (size_t i = 0; i < 64 * 1024; i += 64) wrong_plain += p[i + 3] == 0x5a;
      dma_sync(t.fd, true, false);
      for (size_t i = 0; i < 64 * 1024; i += 64) wrong_sync += p[i + 3] == 0x5a;
      dma_sync(t.fd, false, false);
    }
    say("  after a draw into the linear image the processor reads %d of %d old lines without a sync, %d with one",
        wrong_plain, 8 * 1024, wrong_sync);
  }

  // Today's way against one memory, for a picture the guest's processor wrote or reads.
  double best, middle;
  timed(7, [&] {
    memcpy(noise.map, g_hot, kLen);
    flush(v, noise);
    buffer_to_image(v, noise.buf, sources[0], kLen);
  }, &best, &middle);
  say("  today, processor to GPU: copy %zu MiB into a staging buffer and from there into the image: %.2f ms (best "
      "%.2f)", kLen >> 20, middle, best);
  timed(7, [&] {
    image_to_buffer(v, targets[0], noise.buf, kLen);
    invalidate(v, noise);
    memcpy(g_cold, noise.map, kLen);
  }, &best, &middle);
  say("  today, GPU to processor: copy the image into a staging buffer and %zu MiB out of it: %.2f ms (best %.2f)",
      kLen >> 20, middle, best);
  if (sources[2].img && sources[2].map) {
    Img& s = sources[2];
    timed(7, [&] {
      dma_sync(s.fd, true, true);
      memcpy(s.map + s.sl.offset, g_hot, kLen);
      dma_sync(s.fd, false, true);
    }, &best, &middle);
    say("  one memory, processor to GPU: write %zu MiB into the image's own memory, with sync: %.2f ms (best %.2f)",
        kLen >> 20, middle, best);
    timed(7, [&] {
      dma_sync(s.fd, true, false);
      memcpy(g_cold, s.map + s.sl.offset, kLen);
      dma_sync(s.fd, false, false);
    }, &best, &middle);
    say("  one memory, GPU to processor: read %zu MiB out of the image's own memory, with sync: %.2f ms (best %.2f)",
        kLen >> 20, middle, best);
  }
  for (int k = 0; k < 4; k++) {
    drop(v, targets[k]);
    drop(v, sources[k]);
  }
  drop(v, noise);
}

// ---- section: place --------------------------------------------------------------------

// Several pictures in one dma-buf, as surfaces lie in one piece of surface memory: one import,
// linear images bound at places inside it.
void place(Vk& v, Buf& ref) {
  say("== place: linear images at places inside one dma-buf");
  if (!v.ext_fd) return;
  const int count = 3;
  VkImage images[count] = {};
  VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  ext.handleTypes = v.fd_type;
  VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.pNext = &ext;
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = kFormat;
  ci.extent = {kW, kH, 1};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_LINEAR;
  ci.usage = kSource;
  ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkMemoryRequirements req = {};
  for (int i = 0; i < count; i++) {
    VkResult r = vkCreateImage(v.dev, &ci, nullptr, &images[i]);
    if (r != VK_SUCCESS) {
      say("  vkCreateImage: %d", r);
      return;
    }
    vkGetImageMemoryRequirements(v.dev, images[i], &req);
  }
  VkMemoryDedicatedRequirements wants = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
  VkMemoryRequirements2 req2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
  req2.pNext = &wants;
  VkImageMemoryRequirementsInfo2 which = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
  which.image = images[0];
  vkGetImageMemoryRequirements2(v.dev, &which, &req2);
  // Each picture begins on a page of its own, one page after the last one's end.
  VkDeviceSize step = (req.size + 4096 + 4095) & ~static_cast<VkDeviceSize>(4095);
  step = (step + req.alignment - 1) / req.alignment * req.alignment;
  size_t whole = static_cast<size_t>(step) * count;
  say("  a picture takes %llu bytes, alignment %llu, memory types 0x%x; its own allocation: %s, %s",
      static_cast<unsigned long long>(req.size), static_cast<unsigned long long>(req.alignment), req.memoryTypeBits,
      wants.requiresDedicatedAllocation ? "REQUIRED" : "not required",
      wants.prefersDedicatedAllocation ? "preferred" : "not preferred");
  // A linear image's rows lie where the driver puts them: an image lies over a surface only
  // where that is the surface's own row length. The widths are ones the guest's surfaces have.
  struct { VkFormat format; const char* name; uint32_t bytes; } formats[] = {
      {VK_FORMAT_R8G8B8A8_UNORM, "RGBA8", 4}, {VK_FORMAT_B8G8R8A8_UNORM, "BGRA8", 4},
      {VK_FORMAT_A2B10G10R10_UNORM_PACK32, "A2BGR10", 4}, {VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F", 8}};
  for (auto& f : formats) {
    std::string line;
    for (uint32_t w : {1u, 150u, 300u, 500u, 856u, 1024u, 1880u, 1888u, 1920u, 1976u, 2016u, 2732u, 4032u}) {
      VkImageCreateInfo one = ci;
      one.format = f.format;
      one.extent = {w, 16, 1};
      VkImage image = VK_NULL_HANDLE;
      char text[48];
      if (vkCreateImage(v.dev, &one, nullptr, &image) != VK_SUCCESS) {
        snprintf(text, sizeof text, " %u:none", w);
      } else {
        VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout sl = {};
        vkGetImageSubresourceLayout(v.dev, image, &sub, &sl);
        snprintf(text, sizeof text, " %u:%llu%s", w, static_cast<unsigned long long>(sl.rowPitch),
                 sl.offset ? "(offset)" : "");
        vkDestroyImage(v.dev, image, nullptr);
      }
      line += text;
    }
    say("  rows of a linear %s image over a dma-buf, width:bytes (%u bytes a pixel):%s", f.name, f.bytes, line.c_str());
  }
  int fd = heap_alloc(whole);
  uint8_t* own = fd >= 0 ? map_fd(fd, whole) : nullptr;
  if (!own) {
    say("  no heap buffer of %zu bytes: %s", whole, strerror(errno));
    return;
  }
  uint32_t bits = fd_type_bits(v, fd) & req.memoryTypeBits;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  VkResult r = VK_ERROR_FORMAT_NOT_SUPPORTED;
  for (uint32_t i = 0; i < v.mp.memoryTypeCount && r != VK_SUCCESS; i++)
    if (bits & (1u << i)) r = import_fd(v, fd, whole, i, &mem);
  say("  one import of %zu bytes for %d pictures: %s (%d)", whole, count, r == VK_SUCCESS ? "taken" : "REFUSED", r);
  if (r != VK_SUCCESS) return;
  for (int i = 0; i < count; i++) {
    r = vkBindImageMemory(v.dev, images[i], mem, step * static_cast<VkDeviceSize>(i));
    if (r != VK_SUCCESS) {
      say("  picture %d at %llu: bind REFUSED (%d)", i, static_cast<unsigned long long>(step * i), r);
      return;
    }
  }
  // The GPU writes a pattern of its own into each; the processor must find each at its place
  // and nothing of it in the page between two.
  memset(own, 0, whole);
  uint64_t seeds[count];
  size_t wrong = 0, spilled = 0;
  for (int i = 0; i < count; i++) {
    Img m;
    m.img = images[i];
    seeds[i] = ++g_seed;
    fill(ref.map, kLen, seeds[i]);
    flush(v, ref);
    buffer_to_image(v, ref.buf, m, kLen);
  }
  for (int i = 0; i < count; i++) {
    VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout sl = {};
    vkGetImageSubresourceLayout(v.dev, images[i], &sub, &sl);
    const uint8_t* at = own + step * static_cast<size_t>(i);
    if (sl.rowPitch == kW * 4) wrong += stale(at + sl.offset, kLen, seeds[i]);
    else say("  picture %d: row pitch %llu", i, static_cast<unsigned long long>(sl.rowPitch));
    for (size_t k = static_cast<size_t>(sl.offset) + kLen; k < step; k++) spilled += at[k] != 0;
  }
  say("  %d pictures written by the GPU, each at its place: %zu of %zu lines wrong, %zu bytes changed between them",
      count, wrong, kLen / 64 * count, spilled);
  // And the other way: the processor writes one, the GPU reads its neighbour and it.
  uint64_t seed = ++g_seed;
  fill(own + step, kLen, seed);
  Img middle, first;
  middle.img = images[1];
  middle.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  first.img = images[0];
  first.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  image_to_buffer(v, middle, ref.buf, kLen);
  invalidate(v, ref);
  size_t a = stale(ref.map, kLen, seed);
  image_to_buffer(v, first, ref.buf, kLen);
  invalidate(v, ref);
  size_t b = stale(ref.map, kLen, seeds[0]);
  say("  the processor writes the second: the GPU reads %zu wrong lines in it and %zu in the first", a, b);
  for (int i = 0; i < count; i++) vkDestroyImage(v.dev, images[i], nullptr);
  vkFreeMemory(v.dev, mem, nullptr);
  munmap(own, whole);
  close(fd);
}

// ---- section: stride -------------------------------------------------------------------

// The row length the system gives an AHardwareBuffer picture: a guest's surface has its own.
void strides() {
  say("== stride: the rows of an AHardwareBuffer RGBA8, in pixels, by width and use");
#ifdef __ANDROID__
  struct { uint64_t usage; const char* name; } uses[] = {
      {kAhbCpu, "processor only"},
      {AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, "sampled only"},
      {AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | kAhbCpu, "sampled + processor"},
      {kAhbGpu | kAhbCpu, "sampled + framebuffer + processor"},
  };
  const uint32_t widths[] = {64, 500, 512, 1024, 1880, 1920, 2016, 2048, 2732, 4096};
  for (auto& u : uses) {
    std::string line;
    for (uint32_t w : widths) {
      AHardwareBuffer_Desc d = {};
      d.width = w;
      d.height = 64;
      d.layers = 1;
      d.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
      d.usage = u.usage;
      AHardwareBuffer* b = nullptr;
      char one[48];
      if (AHardwareBuffer_allocate(&d, &b) != 0) {
        snprintf(one, sizeof one, " %u:none", w);
      } else {
        AHardwareBuffer_Desc got = {};
        AHardwareBuffer_describe(b, &got);
        snprintf(one, sizeof one, " %u:%u", w, got.stride);
        AHardwareBuffer_release(b);
      }
      line += one;
    }
    say("  %-36s%s", u.name, line.c_str());
  }
#else
  say("  not on this system");
#endif
}

// ---- section: alloc --------------------------------------------------------------------

struct Many {
  const char* name;
  std::function<bool(int)> make;
  std::function<void(int)> free;
  std::function<void()> after;  // what makes the memory real, where making alone does not
};

// The most one kind takes is today's pair, 60 x 24 MiB = 1440 MiB. Below this much available
// memory a kind is left out, so that the system has no reason to end another program.
constexpr long kRoomKb = 4096l * 1024;

void many(const Many& k) {
  Mem before = mem_now();
  if (before.available < kRoomKb) {
    say("  %-58s left out: %ld MiB available, under %ld", k.name, before.available / 1024, kRoomKb / 1024);
    return;
  }
  double longest = 0, a = now_ms();
  int made = 0;
  for (int i = 0; i < kMany; i++) {
    double one = now_ms();
    if (!k.make(i)) break;
    made++;
    longest = std::max(longest, now_ms() - one);
  }
  double b = now_ms();
  if (k.after && made) k.after();
  double c = now_ms();
  Mem with = mem_now();
  for (int i = 0; i < made; i++) k.free(i);
  Mem after = mem_now();
  if (!made) {
    say("  %-58s none made", k.name);
    return;
  }
  say("  %-58s %d made in %.0f ms (%.2f ms each, longest %.2f; made real in %.0f ms more)", k.name, made, b - a,
      (b - a) / made, longest, c - b);
  say("      MemAvailable %+ld MiB, own Pss %+ld MiB, own Rss %+ld MiB, own dma-bufs %+ld MiB; meminfo lines moved:%s",
      (with.available - before.available) / 1024, (with.pss - before.pss) / 1024, (with.rss - before.rss) / 1024,
      with.dmabuf < 0 ? 0 : (with.dmabuf - before.dmabuf) / 1024, moved(before, with).c_str());
  say("      after freeing: MemAvailable %+ld MiB against before, own Pss %+ld MiB",
      (after.available - before.available) / 1024, (after.pss - before.pss) / 1024);
}

void allocs(Vk* v) {
  say("== alloc: %d allocations of %zu MiB (%u x %u RGBA8), written once", kMany, kLen >> 20, kW, kH);
  static int fds[kMany];
  static uint8_t* maps[kMany];
  static Img images[kMany];
  auto fd_free = [](int i) {
    if (maps[i]) munmap(maps[i], kLen);
    if (fds[i] >= 0) close(fds[i]);
    maps[i] = nullptr;
    fds[i] = -1;
  };
  auto fd_make = [](int i, int fd) {
    fds[i] = fd;
    maps[i] = fd >= 0 ? map_fd(fd, kLen) : nullptr;
    if (maps[i]) memset(maps[i], i + 1, kLen);
    return maps[i] != nullptr;
  };
  auto clear_all = [v] {
    VkCommandBuffer cb = cb_begin(*v);
    VkClearColorValue colour = {};
    colour.float32[1] = 0.5f;
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (int i = 0; i < kMany; i++) {
      if (!images[i].img) continue;
      to_layout(cb, images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdClearColorImage(cb, images[i].img, images[i].layout, &colour, 1, &range);
    }
    cb_run(*v, cb);
  };
  auto image_free = [v](int i) { drop(*v, images[i]); };

  many({"memfd (a guest's picture today)", [&](int i) { return fd_make(i, memfd(kLen)); }, fd_free, nullptr});
  many({"dma heap buffer", [&](int i) { return fd_make(i, heap_alloc(kLen)); }, fd_free, nullptr});
#ifdef __ANDROID__
  static AHardwareBuffer* ahbs[kMany];
  auto ahb_free = [](int i) {
    if (ahbs[i]) AHardwareBuffer_release(ahbs[i]);
    ahbs[i] = nullptr;
  };
  auto ahb_write = [](AHardwareBuffer* b, int i) {
    uint8_t* p = b ? ahb_lock(b, true) : nullptr;
    if (!p) return false;
    memset(p, i + 1, kLen);
    AHardwareBuffer_unlock(b, nullptr);
    return true;
  };
  many({"AHardwareBuffer BLOB", [&](int i) { return ahb_write(ahbs[i] = ahb_blob(kLen), i); }, ahb_free, nullptr});
  many({"AHardwareBuffer RGBA8 (GPU and processor)",
        [&](int i) { return ahb_write(ahbs[i] = ahb_image(kAhbGpu | kAhbCpu), i); }, ahb_free, nullptr});
#endif
  if (!v) return;
  many({"Vulkan image in GPU memory (the GPU's copy today)",
        [&](int i) { return make_image(*v, images[i], kOptimal, kSource | kTarget, true); }, image_free, clear_all});
  many({"today's pair: memfd and Vulkan image", [&](int i) {
          return fd_make(i, memfd(kLen)) && make_image(*v, images[i], kOptimal, kSource | kTarget, true);
        },
        [&](int i) {
          fd_free(i);
          image_free(i);
        },
        clear_all});
  for (VkImageUsageFlags usage : {kSource | kTarget, kSource}) {
    Img first;
    if (!make_image(*v, first, kLinearDma, usage, true)) continue;
    drop(*v, first);
    many({usage == kSource ? "one memory: dma heap buffer with a linear image (sampled)"
                           : "one memory: dma heap buffer with a linear image over it",
          [&](int i) {
            if (!make_image(*v, images[i], kLinearDma, usage, true)) return false;
            memset(images[i].map, i + 1, kLen);
            return true;
          },
          image_free, nullptr});
    break;
  }
#ifdef __ANDROID__
  many({"one memory: AHardwareBuffer with its image", [&](int i) {
          if (!make_image(*v, images[i], kAhb, kSource | kTarget, true)) return false;
          return ahb_write(images[i].ahb, i);
        },
        image_free, nullptr});
#endif
}

// ---- text by 2 MiB entries -------------------------------------------------------------

// Every guest process maps the shared cache's text, 4 GiB of one set of files, and Linux
// gives each process page tables of its own for what it touches there. An entry that maps
// 2 MiB at once needs no table. The kernel has that for a file nobody writes
// (CONFIG_READ_ONLY_THP_FOR_FS): MADV_COLLAPSE by one process gathers a piece of the file
// into one 2 MiB page in the page cache, and a mapping whose address and file offset agree
// modulo 2 MiB can then have it by one entry. This asks what the device does with a file in
// the app's own directory: who gets such entries, what takes them away again, what it costs.

#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

std::string g_dir;
size_t g_piece = 2u << 20;
size_t g_page = 4096;

uint64_t mixed(uint64_t offset) {
  uint64_t v = offset * 0x9E3779B97F4A7C15ull;
  return v ^ (v >> 29);
}

// A file of len bytes in the app's directory, every 8 bytes their own, on the disk and
// closed. Empty when that fails.
std::string text_file(const char* name, size_t len) {
  std::string path = g_dir + "/" + name;
  int fd = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
  if (fd < 0) {
    say("  %s: %s", path.c_str(), strerror(errno));
    return "";
  }
  std::vector<uint8_t> block(1 << 20);
  bool ok = true;
  for (size_t at = 0; ok && at < len; at += block.size()) {
    for (size_t i = 0; i < block.size(); i += 8) {
      uint64_t v = mixed(at + i);
      memcpy(&block[i], &v, 8);
    }
    for (size_t done = 0; ok && done < block.size();) {
      ssize_t n = write(fd, &block[done], block.size() - done);
      if (n <= 0) ok = false;
      else done += static_cast<size_t>(n);
    }
  }
  if (!ok) say("  %s: writing: %s", path.c_str(), strerror(errno));
  if (fsync(fd) < 0) say("  %s: fsync: %s", path.c_str(), strerror(errno));
  close(fd);
  if (!ok) unlink(path.c_str());
  return ok ? path : "";
}

// Maps len bytes of the file from offset off, at an address that is `shift` bytes past one
// that agrees with the offset modulo 2 MiB. Only system calls: a forked child uses it too.
uint8_t* map_text(int fd, size_t off, size_t len, int prot, int flags, size_t shift) {
  size_t room = len + 3 * g_piece;
  void* r = mmap(nullptr, room, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (r == MAP_FAILED) return nullptr;
  uintptr_t a = (reinterpret_cast<uintptr_t>(r) + g_piece - 1) & ~(g_piece - 1);
  a += off % g_piece + shift;
  void* p = mmap(reinterpret_cast<void*>(a), len, prot, flags | MAP_FIXED, fd, static_cast<off_t>(off));
  return p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
}

long faults_now() {
  rusage u = {};
  getrusage(RUSAGE_SELF, &u);
  return u.ru_minflt;
}

// Reads a byte of every page. The sum says whether the file's own bytes were read.
uint64_t read_pages(const uint8_t* p, size_t len) {
  const volatile uint8_t* v = p;
  uint64_t sum = 0;
  for (size_t i = 0; i < len; i += g_page) sum += v[i];
  return sum;
}

uint64_t pages_wanted(size_t off, size_t len) {
  uint64_t sum = 0;
  for (size_t i = 0; i < len; i += g_page) sum += mixed(off + i) & 0xff;
  return sum;
}

// What /proc/PID/smaps says of the mappings that lie inside [at, at + len), in kB.
struct Range {
  long rss = 0, by_piece = 0, dirty = 0;
  int areas = 0;
};

Range range_of(pid_t pid, const uint8_t* at, size_t len) {
  Range r;
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/smaps", static_cast<int>(pid));
  FILE* f = fopen(path, "r");
  if (!f) return r;
  uintptr_t lo = reinterpret_cast<uintptr_t>(at), hi = lo + len;
  bool in = false;
  char line[512];
  while (fgets(line, sizeof line, f)) {
    unsigned long a, b;
    char next;
    long v;
    if (sscanf(line, "%lx-%lx%c", &a, &b, &next) == 3 && next == ' ') {
      in = a >= lo && b <= hi;
      if (in) r.areas++;
    } else if (!in) {
    } else if (sscanf(line, "Rss: %ld", &v) == 1) {
      r.rss += v;
    } else if (sscanf(line, "FilePmdMapped: %ld", &v) == 1) {
      r.by_piece += v;
    } else if (sscanf(line, "Private_Dirty: %ld", &v) == 1) {
      r.dirty += v;
    }
  }
  fclose(f);
  return r;
}

long table_kb() { return kb_of(read_kb("/proc/self/status"), "VmPTE"); }
long huge_kb() { return kb_of(read_kb("/proc/meminfo"), "FileHugePages"); }

// MADV_COLLAPSE for every whole 2 MiB piece of the mapping, one call a piece: a call over
// all of them names only the last piece that failed.
struct Collapsed {
  int pieces = 0, done = 0, error = 0;
  double ms = 0, slowest = 0;
};

Collapsed collapse(uint8_t* p, size_t len) {
  Collapsed c;
  uintptr_t lo = (reinterpret_cast<uintptr_t>(p) + g_piece - 1) & ~(g_piece - 1);
  uintptr_t hi = (reinterpret_cast<uintptr_t>(p) + len) & ~(g_piece - 1);
  double began = now_ms();
  for (uintptr_t a = lo; a < hi; a += g_piece) {
    c.pieces++;
    double t = now_ms();
    int r = -1;
    // EAGAIN is the kernel's "not now, ask again" (a page was busy).
    for (int tries = 0; tries < 3 && r < 0; tries++) {
      r = madvise(reinterpret_cast<void*>(a), g_piece, MADV_COLLAPSE);
      if (r < 0 && errno != EAGAIN) break;
    }
    if (r == 0) c.done++;
    else if (!c.error) c.error = errno;
    c.slowest = std::max(c.slowest, now_ms() - t);
  }
  c.ms = now_ms() - began;
  return c;
}

std::string collapsed_text(const Collapsed& c) {
  char text[160];
  int n = snprintf(text, sizeof text, "MADV_COLLAPSE %d of %d pieces in %.1f ms (slowest %.1f)", c.done, c.pieces, c.ms,
                   c.slowest);
  if (c.error) snprintf(text + n, sizeof text - static_cast<size_t>(n), ", first refusal: %s", strerror(c.error));
  return text;
}

void sys_line(const char* path) {
  FILE* f = fopen(path, "r");
  char line[256] = "";
  if (!f) {
    say("  %s: %s", path, strerror(errno));
    return;
  }
  if (fgets(line, sizeof line, f)) line[strcspn(line, "\n")] = 0;
  fclose(f);
  say("  %s: %s", path, line);
}

// One mapping of a new file of 8 MiB: is it collapsed, and does this mapping get the entries?
void thp_case(const char* what, size_t off, int prot, int flags, size_t shift, bool writer) {
  size_t file_len = 8u << 20, len = file_len - off - (off ? g_piece / 2 : 0);
  std::string path = text_file("thp-case", file_len);
  if (path.empty()) return;
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  int w = writer ? open(path.c_str(), O_RDWR | O_CLOEXEC) : -1;
  uint8_t* p = fd < 0 ? nullptr : map_text(fd, off, len, prot, flags, shift);
  if (!p) {
    say("  %-46s no mapping: %s", what, strerror(errno));
  } else {
    long huge = huge_kb();
    bool right = read_pages(p, len) == pages_wanted(off, len);
    Collapsed c = collapse(p, len);
    right = right && read_pages(p, len) == pages_wanted(off, len);
    Range r = range_of(getpid(), p, len);
    say("  %-46s %s; mapped by 2 MiB entries %ld of %ld kB; FileHugePages %+ld kB%s", what, collapsed_text(c).c_str(),
        r.by_piece, r.rss, huge_kb() - huge, right ? "" : "; WRONG BYTES READ");
    munmap(p, len);
  }
  if (w >= 0) close(w);
  if (fd >= 0) close(fd);
  unlink(path.c_str());
}

struct ChildSays {
  long faults;
  uint64_t at, sum;
};

void thp() {
  say("== thp: a file's text mapped by 2 MiB entries");
  long page = sysconf(_SC_PAGESIZE);
  if (page > 0) g_page = static_cast<size_t>(page);
  long piece = number_in("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size");
  if (piece > 0) g_piece = static_cast<size_t>(piece);
  say("  a page is %zu bytes, a piece %zu KiB", g_page, g_piece >> 10);
  sys_line("/sys/kernel/mm/transparent_hugepage/enabled");
  sys_line("/sys/kernel/mm/transparent_hugepage/defrag");
  sys_line("/sys/kernel/mm/transparent_hugepage/khugepaged/pages_collapsed");
  struct statfs fs = {};
  if (statfs(g_dir.c_str(), &fs) == 0) say("  the file system of %s: type 0x%lx", g_dir.c_str(), static_cast<unsigned long>(fs.f_type));
  Lines info = read_kb("/proc/meminfo");
  say("  meminfo before: FileHugePages %ld kB, FilePmdMapped %ld kB, ShmemHugePages %ld kB, AnonHugePages %ld kB",
      kb_of(info, "FileHugePages"), kb_of(info, "FilePmdMapped"), kb_of(info, "ShmemHugePages"),
      kb_of(info, "AnonHugePages"));

  // The main case, as ikernel maps the cache's text: read and execute, private, the file
  // opened for reading only.
  const size_t len = 32 * g_piece;
  std::string path = text_file("thp-text", len);
  if (path.empty()) return;
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  long tables = table_kb(), huge = huge_kb();
  uint8_t* text = fd < 0 ? nullptr : map_text(fd, 0, len, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0);
  if (!text) {
    say("  no mapping of %s: %s", path.c_str(), strerror(errno));
    if (fd >= 0) close(fd);
    unlink(path.c_str());
    return;
  }
  const uint64_t wanted_sum = pages_wanted(0, len);
  long faults = faults_now();
  uint64_t sum = read_pages(text, len);
  Range r = range_of(getpid(), text, len);
  say("  %zu MiB read and execute, private, every page read: %ld faults, %ld kB there, %ld kB by 2 MiB entries, "
      "page tables %+ld kB%s",
      len >> 20, faults_now() - faults, r.rss, r.by_piece, table_kb() - tables, sum == wanted_sum ? "" : "; WRONG BYTES");
  int advice = madvise(text, len, MADV_HUGEPAGE);
  say("  madvise(MADV_HUGEPAGE): %s", advice < 0 ? strerror(errno) : "taken");
  Collapsed c = collapse(text, len);
  faults = faults_now();
  sum = read_pages(text, len);
  r = range_of(getpid(), text, len);
  say("  %s", collapsed_text(c).c_str());
  say("  after it, every page read: %ld faults, %ld kB by 2 MiB entries, page tables %+ld kB against before the "
      "mapping, FileHugePages %+ld kB%s",
      faults_now() - faults, r.by_piece, table_kb() - tables, huge_kb() - huge, sum == wanted_sum ? "" : "; WRONG BYTES");
  const bool collapsed = c.done > 0;

  // A second process: first with the mapping it was forked with (a fork copies no tables of
  // a file's mapping), then with a mapping it makes itself. It makes no madvise call.
  int up[2], down[2];
  if (pipe(up) == 0 && pipe(down) == 0) {
    pid_t child = fork();
    if (child == 0) {
      // Only system calls from here: the other threads of this process are not in the child.
      char go;
      long f0 = faults_now();
      ChildSays s = {0, reinterpret_cast<uint64_t>(text), read_pages(text, len)};
      s.faults = faults_now() - f0;
      if (write(up[1], &s, sizeof s) != sizeof s || read(down[0], &go, 1) != 1) _exit(1);
      munmap(text, len);
      uint8_t* own = map_text(fd, 0, len, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0);
      if (!own) _exit(2);
      f0 = faults_now();
      s = {0, reinterpret_cast<uint64_t>(own), read_pages(own, len)};
      s.faults = faults_now() - f0;
      if (write(up[1], &s, sizeof s) != sizeof s || read(down[0], &go, 1) != 1) _exit(1);
      _exit(0);
    }
    close(up[1]);
    close(down[0]);
    const char* which[] = {"a forked process, the mapping it was born with", "the same process, a mapping of its own"};
    for (int i = 0; child > 0 && i < 2; i++) {
      ChildSays s;
      if (read(up[0], &s, sizeof s) != sizeof s) {
        say("  %s: the process ended before it answered", which[i]);
        break;
      }
      Range cr = range_of(child, reinterpret_cast<const uint8_t*>(s.at), len);
      say("  %s, every page read: %ld faults, %ld kB there, %ld kB by 2 MiB entries%s", which[i], s.faults, cr.rss,
          cr.by_piece, s.sum == wanted_sum ? "" : "; WRONG BYTES");
      if (write(down[1], "g", 1) != 1) break;
    }
    if (child < 0) say("  fork: %s", strerror(errno));
    close(up[0]);
    close(down[1]);
    int status = 0;
    if (child > 0) waitpid(child, &status, 0);
  }

  // A write into one page of the text, as ikernel's patches of a process's text are.
  {
    uint8_t* at = text + 5 * g_piece + 3 * g_page;
    long before_tables = table_kb();
    int a = mprotect(at, g_page, PROT_READ | PROT_WRITE);
    if (a == 0) at[0] ^= 1;
    int b = mprotect(at, g_page, PROT_READ | PROT_EXEC);
    r = range_of(getpid(), text, len);
    say("  one page of it written (mprotect %s): %ld kB by 2 MiB entries, private dirty %ld kB, %d areas, page tables "
        "%+ld kB",
        a < 0 || b < 0 ? strerror(errno) : "taken", r.by_piece, r.dirty, r.areas, table_kb() - before_tables);
    Collapsed again = collapse(text + 5 * g_piece, g_piece);
    r = range_of(getpid(), text, len);
    say("  that piece once more: %s; %ld kB by 2 MiB entries", collapsed_text(again).c_str(), r.by_piece);
  }

  // What takes the 2 MiB pages out of the page cache again.
  munmap(text, len);
  say("  unmapped: FileHugePages %+ld kB against the beginning", huge_kb() - huge);
  int advised = posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
  say("  the file's pages dropped from the page cache (posix_fadvise %s): FileHugePages %+ld kB",
      advised ? strerror(advised) : "taken", huge_kb() - huge);
  text = map_text(fd, 0, len, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0);
  if (text) {
    faults = faults_now();
    sum = read_pages(text, len);
    r = range_of(getpid(), text, len);
    say("  mapped and read again: %ld faults, %ld kB by 2 MiB entries%s", faults_now() - faults, r.by_piece,
        sum == wanted_sum ? "" : "; WRONG BYTES");
    c = collapse(text, len);
    r = range_of(getpid(), text, len);
    say("  %s; %ld kB by 2 MiB entries", collapsed_text(c).c_str(), r.by_piece);
    int w = open(path.c_str(), O_RDWR | O_CLOEXEC);
    usleep(100 * 1000);
    r = range_of(getpid(), text, len);
    say("  the file opened for writing by someone (%s), nothing written: %ld kB there, %ld kB by 2 MiB entries, "
        "FileHugePages %+ld kB",
        w < 0 ? strerror(errno) : "opened", r.rss, r.by_piece, huge_kb() - huge);
    if (w >= 0) close(w);
    sum = read_pages(text, len);
    if (sum != wanted_sum) say("  WRONG BYTES after that");
    munmap(text, len);
  }
  close(fd);
  unlink(path.c_str());

  say("  other mappings, a new file of 8 MiB each%s:", collapsed ? "" : " (the main case got no piece)");
  thp_case("read and execute, private (as above)", 0, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0, false);
  thp_case("read only, private", 0, PROT_READ, MAP_PRIVATE, 0, false);
  thp_case("read and execute, shared", 0, PROT_READ | PROT_EXEC, MAP_SHARED, 0, false);
  thp_case("from offset 1 MiB, address agreeing with it", 1u << 20, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0, false);
  thp_case("address one page off the offset", 0, PROT_READ | PROT_EXEC, MAP_PRIVATE, g_page, false);
  thp_case("while the file is open for writing", 0, PROT_READ | PROT_EXEC, MAP_PRIVATE, 0, true);
  sys_line("/sys/kernel/mm/transparent_hugepage/khugepaged/pages_collapsed");
  say("  FileHugePages at the end: %+ld kB against the beginning", huge_kb() - huge);
}

// ---- all of it -------------------------------------------------------------------------

std::string probe(const char* directory, const char* what) {
  g_what = what && *what ? what : "all";
  std::string path = std::string(directory) + "/memprobe.txt";
  g_file = fopen(path.c_str(), "w");
  g_dir = directory;
  say("memprobe: %s; a picture is %u x %u RGBA8 = %zu MiB", g_what.c_str(), kW, kH, kLen >> 20);
  Mem start = mem_now();
  say("  MemTotal %ld MiB, MemAvailable %ld MiB, own Pss %ld MiB", kb_of(start.info, "MemTotal") / 1024,
      start.available / 1024, start.pss / 1024);
  g_hot = anon(kLen);
  g_cold = anon(kLen);
  if (!g_hot || !g_cold) {
    say("no memory");
    return g_out;
  }
  fill(g_hot, kLen, 1);
  memset(g_cold, 1, kLen);
  double began = now_ms();
  pin();
  opens();
  if (wanted("cpu")) cpu();
  if (wanted("stride")) strides();
  bool vulkan = wanted("types") || wanted("buffer") || wanted("image") || wanted("place") || wanted("draw") ||
                wanted("alloc");
  Vk v;
  Buf ref;
  if (vulkan) {
    say("== Vulkan");
    vulkan = vk_open(v) && plain_buffer(v, ref, kLen);
    if (!vulkan) say("  no Vulkan: its sections are left out");
  }
  if (vulkan && wanted("types")) types(v);
  if (vulkan && wanted("buffer")) buffer(v, ref);
  if (vulkan && wanted("image")) image(v, ref);
  if (vulkan && wanted("place")) place(v, ref);
  if (vulkan && wanted("draw")) draws(v);
  if (wanted("alloc")) allocs(vulkan ? &v : nullptr);
  if (wanted("thp")) thp();
  Mem end = mem_now();
  say("memprobe: done in %.0f s; MemAvailable %ld MiB, own Pss %ld MiB", (now_ms() - began) / 1e3,
      end.available / 1024, end.pss / 1024);
  if (g_file) fclose(g_file);
  g_file = nullptr;
  return g_out;
}

}  // namespace

#ifdef __ANDROID__
extern "C" JNIEXPORT jstring JNICALL Java_dev_pision_memprobe_Run_probe(JNIEnv* env, jclass, jstring directory,
                                                                         jstring what) {
  const char* d = env->GetStringUTFChars(directory, nullptr);
  const char* w = env->GetStringUTFChars(what, nullptr);
  std::string text = probe(d, w);
  env->ReleaseStringUTFChars(directory, d);
  env->ReleaseStringUTFChars(what, w);
  return env->NewStringUTF(text.c_str());
}
#else
int main(int argc, char** argv) {
  probe(".", argc > 1 ? argv[1] : "all");
  return 0;
}
#endif
