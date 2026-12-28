// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pision's functions of proc.h that read or change proc.cpp's own table: who may do what (installed_app,
// entitled), services with nothing to do (idle_exit.h) and the jetsam state of a process. proc.cpp
// includes this file once, at the end of namespace idroid::proc. It is not compiled by itself: g, Proc,
// Wakes and the kill helpers are proc.cpp's, and no header gives them out.

void wake_watchers(const int32_t* pids, int n) {
  if (!g || n <= 0) return;
  Wakes w;
  {
    shm::Hold h(g->lock);
    for (int i = 0; i < n; ++i)
      if (const Proc* p = by_pid(pids[i])) w.add(*p);
    w.bump();
  }
  w.send();
}

bool installed_app() { return strstr(self().path, kAppsDir) != nullptr; }

bool outside_firmware(const char* path) {
  constexpr char kData[] = "/System/Volumes/Data";
  if (!strncmp(path, kData, sizeof kData - 1)) path += sizeof kData - 1;
  if (strncmp(path, "/private/var/", 13) && strncmp(path, "/var/", 5)) return false;
  // Of the apps there, some are the firmware's: fwprep, which put them there, lists their containers.
  const char* app = strstr(path, kAppsDir);
  if (!app) return true;
  app += sizeof kAppsDir - 1;
  constexpr size_t kUuid = 36;
  if (strnlen(app, kUuid + 1) <= kUuid || app[kUuid] != '/' || memchr(app, '\n', kUuid)) return true;
  char host[path::kMax];
  if (path::resolve("/System/Library/Caches/idroid/firmware-apps", true, host) != 0) return true;
  const int fd = open(host, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return true;
  char list[256 * (kUuid + 1)];
  const ssize_t n = read(fd, list, sizeof list);
  close(fd);
  for (ssize_t at = 0; at + static_cast<ssize_t>(kUuid) < n; at += kUuid + 1)
    if (!memcmp(list + at, app, kUuid) && list[at + kUuid] == '\n') return false;
  return true;
}

bool entitled(std::initializer_list<const char*> keys) {
  if (cred().euid == 0) return true;
  if (outside_firmware(self().path)) return false;
  char value[16];
  for (const char* key : keys)
    if (trap::entitlement(self().path, key, value, sizeof value)) return true;
  return false;
}

namespace {
int64_t steady_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

int idle_control(int32_t pid, int flavor, uint32_t flags, uint32_t* answer) {
  if (!g) return d::ESRCH_;
  const bool own = pid == self().pid;
  bool kill = false;
  pid_t host = 0;
  int error = 0;
  {
    shm::Hold h(g->lock);
    Proc* p = by_pid(pid);
    if (!p) return d::ESRCH_;
    if (flavor == idle_exit::kFlavorGet) {  // of one that has ended, too
      *answer = idle_exit::get(p->idle);
      return 0;
    }
    if (p->exited) return d::EBUSY_;
    if (pid == 1) return d::EPERM_;
    host = p->host_pid;
    if (flavor == idle_exit::kFlavorTrack) {
      if (!own && p->ppid != self().pid && self().cred.euid != 0) return d::EPERM_;
      error = idle_exit::track(&p->idle, flags, steady_ns(), &kill);
    } else if (flavor == idle_exit::kFlavorSet) {
      error = idle_exit::set(&p->idle, own, flags != 0, steady_ns(), &kill);
    } else if (flavor == idle_exit::kFlavorClear) {
      error = idle_exit::clear(&p->idle, flags);
    } else {
      return d::EINVAL_;
    }
  }
  if (kill && host > 0 && sigkill_from(pid, host, self().pid) == 0 && !own) wake_after_kill(pid, host);
  return error;
}

bool idle_state(int32_t pid, idle_exit::State* out) {
  if (!g) return false;
  shm::Hold h(g->lock);
  const Proc* p = by_pid(pid);
  if (!p) return false;
  *out = p->idle;
  return true;
}

int idle_services(idle_exit::Service* out) {
  if (!g) return 0;
  int n = 0;
  shm::Hold h(g->lock);
  for (const auto& p : g->procs) {
    if (!p.used || p.exited || p.killed || p.host_pid <= 0 || p.pid == 1 || !(p.idle.flags & idle_exit::kTrack)) continue;
    out[n] = {p.pid, p.host_pid, idle_exit::may_exit(p.idle), p.idle.since_ns, p.idle.enrolled_ns, {}};
    snprintf(out[n].path, sizeof out[n].path, "%s", p.path);
    ++n;
  }
  return n;
}

bool service_awaited(const idle_exit::Service& s) {
  if (!g) return false;
  int task = -1;
  {
    shm::Hold h(g->lock);
    const Proc* p = by_pid(s.pid);
    if (p && !p->exited && p->host_pid == s.host) task = p->task;
  }
  return ipc::task_awaited(task, s.pid);
}

bool end_idle_service(const idle_exit::Service& s) {
  if (!g) return false;
  {
    shm::Hold h(g->lock);
    Proc* p = by_pid(s.pid);
    if (!p || p->exited || p->host_pid != s.host || p->idle.since_ns != s.since_ns || !idle_exit::may_exit(p->idle))
      return false;  // something to do, or gone
    p->idle.ending = true;  // from here on it cannot take up anything: "dirty" is refused
  }
  return sigkill_from(s.pid, s.host, kKilledForIdleness) == 0;
}

bool jetsam_ended(int32_t pid, uint32_t* cause) {
  if (!g) return false;
  shm::Hold h(g->lock);
  const Proc* p = by_pid(pid);
  if (!p || p->killed_by >= 0 || !WIFSIGNALED(p->status)) return false;
  if (p->killed_by == kKilledForIdleness) *cause = idle_exit::kReasonIdleExit;
  else *cause = idle_exit::kReasonGeneric;
  return true;
}

bool get_memorystatus(int32_t pid, memorystatus::State* out) {
  if (!g || !out) return false;
  shm::Hold h(g->lock);
  const Proc* p = by_pid(pid);
  if (!p || p->exited) return false;
  *out = p->jetsam;
  return true;
}

bool set_jetsam_priority(int32_t pid, int32_t priority, uint64_t user_data) {
  if (!g) return false;
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p || p->exited) return false;
  memorystatus::apply_priority(&p->jetsam, priority, user_data);
  return true;
}

bool set_memlimit(int32_t pid, int32_t xnu_active_mb, int32_t xnu_inactive_mb) {
  if (!g) return false;
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p || p->exited) return false;
  memorystatus::apply_limits(&p->jetsam, xnu_active_mb, xnu_inactive_mb);
  return true;
}

uint32_t self_exec_gen() { return g_exec_gen.load(std::memory_order_relaxed); }

uint64_t update_footprint_peak(int32_t pid, uint64_t fp) {
  if (!g || pid <= 0) return fp;
  shm::Hold h(g->lock);
  Proc* p = by_pid(pid);
  if (!p || p->exited) return fp;
  uint64_t prev = p->footprint_peak.load(std::memory_order_relaxed);
  while (fp > prev && !p->footprint_peak.compare_exchange_weak(prev, fp, std::memory_order_relaxed)) {}
  return prev > fp ? prev : fp;
}
