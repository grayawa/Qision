// SPDX-License-Identifier: GPL-3.0-or-later
// Pision: unpacks the Payload/ of an IPA. Nothing of the archive decides where a file is written but its checked name: a name
// that leads outside refuses the whole archive, links are made last, so that nothing is ever written through one, and no
// file is written twice. Foundation and libarchive, so that tests/host/VisionInstallTest.m runs the same code on a Mac.
#pragma once
#import "install_check.h"
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/param.h>

// Public libarchive ABI (archive.h, archive_entry.h of libarchive.org); Apple's SDKs have the library but not its headers.
struct archive;
struct archive_entry;
extern struct archive* archive_read_new(void);
extern int archive_read_support_format_zip_seekable(struct archive*);
extern int archive_read_open_filename(struct archive*, const char*, size_t);
extern int archive_read_next_header(struct archive*, struct archive_entry**);
extern ssize_t archive_read_data(struct archive*, void*, size_t);
extern int archive_read_free(struct archive*);
extern const char* archive_error_string(struct archive*);
extern const char* archive_entry_pathname(struct archive_entry*);
extern const char* archive_entry_pathname_utf8(struct archive_entry*);
extern const char* archive_entry_symlink(struct archive_entry*);
extern const char* archive_entry_symlink_utf8(struct archive_entry*);
extern const char* archive_entry_hardlink(struct archive_entry*);
extern int64_t archive_entry_size(struct archive_entry*);
extern mode_t archive_entry_filetype(struct archive_entry*);

enum { kArchiveEof = 1, kMostFiles = 200000 };

// What has to stay free beside the app: visionOS writes, too, and LaunchServices makes its database again.
static const uint64_t kKeepFree = 300ull << 20;

static uint64_t roomAt(NSString* path) {
  struct statfs s;
  return statfs(path.fileSystemRepresentation, &s) ? 0 : (uint64_t)s.f_bavail * s.f_bsize;
}

// The parts of an entry's name, or nil where it leads outside. An empty list: "./" or the like.
static NSArray<NSString*>* entryParts(NSString* name) {
  if (!name || [name hasPrefix:@"/"]) return nil;
  NSMutableArray* r = [NSMutableArray array];
  for (NSString* p in [name componentsSeparatedByString:@"/"]) {
    if ([p isEqual:@".."]) return nil;
    if (p.length && ![p isEqual:@"."]) [r addObject:p];
  }
  return r;
}

// Goes through the archive once. With `into` nil it only looks at the names and adds up the sizes; else it writes Payload/ there.
static NSString* walkArchive(NSString* ipa, NSString* into, uint64_t* bytes, Note note) {
  struct archive* a = archive_read_new();
  struct archive_entry* e;
  NSFileManager* fm = NSFileManager.defaultManager;
  NSMutableArray<NSArray*>* links = [NSMutableArray array];
  NSString* why = nil;
  uint64_t left = *bytes, total = 0;
  int r, files = 0;
  char* buf = malloc(1 << 20);
  archive_read_support_format_zip_seekable(a);
  if (archive_read_open_filename(a, ipa.fileSystemRepresentation, 1 << 16)) {
    note(@(archive_error_string(a) ?: "?"));
    why = kNotAnArchive;
  }
  while (!why && (r = archive_read_next_header(a, &e)) != kArchiveEof) {
    @autoreleasepool {
      if (r) {
        note(@(archive_error_string(a) ?: "?"));
        why = kNotAnArchive;
        break;
      }
      const char* raw = archive_entry_pathname_utf8(e) ?: archive_entry_pathname(e);
      NSString* name = raw ? @(raw) : nil;
      NSArray<NSString*>* parts = entryParts(name);
      if (!name || !parts || archive_entry_hardlink(e)) {
        note(name ?: @"a name that is no text");
        why = name ? kLeadsOutside : kNotAnArchive;
        break;
      }
      // Beside Payload/ an IPA has the store's own things; ._NAME and __MACOSX are what macOS packs along.
      if (parts.count < 2 || ![parts[0] isEqual:@"Payload"] || [parts.lastObject hasPrefix:@"._"]) continue;
      if (++files > kMostFiles) {
        note(@"too many files");
        why = kNotAnArchive;
        break;
      }
      const mode_t type = archive_entry_filetype(e);
      const int64_t size = archive_entry_size(e);
      if (type == S_IFREG && size > 0) total += (uint64_t)size;
      if (type != S_IFREG && type != S_IFDIR && type != S_IFLNK) {
        note(name);
        why = kLeadsOutside;
        break;
      }
      if (!into) continue;
      NSString* path = [into stringByAppendingPathComponent:[NSString pathWithComponents:parts]];
      if (type == S_IFLNK) {
        const char* to = archive_entry_symlink_utf8(e) ?: archive_entry_symlink(e);
        if (!to) why = kNotAnArchive;
        else [links addObject:@[path, @(to) ?: @""]];
        continue;
      }
      NSString* dir = type == S_IFDIR ? path : path.stringByDeletingLastPathComponent;
      if (![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:@{NSFilePosixPermissions : @0755} error:nil]) {
        note(name);
        why = kNotAnArchive;
        break;
      }
      if (type == S_IFDIR) continue;
      int fd = open(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0755);
      if (fd < 0) {
        note([NSString stringWithFormat:@"%@: %s", name, strerror(errno)]);
        why = errno == ENOSPC ? kNoRoom : kNotAnArchive;
        break;
      }
      ssize_t n;
      while (!why && (n = archive_read_data(a, buf, 1 << 20)) != 0) {
        if (n < 0) {
          note([NSString stringWithFormat:@"%@: %s", name, archive_error_string(a) ?: "?"]);
          why = kNotAnArchive;
        } else if ((uint64_t)n > left) {  // more than the names said
          why = kNoRoom;
        } else {
          for (ssize_t at = 0, w; at < n; at += w)
            if ((w = write(fd, buf + at, (size_t)(n - at))) <= 0) {
              note([NSString stringWithFormat:@"%@: %s", name, strerror(errno)]);
              why = kNoRoom;
              break;
            }
          left -= (uint64_t)n;
        }
      }
      if (close(fd) && !why) why = kNoRoom;
    }
  }
  // All their directories first: a link that stands where another one needs a directory then cannot be made.
  for (NSArray* l in links)
    if (!why && ![fm createDirectoryAtPath:[l[0] stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:nil])
      why = kNotAnArchive;
  for (NSArray* l in links) {
    if (why) break;
    if (symlink([l[1] fileSystemRepresentation], [l[0] fileSystemRepresentation])) {
      note(l[0]);
      why = kNotAnArchive;
    }
  }
  free(buf);
  archive_read_free(a);
  if (!into) *bytes = total;
  return why;
}

// Payload/ of `ipa` into `dir` (which has none), whole or not at all. `room`: what may be used on the disk.
static NSString* unpackIPA(NSString* ipa, NSString* dir, uint64_t room, Note note) {
  uint64_t need = 0;
  NSString* why = walkArchive(ipa, nil, &need, note);
  if (why) return why;
  if (need + kKeepFree > room) {
    note([NSString stringWithFormat:@"needs %llu MB, %llu MB are free", need >> 20, room >> 20]);
    return kNoRoom;
  }
  NSString* part = [dir stringByAppendingPathComponent:@"unpacking"];
  NSFileManager* fm = NSFileManager.defaultManager;
  [fm removeItemAtPath:part error:nil];
  if (mkdir(part.fileSystemRepresentation, 0755)) return kNoRoom;
  why = walkArchive(ipa, part, &need, note);
  if (!why && !moveAside([part stringByAppendingPathComponent:@"Payload"], [dir stringByAppendingPathComponent:@"Payload"])) why = kNotOneApp;
  [fm removeItemAtPath:part error:nil];
  return why;
}
