// SPDX-License-Identifier: GPL-3.0-or-later
// Pision: what an app from outside has to be before visionOS gets it. Foundation only, so that tests/host/VisionInstallTest.m
// runs the same code on a Mac. Every reason is one sentence the wearer reads; what it was about in detail goes to the log.
// Where upstream's daemon has a sentence for the same thing it is used word for word: the Android app translates those.
// The Mach-O and signature layouts are those of the SDK's mach-o/loader.h and mach-o/fat.h, and of adhoc_sign.h's constants.
#pragma once
#import <Foundation/Foundation.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../installer/adhoc_sign.h"
#include "../../installer/install_transaction.h"

static NSString* const kNotOneApp = @"The IPA file does not have one app in it.";
static NSString* const kBadInfo = @"Its Info.plist cannot be read (it is not a property list).";
static NSString* const kNoNames = @"Its Info.plist has no bundle identifier or executable.";
static NSString* const kApples = @"It has the name of one of Apple's own apps, and would damage that app's data.";
static NSString* const kNoProgram = @"Its executable is missing.";
static NSString* const kNoArm64 = @"It has no 64-bit ARM code.";
static NSString* const kEncrypted = @"It is encrypted by the App Store. Only decrypted IPA files can be installed.";
static NSString* const kOtherSystem = @"It is made for another system, not for visionOS, iPhone or iPad.";
static NSString* const kTooNew = @"It needs a newer system than this one.";
static NSString* const kLeadsOutside = @"It has files or links that lead outside the app.";
static NSString* const kForeignPart = @"It has an extension that does not belong to it.";
static NSString* const kForeignGroup = @"It wants to share data with Apple's own apps.";
static NSString* const kNoRoom = @"There is not enough free space.";
static NSString* const kNotAnArchive = @"The IPA file is damaged or is not an IPA file.";

struct Code {
  BOOL arm64, encrypted, foreign;    // foreign: an arm64 slice for neither visionOS nor iOS
  uint32_t type, platform, minos;    // of the last arm64 slice
  uint64_t signature;                // where its signature lies in the file, or 0
};

// The arm64 slices of a Mach-O. NO where it is none, or is cut short.
static BOOL readCode(NSData* d, struct Code* out) {
  *out = (struct Code){0};
  const uint8_t* b = d.bytes;
  const uint64_t len = d.length;
  if (len < sizeof(struct mach_header_64)) return NO;
  uint64_t at[32];
  uint32_t n = 0;
  const uint32_t magic = *(const uint32_t*)b;
  if (magic == FAT_CIGAM || magic == FAT_CIGAM_64) {
    const BOOL wide = magic == FAT_CIGAM_64;
    const uint64_t step = wide ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch);
    const uint32_t c = OSSwapBigToHostInt32(((const struct fat_header*)b)->nfat_arch);
    if (c > 32 || sizeof(struct fat_header) + c * step > len) return NO;
    for (uint32_t i = 0; i < c; ++i) {
      const uint8_t* a = b + sizeof(struct fat_header) + i * step;
      if ((cpu_type_t)OSReadBigInt32(a, 0) != CPU_TYPE_ARM64) continue;
      at[n++] = wide ? OSReadBigInt64(a, 8) : OSReadBigInt32(a, 8);
    }
  } else if (magic == MH_MAGIC_64) {
    if (((const struct mach_header_64*)b)->cputype == CPU_TYPE_ARM64) at[n++] = 0;
  } else {
    return NO;
  }
  for (uint32_t i = 0; i < n; ++i) {
    if (at[i] > len - sizeof(struct mach_header_64)) return NO;
    struct mach_header_64 h;
    memcpy(&h, b + at[i], sizeof h);
    uint64_t p = at[i] + sizeof h;
    const uint64_t end = p + h.sizeofcmds;
    if (h.magic != MH_MAGIC_64 || end > len) return NO;
    out->arm64 = YES;
    out->type = h.filetype;
    out->platform = out->minos = 0;
    out->signature = 0;
    for (uint32_t k = 0; k < h.ncmds; ++k) {
      struct load_command lc;
      if (p + sizeof lc > end) return NO;
      memcpy(&lc, b + p, sizeof lc);
      if (lc.cmdsize < sizeof lc || p + lc.cmdsize > end) return NO;
      const uint32_t* w = (const uint32_t*)(b + p);  // the words of the command
#define WORD(I) (((I) + 1) * 4 <= lc.cmdsize ? w[I] : 0)
      if ((lc.cmd == LC_ENCRYPTION_INFO_64 || lc.cmd == LC_ENCRYPTION_INFO) && WORD(4)) out->encrypted = YES;
      if (lc.cmd == LC_BUILD_VERSION) out->platform = WORD(2), out->minos = WORD(3);
      if (lc.cmd == LC_VERSION_MIN_IPHONEOS) out->platform = PLATFORM_IOS, out->minos = WORD(2);
      if (lc.cmd == LC_CODE_SIGNATURE) out->signature = at[i] + WORD(2);
#undef WORD
      p += lc.cmdsize;
    }
    if (out->platform != PLATFORM_VISIONOS && out->platform != PLATFORM_IOS) out->foreign = YES;
  }
  return YES;
}

static NSData* mapped(NSString* path) {
  return regularMarker(path) ? [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil] : nil;
}

// What a program's signature claims (its XML entitlements).
static NSDictionary* claims(NSData* d) {
  struct Code c;
  if (!readCode(d, &c) || !c.signature) return nil;
  const uint8_t* b = d.bytes;
  const uint64_t len = d.length, s = c.signature;
  if (s + 12 > len || adhoc_be32(b + s) != ADHOC_CSMAGIC_EMBEDDED_SIGNATURE) return nil;
  for (uint32_t i = 0, n = adhoc_be32(b + s + 8); i < n && i < 64 && s + 20 + i * 8 <= len; ++i) {
    const uint64_t q = s + adhoc_be32(b + s + 16 + i * 8);
    if (adhoc_be32(b + s + 12 + i * 8) != ADHOC_CSSLOT_ENTITLEMENTS || q + 8 > len) continue;
    const uint32_t l = adhoc_be32(b + q + 4);
    if (l < 8 || q + l > len) return nil;
    id e = [NSPropertyListSerialization propertyListWithData:[d subdataWithRange:NSMakeRange(q + 8, l - 8)] options:0 format:NULL error:nil];
    return [e isKindOfClass:NSDictionary.class] ? e : nil;
  }
  return nil;
}

static NSString* infoString(NSDictionary* info, NSString* key) {
  id v = info[key];
  return [v isKindOfClass:NSString.class] && [v length] ? v : nil;
}

static NSDictionary* infoOf(NSString* bundle) { return installDictionary([bundle stringByAppendingPathComponent:@"Info.plist"]); }

// A bundle identifier becomes part of paths: letters, digits, '-', '_' and '.', as Apple's rule for it has it ('_' is seen, too).
static BOOL soundIdent(NSString* s) {
  static NSCharacterSet* other;
  if (!other) other = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_."].invertedSet;
  return s.length && s.length <= 255 && [s rangeOfCharacterFromSet:other].location == NSNotFound && ![s hasPrefix:@"."] && ![s hasSuffix:@"."] &&
         ![s containsString:@".."];
}

// ikernel believes what the firmware's apps claim, and containermanagerd has one container for an identifier: an app from outside
// must never have one of theirs. The same goes for the groups in which apps share data, and Apple has some that do not look like
// it ("group.pls"). `firmware`: the identifiers of the firmware's removable apps and the groups its apps are in, in small letters.
static BOOL applesName(NSString* s, NSSet<NSString*>* firmware) {
  s = s.lowercaseString;
  NSString* bare = [s hasPrefix:@"group."] ? [s substringFromIndex:6] : s;
  return [bare isEqual:@"com.apple"] || [bare hasPrefix:@"com.apple."] || [firmware containsObject:s];
}
static BOOL ownGroup(NSString* g, NSSet<NSString*>* firmware) { return [g hasPrefix:@"group."] && soundIdent(g) && !applesName(g, firmware); }

static NSArray<NSString*>* readableGroups(NSString* bundle) {
  NSString* exe = infoString(infoOf(bundle), @"CFBundleExecutable");
  NSData* program = exe ? mapped([bundle stringByAppendingPathComponent:exe]) : nil;
  if (!program) return nil;
  id all = claims(program)[@"com.apple.security.application-groups"];
  NSMutableArray* r = [NSMutableArray array];
  if ([all isKindOfClass:NSArray.class])
    for (id g in all)
      if ([g isKindOfClass:NSString.class] && ![r containsObject:g]) [r addObject:g];
  return r;
}

static NSArray<NSString*>* groupsOf(NSString* bundle) { return readableGroups(bundle) ?: @[]; }

// Where the link `rel` (in `app`, reached through real directories only) leads stays inside: not absolute, up only at the
// beginning and no further than to the app itself. What follows goes down, through links for which the same was found.
static BOOL linkStaysInside(NSString* app, NSString* rel) {
  char to[PATH_MAX];
  ssize_t n = readlink([app stringByAppendingPathComponent:rel].fileSystemRepresentation, to, sizeof to - 1);
  if (n <= 0 || to[0] == '/') return NO;
  to[n] = 0;
  NSInteger up = (NSInteger)rel.pathComponents.count - 1;
  BOOL down = NO;
  char* rest = to;
  for (char* part; (part = strsep(&rest, "/"));) {
    if (!*part || !strcmp(part, ".")) continue;
    if (strcmp(part, "..")) down = YES;
    else if (down || --up < 0) return NO;
  }
  return YES;
}

static uint32_t packedVersion(NSString* s) {
  NSArray<NSString*>* p = [s componentsSeparatedByString:@"."];
  uint32_t v[3] = {0};
  for (NSUInteger i = 0; i < 3 && i < p.count; ++i) v[i] = (uint32_t)MAX(0, MIN(p[i].integerValue, i ? 255 : 65535));
  return v[0] << 16 | v[1] << 8 | v[2];
}

typedef void (^Note)(NSString*);

// Why the bundle at `app` cannot be installed, or nil. `system`: this system's version, packed as in a Mach-O.
static NSString* appProblem(NSString* app, uint32_t system, NSSet<NSString*>* firmware, Note note) {
  NSFileManager* fm = NSFileManager.defaultManager;
  if (!appName(app.lastPathComponent) || !realDirectory(app)) return kNotOneApp;
  NSDictionary* info = infoOf(app);
  if (!info) return kBadInfo;
  NSString *ident = infoString(info, @"CFBundleIdentifier"), *exe = infoString(info, @"CFBundleExecutable");
  if (!soundIdent(ident) || !exe || ![exe isEqual:exe.lastPathComponent] || [exe isEqual:@".."] || [exe isEqual:@"."]) return kNoNames;
  if (applesName(ident, firmware)) return note(ident), kApples;
  NSString* program = [app stringByAppendingPathComponent:exe];
  NSData* d = mapped(program);
  if (!d.length) return kNoProgram;
  struct Code c;
  if (!readCode(d, &c) || !c.arm64 || c.type != MH_EXECUTE) return kNoArm64;
  if (c.encrypted) return note(exe), kEncrypted;
  if (c.foreign) return note([NSString stringWithFormat:@"platform %u", c.platform]), kOtherSystem;
  NSString* least = infoString(info, @"MinimumOSVersion");
  // iOS and visionOS have had the same numbers since 26, and this system stands in for the iOS of its own.
  if (c.minos > system || (least && packedVersion(least) > system))
    return note([NSString stringWithFormat:@"needs %u.%u, %@", c.minos >> 16, c.minos >> 8 & 255, least]), kTooNew;
  NSArray* groups = groupsOf(app);
  for (NSString* g in groups)
    if (!ownGroup(g, firmware)) return note(g), kForeignGroup;
  NSDirectoryEnumerator* all = [fm enumeratorAtPath:app];
  for (NSString* rel in all) {
    @autoreleasepool {
      NSString* path = [app stringByAppendingPathComponent:rel];
      struct stat st;
      if (lstat(path.fileSystemRepresentation, &st)) return note(rel), kBadInfo;
      if (S_ISLNK(st.st_mode)) {
        if (!linkStaysInside(app, rel)) return note(rel), kLeadsOutside;
      } else if (S_ISDIR(st.st_mode)) {
        if (![rel.pathExtension isEqual:@"appex"] && ![rel.pathExtension isEqual:@"app"]) continue;
        NSString* sub = infoString(infoOf(path), @"CFBundleIdentifier");
        if (applesName(sub ?: @"", firmware)) return note(sub), kApples;
        if (!soundIdent(sub) || ![sub hasPrefix:[ident stringByAppendingString:@"."]]) return note(rel), kForeignPart;
        for (NSString* g in groupsOf(path))
          if (![groups containsObject:g]) return note(g), kForeignGroup;
      } else if (S_ISREG(st.st_mode)) {
        struct Code part;
        if (st.st_size >= 32 && readCode(mapped(path), &part) && part.encrypted) return note(rel), kEncrypted;
      } else {
        return note(rel), kLeadsOutside;
      }
    }
  }
  return nil;
}

// The one app in Payload/, or nil. macOS's ._NAME files beside it are none.
static NSString* onlyApp(NSString* payload) {
  NSString* one = nil;
  if (!realDirectory(payload)) return nil;
  for (NSString* n in [NSFileManager.defaultManager contentsOfDirectoryAtPath:payload error:nil]) {
    if (![n.pathExtension isEqual:@"app"] || [n hasPrefix:@"._"]) continue;
    if (one || !appName(n) || !realDirectory([payload stringByAppendingPathComponent:n])) return nil;
    one = [payload stringByAppendingPathComponent:n];
  }
  return one;
}

// Compare only plain dotted numbers. Check every component before deciding, even after a difference.
static BOOL versionParts(NSString* s, unsigned long long parts[3]) {
  NSArray* fields = [s componentsSeparatedByString:@"."];
  if (!fields.count || fields.count > 3) return NO;
  NSUInteger i = 0;
  for (NSString* field in fields) {
    if (!field.length || field.length > 18 || [field rangeOfCharacterFromSet:
        [NSCharacterSet characterSetWithCharactersInString:@"0123456789"].invertedSet].location != NSNotFound) return NO;
    parts[i++] = field.longLongValue;
  }
  return YES;
}

static BOOL olderVersion(NSDictionary* candidate, NSString* dir) {
  NSString* installed = dir ? onlyApp(dir) : nil;
  if (!installed) return NO;
  NSDictionary* current = infoOf(installed);
  for (NSString* key in @[ @"CFBundleShortVersionString", @"CFBundleVersion" ]) {
    unsigned long long before[3] = {}, after[3] = {};
    if (!versionParts(infoString(current, key), before) || !versionParts(infoString(candidate, key), after)) return NO;
    for (int i = 0; i < 3; ++i)
      if (after[i] != before[i]) return after[i] < before[i];
  }
  return NO;
}
