// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the page tables an idle process gives back (kernel/vision_tables.h, and vm.cpp's
// remap_ro_cache): the rules of who is told, which pieces of a mapping can go, and that mapping
// them again frees their tables and loses nothing, with a file mapped as the shared cache is.
//   scripts/test-host.sh
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/identity.h"
#include "../../kernel/log.h"
#include "../../kernel/memobj.h"
#include "../../kernel/vision_tables.h"
#include "../../kernel/vm.h"

namespace idroid {

uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  abort();
}

namespace identity {
bool mac() { return false; }
}  // namespace identity

namespace memobj {
bool prepare_write(uint64_t, uint64_t) { return false; }
void forget_region(uint64_t, uint64_t) {}
void note_fresh(uint64_t, uint64_t) {}
void on_unmap(uint64_t, uint64_t) {}
void on_protect(uint64_t, uint64_t, int) {}
void reset_local() {}
bool region(uint64_t, Region*) { return false; }
}  // namespace memobj

}  // namespace idroid

using namespace idroid;
using namespace idroid::vision;

namespace {

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

constexpr uint64_t kPiece = kTablesPiece;
constexpr int kPieces = 8;
constexpr uint64_t kAt = vm::kGuestLo + (2ull << 30) + kPiece - 0x4000;  // a mapping that begins inside a piece
constexpr uint64_t kLen = kPieces * kPiece + 0x8000;                     // and ends inside one
constexpr uint64_t kFirst = kAt + 0x4000;                                 // its first whole piece

uint8_t byte_at(uint64_t file_offset) { return static_cast<uint8_t>(file_offset * 7 / 4096 + file_offset % 251); }

// The pages of piece `p` that are mapped, and those of them that are the process's own.
void pages_of(int p, int* mapped, int* own) {
  const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
  static uint64_t entries[kPiece / 4096];
  const int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
  const size_t n = kPiece / page;
  *mapped = *own = 0;
  if (pread(fd, entries, n * 8, static_cast<off_t>((kFirst + p * kPiece) / page * 8)) == static_cast<ssize_t>(n * 8))
    for (size_t i = 0; i < n; ++i) {
      if (entries[i] & (kPagePresent | kPageSwapped)) ++*mapped;
      if ((entries[i] & kPageSwapped) || own_in_memory(entries[i])) ++*own;
    }
  close(fd);
}

// The lines of /proc/self/maps that name `file`.
int mappings_of(const char* file) {
  FILE* maps = fopen("/proc/self/maps", "re");
  char line[1024];
  int n = 0;
  while (maps && fgets(line, sizeof line, maps)) n += strstr(line, file) != nullptr;
  if (maps) fclose(maps);
  return n;
}

int64_t tables_kb() {
  char text[4096] = "";
  const int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  const ssize_t n = read(fd, text, sizeof text - 1);
  close(fd);
  const char* at = n > 0 ? strstr(text, "\nVmPTE:") : nullptr;
  return at ? strtoll(at + 7, nullptr, 10) : -1;
}

bool bytes_right(uint64_t skip_page) {
  const auto* p = reinterpret_cast<const volatile uint8_t*>(kAt);
  for (uint64_t off = 0; off < kLen; off += 1024)
    if (off / 4096 != skip_page / 4096 && p[off] != byte_at(off + 0x4000)) return false;
  return true;
}

void rules() {
  // `looks` more looks at a process that has used `ticks` and has `kb`; what the last of them said.
  const auto rest = [](TablesSeen* s, int32_t host, uint64_t ticks, int64_t kb, int looks) {
    bool due = false;
    for (int i = 0; i < looks; ++i) due = tables_due(s, host, ticks, kb);
    return due;
  };
  TablesSeen s{};
  check(!tables_due(&s, 7, 5, 2000), "a process just seen is not idle");
  check(!rest(&s, 7, 5, 2000, kTablesIdleLooks - 1), "nor at the looks of the next minute but the last");
  check(tables_due(&s, 7, 5, 2000), "after a minute without processor time it is");
  check(tables_due(&s, 7, 5, 2000), "and stays so until it is told");
  tables_told(&s);
  check(!tables_due(&s, 7, 5, 900) && s.rest_kb == 900, "what it has at the look after is what its turn left it");
  check(!tables_due(&s, 7, 6, 1500), "one that works again is not idle");
  check(!rest(&s, 7, 6, 1500, kTablesIdleLooks - 1) && s.rest_kb == 900 && tables_due(&s, 7, 6, 1500),
        "what it mapped as it worked within the minute it gives back at its next rest");
  tables_told(&s);
  check(!tables_due(&s, 7, 6, 900) && !tables_due(&s, 7, 7, 1300) && !rest(&s, 7, 7, 1300, kTablesIdleLooks + 2),
        "with 400 KiB more than its turn left it, it is not worth another");
  check(!tables_due(&s, 7, 8, 1500) && !rest(&s, 7, 8, 1500, kTablesIdleLooks - 1) && tables_due(&s, 7, 8, 1500),
        "with 600 KiB more it is");
  check(!tables_due(&s, 8, 7, 1500) && s.rest_kb == 0, "another host process in its place starts afresh");
  {
    TablesSeen late{};
    rest(&late, 9, 1, 2000, kTablesIdleLooks + 1);
    tables_told(&late);
    tables_not_taken(&late);
    check(!tables_due(&late, 9, 1, 2000) && late.rest_kb == 0,
          "one that had not looked by the next look has had no turn");
    check(!rest(&late, 9, 1, 2000, kTablesIdleLooks - 2) && tables_due(&late, 9, 1, 2000),
          "and is told again after its next rest");
  }
  {
    TablesSeen never{};
    check(!rest(&never, 9, 1, 300, kTablesIdleLooks + 3), "one with few tables is never told");
  }
  {
    TablesClient c[kTablesPerLook + 3];
    for (int i = 0; i < kTablesPerLook + 3; ++i) c[i] = {100 + i, i, 1000 + i};
    check(tables_choose(c, kTablesPerLook + 3) == kTablesPerLook && c[0].pid == 100 + kTablesPerLook + 2 &&
              c[kTablesPerLook - 1].pid == 103,
          "at one look the largest are told, and no more than that many");
    check(tables_choose(c, 2) == 2, "fewer are all told");
  }
  {
    // Six pieces of four pages: nothing, a file's, a file's with one of its own, a file's, a file's with one swapped
    // out, a file's.
    const uint64_t f = kPagePresent | kPageFile, o = kPagePresent, w = kPageSwapped;
    const uint64_t e[24] = {0, 0, 0, 0, f, 0, 0, f, f, o, 0, 0, 0, f, 0, 0, f, f, w, f, f, f, f, f};
    int runs = 0, first[3], last[3];
    tables_runs(e, 6, 4, [&](int a, int b) { if (runs < 3) first[runs] = a, last[runs] = b; ++runs; });
    check(runs == 3 && first[0] == 1 && last[0] == 2 && first[1] == 3 && last[1] == 4 && first[2] == 5 && last[2] == 6,
          "the pieces to give back have pages mapped and none of the process's own");
    const uint64_t all[8] = {f, f, f, f, f, f, f, f};
    runs = 0;
    tables_runs(all, 2, 4, [&](int a, int b) { runs += a == 0 && b == 2 ? 1 : 10; });
    check(runs == 1, "pieces side by side are one run");
    const uint64_t none[8] = {1ull << 55, 0, 1ull << 56, 0, 0, 0, 0, kPageFile};
    runs = 0;
    tables_runs(none, 2, 4, [&](int, int) { ++runs; });
    check(runs == 0, "a piece with no page mapped is none, whatever else its entries say");
  }
  {
    char code[] = "1c4a00000-1c8a00000 r-xp 00a00000 fd:01 1234 /data/root/a cache/dyld_shared_cache_arm64e.07\n";
    char data[] = "1c4a00000-1c8a00000 rw-p 00a00000 fd:01 1234 /data/root/x\n";
    char shared[] = "1c4a00000-1c8a00000 r--s 00a00000 fd:01 1234 /data/root/x\n";
    char anon[] = "1c4a00000-1c8a00000 r--p 00000000 00:00 0 \n";
    char named[] = "1c4a00000-1c8a00000 r--p 00000000 00:00 0                          [anon:scudo]\n";
    char none[] = "1c4a00000-1c8a00000 ---p 00a00000 fd:01 1234 /data/root/x\n";
    TablesMapping m{};
    check(parse_tables_mapping(code, &m) && m.lo == 0x1c4a00000 && m.hi == 0x1c8a00000 && m.offset == 0xa00000 &&
              m.exec && !strcmp(m.path, "/data/root/a cache/dyld_shared_cache_arm64e.07"),
          "a private mapping of a file that cannot be written is one to look at, with its file's name");
    check(!parse_tables_mapping(data, &m) && !parse_tables_mapping(shared, &m) && !parse_tables_mapping(anon, &m) &&
              !parse_tables_mapping(named, &m) && !parse_tables_mapping(none, &m),
          "one that can be written, a shared one, one of no file and one that cannot be read are not");
  }
}

// In a child: the mapping is made, used and given back there.
int mapped() {
  failures = 0;
  char name[] = "./visiontablestest-XXXXXX";
  const int fd = mkstemp(name);
  if (fd < 0) return printf("FAIL no file here: %s\n", strerror(errno)), 1;
  {
    static uint8_t block[1 << 16];
    for (uint64_t off = 0; off < kLen + 0x4000; off += sizeof block) {
      for (uint64_t i = 0; i < sizeof block; ++i) block[i] = byte_at(off + i);
      if (write(fd, block, sizeof block) != static_cast<ssize_t>(sizeof block)) return printf("FAIL short file\n"), 1;
    }
  }
  if (mmap(reinterpret_cast<void*>(kAt), kLen, PROT_READ, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0x4000) !=
      reinterpret_cast<void*>(kAt))
    return printf("FAIL no mapping there: %s\n", strerror(errno)), 1;
  // Beside it a mapping of the same file that is no part of the kept ranges.
  const uint64_t other = kAt + 64 * kPiece + 0x4000;
  if (mmap(reinterpret_cast<void*>(other), 2 * kPiece, PROT_READ, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0) !=
      reinterpret_cast<void*>(other))
    return printf("FAIL no second mapping: %s\n", strerror(errno)), 1;
  tables_cache_file(name, fd);
  // Two fresh mappings can join even on a host that leaves a piece mapped anew apart from
  // its neighbours. Try what tables_give_back does, with a private page in the piece before it.
  auto* const trial = reinterpret_cast<uint8_t*>(kAt + 128 * kPiece);
  if (mmap(trial, 3 * kPiece, PROT_READ, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0) != trial ||
      mprotect(trial + 0x4000, 0x4000, PROT_READ | PROT_WRITE) != 0)
    return printf("FAIL cannot set up mapping probe: %s\n", strerror(errno)), 1;
  trial[0x4000] = 1;
  if (mprotect(trial + 0x4000, 0x4000, PROT_READ) != 0)
    return printf("FAIL cannot restore mapping probe: %s\n", strerror(errno)), 1;
  const int lines = mappings_of(name + 2);
  if (mmap(trial + kPiece, kPiece, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, kPiece) != trial + kPiece)
    return printf("FAIL cannot remap probe: %s\n", strerror(errno)), 1;
  const bool joins = mappings_of(name + 2) == lines;
  munmap(trial, 3 * kPiece);
  close(fd);
  check(g_tables_cache_files.size() == 1 && g_tables_cache_files[0].fd >= 2000 && g_tables_cache_files[0].path[0] == '/',
        "the file stays open, out of the guest's sight, under its whole name");
  const vm::Range kept{kAt, kAt + kLen};
  vm::set_ro_cache_ranges(&kept, 1);
  check(bytes_right(~0ull) && reinterpret_cast<volatile uint8_t*>(other)[kPiece] == byte_at(kPiece), "the file is mapped");

  // A page of the process's own in piece 2, written before the ranges were set (as the loader's patches are):
  // nobody said it.
  const uint64_t own = 0x4000 + 2 * kPiece + 5 * 0x4000;  // from the mapping's start
  auto* const own_at = reinterpret_cast<uint8_t*>(kAt + own);
  mprotect(own_at, 0x4000, PROT_READ | PROT_WRITE);
  own_at[17] = 0xA5;
  mprotect(own_at, 0x4000, PROT_READ);
  // A change that is said, in piece 5, before anything is written there.
  vm::note_ro_cache_change(kFirst + 5 * kPiece + 0x8000, 0x4000);

  const int before_mappings = mappings_of(name + 2);
  const int64_t before = tables_kb();
  uint64_t pieces = 0;
  int e = tables_give_back(kAt, kAt + kLen, &pieces);
  const int64_t after = tables_kb();
  check(e == 0 && pieces == kPieces - 2, "six of eight pieces are mapped again");
  if (joins) check(mappings_of(name + 2) == before_mappings, "and are one mapping with what is around them, as before");
  else printf("   (this host leaves a piece that is mapped again apart from what is around it: not checked)\n");
  int mapped_pages, own_pages;
  bool gone = true, stayed = true;
  for (int p = 0; p < kPieces; ++p) {
    pages_of(p, &mapped_pages, &own_pages);
    if (p == 2 || p == 5) stayed = stayed && mapped_pages > 0;
    else gone = gone && mapped_pages == 0;
    if (p == 2) stayed = stayed && own_pages == 1;
  }
  check(gone, "none of their pages is mapped any more");
  check(stayed, "the piece with a page of the process's own and the one said to change are as they were");
  // The tables of the host's other mappings can come and go meanwhile: five of the six are asked for.
  check(before > 0 && before - after >= 5 * 4, "their page tables are free");
  printf("   (page tables %lld -> %lld KiB)\n", static_cast<long long>(before), static_cast<long long>(after));
  check(bytes_right(own) && own_at[17] == 0xA5 && own_at[16] == byte_at(own + 0x4000 + 16),
        "every byte reads as before, the written one too");
  auto* const first = reinterpret_cast<uint8_t*>(kFirst);
  bool written = mprotect(first, kPiece, PROT_READ | PROT_WRITE) == 0;
  if (written) first[5] = 0x5A;
  written = written && mprotect(first, kPiece, PROT_READ) == 0 && first[5] == 0x5A && first[6] == byte_at(0x8006);
  check(written, "a piece mapped again can be protected and written like the first mapping");

  // All was read again; 0 has a page of its own now, 2 has, 5 is said to change.
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 5, "touched again, the pieces go again, but for the one written since");
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 0, "a turn with nothing touched since the last does nothing");
  bytes_right(own);
  vm::note_ro_cache_change(kFirst + 6 * kPiece, 2 * kPiece);
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 3, "of pieces side by side those said to change stay and the others go");

  // The ranges set anew (an exec that maps the cache afresh): what was said before is forgotten.
  vm::set_ro_cache_ranges(&kept, 1);
  bytes_right(own);
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 6 && bytes_right(own) && first[5] == 0x5A && own_at[17] == 0xA5,
        "once the ranges are set anew, all without a page of the process's own");

  bytes_right(own);
  e = tables_give_back(other, other + 2 * kPiece, &pieces);
  pages_of(65, &mapped_pages, &own_pages);
  check(e == 0 && pieces == 0 && mapped_pages > 0, "a mapping outside the kept ranges is left alone");

  // A file the loader has not mapped: nothing to map it again from.
  const std::vector<TablesCacheFile> files = g_tables_cache_files;
  g_tables_cache_files.clear();
  bytes_right(own);
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 0, "a mapping of a file the loader has not kept is left alone");
  g_tables_cache_files = files;

  // The file's name is gone: no way to map it again, and nothing is tried.
  unlink(name);
  bytes_right(own);
  e = tables_give_back(kAt, kAt + kLen, &pieces);
  check(e == 0 && pieces == 0 && bytes_right(own), "a mapping whose file has no name any more is left alone");

  int fd2 = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  errno = 0;
  check(!vm::remap_ro_cache(kFirst + kPiece, kFirst + kPiece + 0x4000, PROT_READ, fd2, 0) && errno == 0 &&
            !vm::remap_ro_cache(kFirst + kPiece, kFirst + 2 * kPiece, PROT_READ | PROT_WRITE, fd2, 0) && errno == 0 &&
            !vm::remap_ro_cache(kFirst - kPiece, kFirst + kPiece, PROT_READ, fd2, 0) && errno == 0 &&
            !vm::remap_ro_cache(kFirst + 7 * kPiece, kFirst + 9 * kPiece, PROT_READ, fd2, 0) && errno == 0 && bytes_right(own),
        "part of a piece, a mapping to write and pieces outside the kept ranges are refused, with nothing done");
  close(fd2);
  return failures;
}

}  // namespace

int main() {
  rules();
  fflush(stdout);
  const pid_t child = fork();
  if (child == 0) {
    const int failed = mapped();
    fflush(stdout);
    _exit(failed ? 1 : 0);
  }
  int status = 0;
  waitpid(child, &status, 0);
  check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the mapping's checks in a process of their own");
  printf(failures ? "visiontablestest: %d FAILED\n" : "visiontablestest: passed\n", failures);
  return failures ? 1 : 0;
}
