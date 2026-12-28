// SPDX-License-Identifier: GPL-3.0-or-later
// What visionOS's installer refuses and what it takes, with apps and archives made here (scripts/build-vision-installer.sh test).
#import <Foundation/Foundation.h>
#define INSTALLER_HOST_TEST
#define main installerMain
static Class testClass(NSString*);
#define NSClassFromString testClass
#import "../../guest/vision/installer/pision-installd.m"
#undef NSClassFromString
#undef main

static int bad, checked;
static NSFileManager* fm;
static NSString* root;
static NSString* noted;

static void expect(NSString* what, NSString* got, NSString* want) {
  ++checked;
  if (got == want || [got isEqual:want]) return;
  ++bad;
  printf("NOT OK %s: \"%s\" (%s), expected \"%s\"\n", what.UTF8String, got.UTF8String ?: "taken", noted.UTF8String ?: "-", want.UTF8String ?: "taken");
}

// ---- a program

struct Made { uint32_t platform, minos, cryptid, type; BOOL fat, wide, x86, old, endless; };

static NSData* program(struct Made m) {
  NSMutableData* d = [NSMutableData dataWithLength:4096];
  struct mach_header_64* h = d.mutableBytes;
  *h = (struct mach_header_64){MH_MAGIC_64, m.x86 ? CPU_TYPE_X86_64 : CPU_TYPE_ARM64, 0, m.type ?: MH_EXECUTE, 2, 0, 0, 0};
  uint8_t* p = (uint8_t*)(h + 1);
  struct encryption_info_command_64 e = {LC_ENCRYPTION_INFO_64, sizeof e, 0x1000, 0x1000, m.cryptid, 0};
  memcpy(p, &e, sizeof e);
  p += sizeof e;
  h->sizeofcmds = sizeof e;
  if (m.old) {
    struct version_min_command v = {LC_VERSION_MIN_IPHONEOS, sizeof v, m.minos, 0};
    memcpy(p, &v, sizeof v);
    h->sizeofcmds += sizeof v;
  } else {
    struct build_version_command v = {LC_BUILD_VERSION, sizeof v, m.platform, m.minos, 0, 0};
    memcpy(p, &v, sizeof v);
    h->sizeofcmds += sizeof v;
  }
  // What the signer needs to find: the text, and the last segment at the file's end.
  h->ncmds = 4;
  struct segment_command_64 text = {LC_SEGMENT_64, sizeof text, "__TEXT", 0, 2048, 0, 2048, 5, 5, 0, 0};
  struct segment_command_64 last = {LC_SEGMENT_64, sizeof last, "__LINKEDIT", 1 << 20, 2048, 2048, 2048, 1, 1, 0, 0};
  memcpy((uint8_t*)(h + 1) + h->sizeofcmds, &text, sizeof text);
  memcpy((uint8_t*)(h + 1) + h->sizeofcmds + sizeof text, &last, sizeof last);
  h->sizeofcmds += sizeof text + sizeof last;
  if (m.endless) h->sizeofcmds = 1 << 20;
  if (!m.fat && !m.wide) return d;
  NSMutableData* f = [NSMutableData dataWithLength:4096];
  struct fat_header fh = {OSSwapHostToBigInt32(m.wide ? FAT_MAGIC_64 : FAT_MAGIC), OSSwapHostToBigInt32(1)};
  memcpy(f.mutableBytes, &fh, sizeof fh);
  if (m.wide) {
    struct fat_arch_64 a = {(int)OSSwapHostToBigInt32(CPU_TYPE_ARM64), 0, OSSwapHostToBigInt64(4096), OSSwapHostToBigInt64(4096), OSSwapHostToBigInt32(12), 0};
    memcpy((uint8_t*)f.mutableBytes + sizeof fh, &a, sizeof a);
  } else {
    struct fat_arch a = {(int)OSSwapHostToBigInt32(CPU_TYPE_ARM64), 0, OSSwapHostToBigInt32(4096), OSSwapHostToBigInt32(4096), OSSwapHostToBigInt32(12)};
    memcpy((uint8_t*)f.mutableBytes + sizeof fh, &a, sizeof a);
  }
  [f appendData:d];
  return f;
}
static const struct Made kGood = {.platform = PLATFORM_VISIONOS, .minos = 27 << 16};

static void put(NSString* path, NSData* d) {
  [fm createDirectoryAtPath:path.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
  [d writeToFile:path atomically:NO];
}
static void info(NSString* bundle, NSDictionary* more) {
  NSMutableDictionary* i = [@{@"CFBundleIdentifier" : @"org.example.app", @"CFBundleExecutable" : @"App", @"CFBundleVersion" : @"1"} mutableCopy];
  [i addEntriesFromDictionary:more];
  for (NSString* k in more) if (more[k] == NSNull.null) [i removeObjectForKey:k];
  put(at(bundle, @"Info.plist"), [NSPropertyListSerialization dataWithPropertyList:i format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil]);
}
// A program signed (by our own signer) with application groups.
static void withGroup(NSString* path, NSString* ident, NSString* group) {
  struct AdhocSignInfo s = {ident.UTF8String, "TEAM", NULL, 0, NULL, 0, true};
  uint8_t *xml, *der;
  if (!adhoc_app_entitlements_with_group("TEAM", ident.UTF8String, group.UTF8String, &xml, &s.ents_xml_len, &der, &s.ents_der_len)) abort();
  s.ents_xml = xml, s.ents_der = der;
  if (adhoc_sign_file_info(path.fileSystemRepresentation, &s) != ADHOC_SIGN_SIGNED) printf("cannot sign the test's program\n"), exit(1);
  free(xml), free(der);
}

static NSString* fresh(void) {
  static int n;
  NSString* d = at(root, [NSString stringWithFormat:@"%d", ++n]);
  [fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
  return d;
}
static NSString* newApp(void) {
  NSString* app = at(fresh(), @"Payload/App.app");
  info(app, @{});
  put(at(app, @"App"), program(kGood));
  return app;
}
static NSString* verdict(NSString* app) {
  noted = nil;
  return appProblem(app, 27 << 16 | 3 << 8, [NSSet setWithArray:@[ @"org.firmware.app", @"group.pls" ]], ^(NSString* s) { noted = s; });
}
static void app(NSString* what, NSString* want, void (^change)(NSString* app)) {
  NSString* a = newApp();
  change(a);
  expect(what, verdict(a), want);
}
static void prog(NSString* what, NSString* want, struct Made m) {
  app(what, want, ^(NSString* a) { put(at(a, @"App"), program(m)); });
}
static void plugin(NSString* a, NSString* ident) {
  NSString* x = at(a, @"PlugIns/X.appex");
  info(x, @{@"CFBundleIdentifier" : ident});
  put(at(x, @"App"), program(kGood));
}

// Exercise the real queue with local directories and no system services.
@interface TestContainer : NSObject
@property(nonatomic, strong) NSURL* url;
@end
static int nativeCalls;
@implementation TestContainer
+ (instancetype)containerWithIdentifier:(NSString*)ident createIfNecessary:(BOOL)create existed:(BOOL*)had error:(NSError**)error {
  (void)create; (void)error;
  NSString* dir = at(kAppContainers, ident);
  if (!realDirectory(dir)) return nil;
  *had = YES;
  TestContainer* c = [TestContainer new];
  c.url = [NSURL fileURLWithPath:dir];
  return c;
}
- (void)destroyContainerWithCompletion:(void (^)(NSError*))done {
  [fm removeItemAtURL:self.url error:nil];
  done(nil);
}
+ (instancetype)defaultWorkspace { return [TestContainer new]; }
- (BOOL)applicationIsInstalled:(NSString*)ident { return realDirectory(at(kAppContainers, ident)); }
+ (void)uninstallAppWithBundleID:(NSString*)ident requestUserConfirmation:(BOOL)ask completion:(void (^)(NSInteger, NSError*))done {
  (void)ident; (void)ask;
  ++nativeCalls;
  done(0, nil);
}
@end
static Class testClass(NSString* name) {
  if ([name hasPrefix:@"MCM"] || [name isEqual:@"LSApplicationWorkspace"] || [name isEqual:@"IXAppInstallCoordinator"]) return TestContainer.class;
  return nil;
}

static void removals(void) {
  NSString *a = @"org.example.a", *b = @"org.example.b", *g = @"group.example";
  kSystemApps = fresh();
  kInbox = fresh();
  kTransactions = fresh();
  kAppContainers = fresh();
  kSettings = fresh();
  gFirmware = @{@"system" : @"system"};
  put(at(kAppContainers, @"system/file"), NSData.data);
  NSString* prefs = at(kSettings, [g stringByAppendingString:@".plist"]);
  NSString* data = at(at(kAppContainers, g), @"file");
  put(data, NSData.data);
  put(prefs, NSData.data);
  void (^add)(NSString*) = ^(NSString* ident) {
    NSString* app = at(at(kAppContainers, ident), @"App.app");
    info(app, @{@"CFBundleIdentifier" : ident});
    put(at(app, @"App"), program(kGood));
    withGroup(at(app, @"App"), ident, g);
  };
  void (^removeJob)(NSString*) = ^(NSString* job) {
    put(at(at(kInbox, job), @"Remove"), [b dataUsingEncoding:NSUTF8StringEncoding]);
    scan();
  };
  add(a);
  add(b);
  NSString* txn = at(kTransactions, @"z");
  put(at(txn, @"input/Payload/file"), NSData.data);
  [@{@"id": a} writeToFile:at(txn, @".install.plist") atomically:YES];
  NSString* original = at(at(kAppContainers, a), @"App.app");
  if (!moveAside(original, at(txn, @".previous"))) abort();
  // A stale record on replay, and no way to write the install result.
  put(at(kInbox, @".results/z/file"), NSData.data);
  NSDictionary* saved = whatItHas(b, at(at(kAppContainers, b), @"App.app"));
  expect(@"only visible owner", [saved[@"groups"] firstObject], g);
  removeJob(@"one");
  NSString* job = at(kTransactions, @"one");
  expect(@"deferred before uninstall", nativeCalls || !realDirectory(job) || !absent(at(job, @".tries")) ? @"started" : nil, nil);
  [saved writeToFile:at(job, @".remove.plist") atomically:YES];
  if (!moveAside(at(txn, @".previous"), original)) abort();
  [fm removeItemAtPath:txn error:nil];
  scan();
  expect(@"recheck on replay", regularMarker(data) && regularMarker(prefs) && absent(at(kAppContainers, b)) ? nil : @"lost", nil);
  add(b);
  [fm removeItemAtPath:at(kAppContainers, a) error:nil];
  put(at(kAppContainers, @"unreadable"), NSData.data);
  removeJob(@"two");
  expect(@"incomplete enumeration", regularMarker(data) && regularMarker(prefs) ? nil : @"lost", nil);
  [fm removeItemAtPath:at(kAppContainers, @"unreadable") error:nil];
  add(b);
  put(at(txn, @".previous/file"), NSData.data);
  put(at(txn, @"input/file"), NSData.data);
  int calls = nativeCalls;
  removeJob(@"three");
  scan();
  NSString* result = [NSString stringWithContentsOfFile:at(kInbox, @".results/three") encoding:NSUTF8StringEncoding error:nil];
  expect(@"asks before proceeding", [result hasPrefix:@"failed\n"] && [result containsString:@"Remove"] && realDirectory(at(kAppContainers, b)) ? nil : (result ?: @"missing"), nil);
  removeJob(@"three-retry");
  expect(@"explicit retry keeps groups", calls == nativeCalls && absent(at(kAppContainers, b)) && regularMarker(data) && regularMarker(prefs) &&
      realDirectory(at(txn, @".previous")) ? nil : @"unsafe", nil);
  [fm removeItemAtPath:txn error:nil];
  add(b);
  removeJob(@"unshared");
  expect(@"last owner", nativeCalls == calls + 1 && absent(data) && absent(prefs) ? nil : @"left over", nil);
}

static void versions(void) {
  NSString* dir = fresh();
  NSString* old = at(dir, @"Old.app");
  NSString *release = @"CFBundleShortVersionString", *build = @"CFBundleVersion";
  info(old, @{release : @"1.10", build : @"2.10"});
  void (^check)(NSString*, NSString*, BOOL) = ^(NSString* v, NSString* b, BOOL reject) {
    NSDictionary* next = @{release : v, build : b};
    expect([NSString stringWithFormat:@"update to %@ (%@)", v, b], olderVersion(next, dir) ? @"older" : nil, reject ? @"older" : nil);
  };
  check(@"1.9", @"99", YES);
  check(@"1.10.0", @"2.9", YES);
  check(@"1.10", @"2.10", NO);
  check(@"1.010", @"2.010.0", NO);
  check(@"2", @"1", NO);
  check(@"1.10", @"2.1b", NO);
  check(@"1.9b", @"1", NO);
  check(@"1..9", @"1", NO);
  check(@"", @"1", NO);
  check(@"1.10", @"", NO);
  // The previous job replaced this bundle between checks.
  info(old, @{release : @"2", build : @"3"});
  check(@"2", @"1", YES);
  info(old, @{});
  check(@"1", @"1", NO);
}

static void apps(void) {
  app(@"a sound app", nil, ^(NSString* a) { (void)a; });
  prog(@"fat", nil, (struct Made){.platform = 11, .minos = 27 << 16, .fat = YES});
  prog(@"fat, 64-bit", nil, (struct Made){.platform = 11, .minos = 27 << 16, .wide = YES});
  prog(@"an iPhone app", nil, (struct Made){.platform = PLATFORM_IOS, .minos = 15 << 16});
  prog(@"an old iPhone app", nil, (struct Made){.old = YES, .minos = 12 << 16});
  prog(@"this very system", nil, (struct Made){.platform = 11, .minos = 27 << 16 | 3 << 8});
  prog(@"a newer system", kTooNew, (struct Made){.platform = 11, .minos = 27 << 16 | 4 << 8});
  prog(@"tvOS", kOtherSystem, (struct Made){.platform = PLATFORM_TVOS, .minos = 17 << 16});
  prog(@"the simulator's", kOtherSystem, (struct Made){.platform = PLATFORM_VISIONOSSIMULATOR, .minos = 27 << 16});
  prog(@"no platform", kOtherSystem, (struct Made){.minos = 27 << 16});
  prog(@"Intel", kNoArm64, (struct Made){.platform = 11, .x86 = YES});
  prog(@"a library as the program", kNoArm64, (struct Made){.platform = 11, .type = MH_DYLIB});
  prog(@"commands past the end", kNoArm64, (struct Made){.platform = 11, .endless = YES});
  prog(@"encrypted", kEncrypted, (struct Made){.platform = 11, .minos = 27 << 16, .cryptid = 1});
  prog(@"encrypted, fat", kEncrypted, (struct Made){.platform = 11, .minos = 27 << 16, .cryptid = 1, .fat = YES});
  app(@"a program that is text", kNoArm64, ^(NSString* a) { put(at(a, @"App"), [@"#!/bin/sh\nexit 0\n# as long as a header is\n" dataUsingEncoding:4]); });
  app(@"an empty program", kNoProgram, ^(NSString* a) { put(at(a, @"App"), NSData.data); });
  app(@"no program", kNoProgram, ^(NSString* a) { [fm removeItemAtPath:at(a, @"App") error:nil]; });
  app(@"a link as the program", kNoProgram, ^(NSString* a) {
    [fm moveItemAtPath:at(a, @"App") toPath:at(a, @"Real") error:nil];
    symlink("Real", at(a, @"App").fileSystemRepresentation);
  });
  app(@"encrypted framework", kEncrypted, ^(NSString* a) {
    put(at(a, @"Frameworks/F.framework/F"), program((struct Made){.platform = 11, .type = MH_DYLIB, .cryptid = 1}));
  });
  app(@"a sound framework", nil, ^(NSString* a) { put(at(a, @"Frameworks/F.framework/F"), program((struct Made){.platform = 11, .type = MH_DYLIB})); });
  app(@"needs a newer system by its Info.plist", kTooNew, ^(NSString* a) { info(a, @{@"MinimumOSVersion" : @"28.0"}); });
  app(@"a minimum that is no text", nil, ^(NSString* a) { info(a, @{@"MinimumOSVersion" : @28}); });

  app(@"no Info.plist", kBadInfo, ^(NSString* a) { [fm removeItemAtPath:at(a, @"Info.plist") error:nil]; });
  app(@"a broken Info.plist", kBadInfo, ^(NSString* a) { put(at(a, @"Info.plist"), [@"<plist><dict><key>" dataUsingEncoding:4]); });
  app(@"an Info.plist that is a list", kBadInfo, ^(NSString* a) {
    put(at(a, @"Info.plist"), [NSPropertyListSerialization dataWithPropertyList:@[ @"x" ] format:NSPropertyListXMLFormat_v1_0 options:0 error:nil]);
  });
  app(@"no identifier", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : NSNull.null}); });
  app(@"an identifier that is a number", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : @5}); });
  app(@"an identifier that is a path", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : @"../../mobile"}); });
  app(@"an identifier of dots", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : @"a..b"}); });
  app(@"a program elsewhere", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleExecutable" : @"../App"}); });
  app(@"a program called ..", kNoNames, ^(NSString* a) { info(a, @{@"CFBundleExecutable" : @".."}); });

  for (NSString* i in @[ @"com.apple.mobilemail", @"COM.Apple.Fake", @"com.apple", @"org.firmware.app", @"Org.Firmware.App" ])
    app([@"identifier " stringByAppendingString:i], kApples, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : i}); });
  app(@"com.applesauce is nobody's", nil, ^(NSString* a) { info(a, @{@"CFBundleIdentifier" : @"com.applesauce.x"}); });

  app(@"an extension", nil, ^(NSString* a) { plugin(a, @"org.example.app.x"); });
  app(@"Apple's extension", kApples, ^(NSString* a) { plugin(a, @"com.apple.mobilemail.x"); });
  app(@"somebody else's extension", kForeignPart, ^(NSString* a) { plugin(a, @"org.other.x"); });
  app(@"one that only begins alike", kForeignPart, ^(NSString* a) { plugin(a, @"org.example.application"); });
  app(@"an extension without Info.plist", kForeignPart, ^(NSString* a) {
    plugin(a, @"org.example.app.x");
    [fm removeItemAtPath:at(a, @"PlugIns/X.appex/Info.plist") error:nil];
  });
  app(@"an encrypted extension", kEncrypted, ^(NSString* a) {
    plugin(a, @"org.example.app.x");
    put(at(a, @"PlugIns/X.appex/App"), program((struct Made){.platform = 11, .cryptid = 1}));
  });

  app(@"a group", nil, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", @"group.org.example"); });
  app(@"Apple's group", kForeignGroup, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", @"group.com.apple.notes"); });
  for (NSString* g in @[ @"group.com.apple", @"group.COM.apple.x", @"group.pls", @"group.PLS" ])
    app([@"Apple's group " stringByAppendingString:g], kForeignGroup, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", g); });
  app(@"a group that only begins alike", nil, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", @"group.com.applesauce"); });
  app(@"a group that is a path", kForeignGroup, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", @"group.a/../b"); });
  app(@"a group by another name", kForeignGroup, ^(NSString* a) { withGroup(at(a, @"App"), @"org.example.app", @"systemgroup.x"); });
  app(@"the extension's group is not the app's", kForeignGroup, ^(NSString* a) {
    plugin(a, @"org.example.app.x");
    withGroup(at(a, @"PlugIns/X.appex/App"), @"org.example.app.x", @"group.org.example");
  });
  app(@"both have the group", nil, ^(NSString* a) {
    plugin(a, @"org.example.app.x");
    withGroup(at(a, @"App"), @"org.example.app", @"group.org.example");
    withGroup(at(a, @"PlugIns/X.appex/App"), @"org.example.app.x", @"group.org.example");
  });

  NSDictionary* links = @{@"/etc/passwd" : kLeadsOutside, @"../x" : kLeadsOutside, @"A/../../../x" : kLeadsOutside, @"App" : @"", @"./App" : @"", @"." : @""};
  for (NSString* to in links)
    app([@"a link to " stringByAppendingString:to], [links[to] length] ? links[to] : nil, ^(NSString* a) { symlink(to.UTF8String, at(a, @"L").UTF8String); });
  app(@"a framework's links", nil, ^(NSString* a) {
    [fm createDirectoryAtPath:at(a, @"F/Versions/A") withIntermediateDirectories:YES attributes:nil error:nil];
    symlink("A", at(a, @"F/Versions/Current").UTF8String);
    symlink("Versions/Current/F", at(a, @"F/F").UTF8String);
    symlink("../../../App", at(a, @"F/Versions/A/up").UTF8String);
  });
  app(@"a link one step too far", kLeadsOutside, ^(NSString* a) {
    [fm createDirectoryAtPath:at(a, @"F") withIntermediateDirectories:YES attributes:nil error:nil];
    symlink("../../x", at(a, @"F/up").UTF8String);
  });
  app(@"a pipe", kLeadsOutside, ^(NSString* a) { mkfifo(at(a, @"pipe").UTF8String, 0600); });
}

// ---- an archive: stored entries, written by hand, because no tool writes the bad ones

static uint32_t crc(NSData* d) {
  uint32_t c = ~0u;
  const uint8_t* b = d.bytes;
  for (NSUInteger i = 0; i < d.length; ++i) {
    c ^= b[i];
    for (int k = 0; k < 8; ++k) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
  }
  return ~c;
}
// Each: name, contents (or for a link where it leads), kind ("link", "wrong" for a wrong checksum, "big" for a claimed size of 3 GB)
static NSString* zip(NSArray<NSArray*>* entries) {
  NSMutableData *z = [NSMutableData data], *dir = [NSMutableData data];
  void (^u16)(NSMutableData*, uint16_t) = ^(NSMutableData* o, uint16_t v) { [o appendBytes:&v length:2]; };
  void (^u32)(NSMutableData*, uint32_t) = ^(NSMutableData* o, uint32_t v) { [o appendBytes:&v length:4]; };
  for (NSArray* e in entries) {
    NSData *name = [e[0] dataUsingEncoding:4], *body = [e[1] isKindOfClass:NSData.class] ? e[1] : [e[1] dataUsingEncoding:4];
    NSString* kind = e.count > 2 ? e[2] : @"";
    const uint32_t c = crc(body) ^ [kind isEqual:@"wrong"], size = [kind isEqual:@"big"] ? 3u << 30 : (uint32_t)body.length, start = (uint32_t)z.length;
    const uint32_t mode = [kind isEqual:@"link"] ? S_IFLNK | 0777 : [e[0] hasSuffix:@"/"] ? S_IFDIR | 0755 : S_IFREG | 04644;
    for (int central = 0; central < 2; ++central) {
      NSMutableData* o = central ? dir : z;
      u32(o, central ? 0x02014b50 : 0x04034b50);
      if (central) u16(o, 3 << 8 | 20);
      u16(o, 20), u16(o, 0x800 /* names in UTF-8 */), u16(o, 0), u32(o, 0);
      u32(o, c), u32(o, size), u32(o, size), u16(o, (uint16_t)name.length), u16(o, 0);
      if (central) u16(o, 0), u16(o, 0), u16(o, 0), u32(o, mode << 16), u32(o, start);
      [o appendData:name];
      if (!central) [o appendData:body];
    }
  }
  const uint32_t start = (uint32_t)z.length;
  [z appendData:dir];
  u32(z, 0x06054b50), u32(z, 0), u16(z, (uint16_t)entries.count), u16(z, (uint16_t)entries.count), u32(z, (uint32_t)dir.length), u32(z, start), u16(z, 0);
  NSString* path = at(fresh(), @"some.ipa");
  put(path, z);
  return path;
}
static const uint64_t kMuch = 10ull << 30;
static NSString* unpacked(NSString* ipa, uint64_t room) {
  noted = nil;
  NSString* why = unpackIPA(ipa, ipa.stringByDeletingLastPathComponent, room, ^(NSString* s) { noted = s; });
  // Nothing is left of a refused one, and nothing ever lies outside.
  if (![fm fileExistsAtPath:at(root, @"evil")] && ![fm fileExistsAtPath:at(ipa.stringByDeletingLastPathComponent, @"unpacking")] &&
      (!why || ![fm fileExistsAtPath:at(ipa.stringByDeletingLastPathComponent, @"Payload")])) return why;
  return @"it left something behind";
}
static void archives(void) {
  NSData* i = [NSData dataWithContentsOfFile:at(newApp(), @"Info.plist")];
  NSArray* sound = @[ @[ @"Payload/", @"" ], @[ @"Payload/App.app/Info.plist", i ], @[ @"Payload/App.app/App", program(kGood) ] ];
  NSArray* (^plus)(NSArray*) = ^(NSArray* more) { return [sound arrayByAddingObjectsFromArray:more]; };
  NSString* ipa = zip(plus(@[
    @[ @"Payload/App.app/zh/名字.txt", @"text" ], @[ @"Payload/App.app/L", @"zh/名字.txt", @"link" ], @[ @"iTunesMetadata.plist", @"x" ],
    @[ @"Payload/._App.app", @"x" ], @[ @"__MACOSX/Payload/App.app/._App", @"x" ]
  ]));
  expect(@"a sound archive", unpacked(ipa, kMuch), nil);
  NSString *dir = ipa.stringByDeletingLastPathComponent, *a = onlyApp(at(dir, @"Payload"));
  expect(@"its app is sound", a ? verdict(a) : kNotOneApp, nil);
  expect(@"a name in Chinese, through a link", [NSString stringWithContentsOfFile:at(a, @"L") encoding:4 error:nil], @"text");
  expect(@"nothing else was unpacked", [[[fm contentsOfDirectoryAtPath:dir error:nil] sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@" "], @"Payload some.ipa");
  struct stat st;
  lstat(at(a, @"App").UTF8String, &st);
  expect(@"nothing keeps a set-user bit", st.st_mode & 07000 ? @"it does" : nil, nil);

  expect(@"up and out", unpacked(zip(plus(@[ @[ @"Payload/App.app/../../../evil", @"x" ] ])), kMuch), kLeadsOutside);
  expect(@"up and out, not below Payload", unpacked(zip(plus(@[ @[ @"../evil", @"x" ] ])), kMuch), kLeadsOutside);
  expect(@"from the top", unpacked(zip(plus(@[ @[ [root stringByAppendingString:@"/evil"], @"x" ] ])), kMuch), kLeadsOutside);
  expect(@"a file through a link", unpacked(zip(plus(@[ @[ @"Payload/App.app/out", root, @"link" ], @[ @"Payload/App.app/out/evil", @"x" ] ])), kMuch), kNotAnArchive);
  expect(@"a link through a link", unpacked(zip(plus(@[ @[ @"Payload/App.app/out", root, @"link" ], @[ @"Payload/App.app/out/evil", @"x", @"link" ] ])), kMuch), kNotAnArchive);
  expect(@"one name twice", unpacked(zip(plus(@[ @[ @"Payload/App.app/App", @"x" ] ])), kMuch), kNotAnArchive);
  expect(@"a wrong checksum", unpacked(zip(plus(@[ @[ @"Payload/App.app/x", @"x", @"wrong" ] ])), kMuch), kNotAnArchive);
  expect(@"too big for the disk", unpacked(zip(plus(@[ @[ @"Payload/App.app/x", @"x", @"big" ] ])), 1 << 30), kNoRoom);
  expect(@"no room at all", unpacked(zip(sound), kKeepFree), kNoRoom);
  expect(@"no Payload", unpacked(zip(@[ @[ @"App.app/App", @"x" ] ]), kMuch), kNotOneApp);
  NSString* text = at(fresh(), @"some.ipa");
  put(text, [@"this is no archive" dataUsingEncoding:4]);
  expect(@"no archive", unpacked(text, kMuch), kNotAnArchive);
  NSString* cut = zip(sound);
  NSData* whole = [NSData dataWithContentsOfFile:cut];
  put(cut, [whole subdataWithRange:NSMakeRange(0, whole.length / 2)]);
  expect(@"half an archive", unpacked(cut, kMuch), kNotAnArchive);
  NSString* two = zip(plus(@[ @[ @"Payload/Other.app/x", @"x" ] ]));
  expect(@"two apps unpack", unpacked(two, kMuch), nil);
  expect(@"two apps are not one", onlyApp(at(two.stringByDeletingLastPathComponent, @"Payload")), nil);
  NSString* link = zip(@[ @[ @"Payload/App.app", @"/", @"link" ], @[ @"Payload/x", @"x" ] ]);
  expect(@"a link as the app unpacks", unpacked(link, kMuch), nil);
  expect(@"a link is no app", onlyApp(at(link.stringByDeletingLastPathComponent, @"Payload")), nil);
}

// Every length and many single changed bytes of a program: read without a step outside it (the sanitizer watches).
static void damaged(void) {
  for (int fat = 0; fat < 3; ++fat) {
    NSData* d = program((struct Made){.platform = 11, .minos = 27 << 16, .fat = fat == 1, .wide = fat == 2});
    struct Code c;
    for (NSUInteger n = 0; n < d.length; n += n < 300 ? 1 : 97) {
      void* exact = malloc(n ?: 1);
      memcpy(exact, d.bytes, n);
      readCode([NSData dataWithBytesNoCopy:exact length:n freeWhenDone:YES], &c);
    }
    srandom(1);
    for (int k = 0; k < 20000; ++k) {
      NSMutableData* m = [d mutableCopy];
      const NSUInteger where = (fat && k & 1 ? 4096 : 0) + (NSUInteger)random() % 128;
      ((uint8_t*)m.mutableBytes)[where] = (uint8_t)random();
      readCode(m, &c);
      ++checked;
    }
  }
}

int main(void) {
  @autoreleasepool {
    fm = NSFileManager.defaultManager;
    root = at(NSTemporaryDirectory(), NSUUID.UUID.UUIDString);
    removals();
    versions();
    apps();
    archives();
    damaged();
    [fm removeItemAtPath:root error:nil];
    printf("%s: %d checks, %d wrong\n", bad ? "NOT OK" : "ok", checked, bad);
    return bad != 0;
  }
}
