// SPDX-License-Identifier: GPL-3.0-or-later
// Pision's app installer in visionOS: installs, updates and removes apps from outside. docs/vision/apps.md has the why.
//
// The Android side leaves a job in the inbox, /private/var/mobile/Media/iDroidInbox/JOB (as JOB.part, renamed when whole), with
//   Payload/NAME.app   an unpacked app, as upstream's installer for iOS gets it, or
//   ANY.ipa            a packed one, or
//   Remove             a file with the identifier of the app to be removed,
// and then connects to the socket kSocket. launchd holds that socket, starts this program for a connection, and it ends again when
// nothing came for a while: visionOS has no process of ours while there is nothing to do. fwprep (vision_installer.go) makes the
// job. It does not run at visionOS's start: Pision connects for work that was left once the Home View is up.
//
// Results are upstream's receipts, .results/JOB in the inbox: a stage, a line feed, and the identifier or the reason. Stages:
// checking, moving, registering, waiting, restoring and removing on the way; installed, removed, invalid (nothing was touched),
// failed, restored (the old app is back) and recovery (tried again at the next start) at the end.
//
// Install and update are upstream's (guest/installer/install_transaction.h): the job moves to kTransactions, the bundle goes into
// a container of containermanagerd's, the journal brings the old one back after an interruption at any point, and LaunchServices
// makes its database again, for which installd names what lies in its containers. visionOS's installd does not install these apps
// itself: it asks for a signature with a provisioning profile. Removing it does do, by the service the Home View asks.
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <locale.h>
#include <objc/message.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>

#ifdef STOP_FOR_TESTS
// A build for tests ends itself at the Nth point where an interruption could leave something half done (build-vision-installer.sh).
static void stopPoint(const char* what);
static int stoppingRename(const char* from, const char* to);
#define rename stoppingRename
#else
#define stopPoint(WHAT) ((void)0)
#endif
#import "../../installer/install_registration.h"
#import "install_unpack.h"
#undef rename

@interface LSApplicationWorkspace : NSObject
+ (instancetype)defaultWorkspace;
- (BOOL)_LSPrivateRebuildApplicationDatabasesForSystemApps:(BOOL)system internal:(BOOL)internal user:(BOOL)user;
- (BOOL)applicationIsInstalled:(NSString*)ident;
@end
@interface MCMContainer : NSObject
+ (instancetype)containerWithIdentifier:(NSString*)ident createIfNecessary:(BOOL)create existed:(BOOL*)existed error:(NSError**)error;
- (void)destroyContainerWithCompletion:(void (^)(NSError*))done;
@property(readonly) NSURL* url;
@end
@interface IXAppInstallCoordinator : NSObject
+ (void)uninstallAppWithBundleID:(NSString*)ident requestUserConfirmation:(BOOL)ask completion:(void (^)(NSInteger, NSError*))done;
@end
@interface RBSProcessPredicate : NSObject
+ (instancetype)predicateMatchingBundleIdentifier:(NSString*)ident;
@end
@interface RBSTerminateContext : NSObject
+ (instancetype)defaultContextWithExplanation:(NSString*)why;
@end
@interface RBSTerminateRequest : NSObject
- (instancetype)initWithPredicate:(id)predicate context:(id)context;
- (BOOL)execute:(NSError**)error;
@end
extern int launch_activate_socket(const char* name, int** fds, size_t* count);  // launch.h, which only the macOS SDK has

#ifdef INSTALLER_HOST_TEST
static NSString *kInbox, *kTransactions, *kFirmwareApps, *kAppContainers, *kSettings, *kLogDir, *kSystemApps;
#else
static NSString* const kSystemApps = @"/Applications";
static NSString* const kInbox = @"/private/var/mobile/Media/iDroidInbox";
static NSString* const kTransactions = @"/private/var/mobile/Library/iDroidInstallTransactions";
static NSString* const kFirmwareApps = @"/System/Library/Caches/idroid/firmware-apps";  // fwprep's: a container's name on each line
static NSString* const kAppContainers = @"/private/var/containers/Bundle/Application";
static NSString* const kSettings = @"/private/var/mobile/Library/Preferences";
static NSString* const kLogDir = @"/private/var/idroid";
#endif
// The team of the apps signed here, upstream's: fixed, so that an app keeps its keychain items across updates.
static const char kTeam[] = "IDROIDAPPS";
// Longer than the 10 s launchd lets pass between two starts of a job: whoever comes after the end is not kept waiting.
enum { kIdleSeconds = 12, kMostTries = 3 };

static NSString* const kNoList = @"The list of visionOS's own apps is missing. Set up visionOS again.";
static NSString* const kNotReady = @"visionOS was not ready to install apps. Try again.";
static NSString* const kNoContainer = @"visionOS gave the app no place.";
static NSString* const kNotSigned = @"A part of the app could not be signed.";
static NSString* const kGaveUp = @"The installer failed on it more than once.";
static NSString* const kNotRemovable = @"It belongs to visionOS and is not removed here.";
static NSString* const kNotInstalled = @"It is not installed.";
static NSString* const kNotAllRemoved = @"Some of it could not be removed. Try again.";

// NSLog reaches nobody on the headset: what happened goes to a file that starts again when it is long.
static void say(NSString* fmt, ...) NS_FORMAT_FUNCTION(1, 2);
static void say(NSString* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  NSString* s = [[NSString alloc] initWithFormat:fmt arguments:a];
  va_end(a);
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  fprintf(stderr, "%ld.%01ld pision-installd: %s\n", (long)now.tv_sec, now.tv_nsec / 100000000, s.UTF8String);
}
static void openLog(void) {
  NSString* path = [kLogDir stringByAppendingPathComponent:@"pision-installd.log"];
  mkdir(kLogDir.fileSystemRepresentation, 0755);
  struct stat st;
  const BOOL lengthy = !lstat(path.fileSystemRepresentation, &st) && st.st_size > 256 << 10;
  int fd = open(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC | (lengthy ? O_TRUNC : 0), 0600);
  if (fd >= 0) dup2(fd, STDERR_FILENO), close(fd);
}

#ifdef STOP_FOR_TESTS
static void stopPoint(const char* what) {
  static int at, stop = -1;
  if (stop < 0) stop = [NSString stringWithContentsOfFile:[kLogDir stringByAppendingPathComponent:@"install-stop"] encoding:NSUTF8StringEncoding error:nil].intValue;
  if (++at == stop) {
    say(@"STOPPED at %d: %s", at, what);
    kill(getpid(), SIGKILL);
  }
}
static int stoppingRename(const char* from, const char* to) {
  char what[256];
  snprintf(what, sizeof what, "before %s becomes %s", strrchr(from, '/') + 1, strrchr(to, '/') + 1);
  stopPoint(what);
  return rename(from, to);
}
#endif

static NSString* at(NSString* dir, NSString* name) { return [dir stringByAppendingPathComponent:name]; }

static NSString* container(NSString* cls, NSString* ident, BOOL create) {
  BOOL existed = NO;
  NSError* e = nil;
  NSString* path = [[NSClassFromString(cls) containerWithIdentifier:ident createIfNecessary:create existed:&existed error:&e] url].path;
  if (!path && create) say(@"%@ of %@: %@", cls, ident, e);
  return path;
}

static BOOL destroy(NSString* cls, NSString* ident) {
  BOOL had = NO;
  MCMContainer* c = [NSClassFromString(cls) containerWithIdentifier:ident createIfNecessary:NO existed:&had error:nil];
  if (!c) return YES;
  NSString* path = c.url.path;
  dispatch_semaphore_t done = dispatch_semaphore_create(0);
  __block NSError* why = nil;
  [c destroyContainerWithCompletion:^(NSError* e) {
    why = e;
    dispatch_semaphore_signal(done);
  }];
  const BOOL late = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC)) != 0;
  const BOOL gone = !path || absent(path);
  say(@"%@ of %@: %@%@", cls, ident, gone ? @"gone" : @"STILL THERE", late ? @", no answer" : why ? [@", " stringByAppendingString:why.description] : @"");
  return gone;
}

static LSApplicationWorkspace* workspace(void) { return [NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace]; }

// The apps in installd's containers, each with its container's name.
static BOOL eachApp(void (^with)(NSString* uuid, NSString* app)) {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSArray* dirs = [fm contentsOfDirectoryAtPath:kAppContainers error:nil];
  BOOL complete = dirs != nil;
  for (NSString* uuid in dirs) {
    NSArray* files = [fm contentsOfDirectoryAtPath:at(kAppContainers, uuid) error:nil];
    if (!files) complete = NO;
    for (NSString* n in files)
      if (appName(n)) @autoreleasepool { with(uuid, at(at(kAppContainers, uuid), n)); }
  }
  return complete;
}

// The identifiers of the firmware's removable apps, which lie beside the user's, as they are and in small letters; nil without the
// list. fwprep writes it.
static NSDictionary<NSString*, NSString*>* firmwareIdents(void) {
  NSString* s = [NSString stringWithContentsOfFile:kFirmwareApps encoding:NSUTF8StringEncoding error:nil];
  NSSet* names = [NSSet setWithArray:[s componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]];
  NSMutableDictionary* r = [NSMutableDictionary dictionary];
  eachApp(^(NSString* uuid, NSString* app) {
    NSString* ident = [names containsObject:uuid] ? infoString(infoOf(app), @"CFBundleIdentifier") : nil;
    if (ident) r[ident.lowercaseString] = ident;
  });
  return r.count ? r : nil;
}

static NSDictionary<NSString*, NSString*>* gFirmware;

// Their identifiers, and the groups they and the apps in /Applications are in, in small letters.
static NSSet<NSString*>* applesNames(void) {
  static NSMutableSet* names;
  if (names) return names;
  NSDate* t = NSDate.date;
  NSMutableSet* r = [NSMutableSet setWithArray:gFirmware.allKeys];
  NSFileManager* fm = NSFileManager.defaultManager;
  void (^from)(NSString*) = ^(NSString* app) {
    for (NSString* g in groupsOf(app)) [r addObject:g.lowercaseString];
    for (NSString* dir in @[ @"PlugIns", @"Extensions" ])
      for (NSString* n in [fm contentsOfDirectoryAtPath:at(app, dir) error:nil])
        for (NSString* g in groupsOf(at(at(app, dir), n))) [r addObject:g.lowercaseString];
  };
  for (NSString* n in [fm contentsOfDirectoryAtPath:kSystemApps error:nil]) @autoreleasepool { from(at(kSystemApps, n)); }
  eachApp(^(__unused NSString* uuid, NSString* app) {
    if (gFirmware[infoString(infoOf(app), @"CFBundleIdentifier").lowercaseString]) from(app);
  });
  say(@"%lu names are Apple's, %.1f s", (unsigned long)r.count, -t.timeIntervalSinceNow);
  return names = r;
}

static uint32_t systemVersion(void) {
  return packedVersion(infoString(installDictionary(@"/System/Library/CoreServices/SystemVersion.plist"), @"ProductVersion") ?: @"0");
}

// At visionOS's start this runs beside containermanagerd's and installd's first steps. A firmware app has a container and a record
// in LaunchServices as soon as they can answer, so that "not yet" is never taken for "no".
static BOOL containersReady(void) {
  for (int i = 0; gFirmware && i < 60; ++i) {
    if (i) sleep(1);
    if (container(@"MCMAppContainer", gFirmware.allValues.firstObject, NO)) return YES;
  }
  return NO;
}
static BOOL rebuildDatabase(void) {
  LSApplicationWorkspace* ws = workspace();
  for (int i = 0; gFirmware && i < 10; ++i) {
    if (i) sleep(3);
    NSDate* t = NSDate.date;
    const BOOL ok = [ws _LSPrivateRebuildApplicationDatabasesForSystemApps:YES internal:NO user:NO];
    BOOL knows = NO;
    for (NSString* ident in gFirmware.allValues) knows = knows || [ws applicationIsInstalled:ident];
    say(@"LaunchServices made its database again: %@, %.1f s", ok && knows ? @"yes" : @"not yet", -t.timeIntervalSinceNow);
    if (ok && knows) return YES;
  }
  return NO;
}
static RegisterBundle const registration = ^BOOL(NSString* ident, NSString* path, BOOL required, NSDictionary* info) {
  const BOOL rebuilt = rebuildDatabase(), present = [workspace() applicationIsInstalled:ident];
  stopPoint("the database is made");
  return rebuilt && (present ? path && registeredAt(ident, path, info) : !required);
};

static void endApp(NSString* ident) {
  NSError* e = nil;
  RBSTerminateContext* why = [NSClassFromString(@"RBSTerminateContext") defaultContextWithExplanation:@"Pision updates or removes the app"];
  id which = [NSClassFromString(@"RBSProcessPredicate") predicateMatchingBundleIdentifier:ident];
  if (![[[NSClassFromString(@"RBSTerminateRequest") alloc] initWithPredicate:which context:why] execute:&e] && e.code != 3 /* none runs */)
    say(@"ending %@: %@", ident, e);
}

static NSArray<NSString*>* extensionsOf(NSString* app) {
  NSMutableArray* r = [NSMutableArray array];
  for (NSString* rel in [NSFileManager.defaultManager enumeratorAtPath:app])
    if ([rel.pathExtension isEqual:@"appex"] && realDirectory(at(app, rel))) [r addObject:at(app, rel)];
  return r;
}

// Gives every program in the bundle that has no signature one, and an app's or extension's own program with it, as upstream's
// installer does, a keychain group of its own. A signature that is there stays as it is.
static NSString* sign(NSString* app) {
  NSFileManager* fm = NSFileManager.defaultManager;
  int made = 0;
  for (NSString* rel in [@[ @"" ] arrayByAddingObjectsFromArray:[fm enumeratorAtPath:app].allObjects]) {
    @autoreleasepool {
      NSString* path = rel.length ? at(app, rel) : app;
      struct stat st;
      if (lstat(path.fileSystemRepresentation, &st) || S_ISLNK(st.st_mode)) continue;
      chmod(path.fileSystemRepresentation, 0755);
      if (!S_ISREG(st.st_mode)) continue;
      if ([path.lastPathComponent hasPrefix:@".idroid-sign."]) {  // adhoc_sign.h's, from an interrupted try
        unlink(path.fileSystemRepresentation);
        continue;
      }
      NSString *dir = path.stringByDeletingLastPathComponent, *file = path.lastPathComponent;
      NSDictionary* info = infoOf(dir);
      NSString* ident = infoString(info, @"CFBundleIdentifier") ?: file;
      const BOOL own = [infoString(info, @"CFBundleExecutable") isEqual:file] && ([dir.pathExtension isEqual:@"app"] || [dir.pathExtension isEqual:@"appex"]);
      struct AdhocSignInfo s = {ident.UTF8String, kTeam, NULL, 0, NULL, 0, true};
      uint8_t *xml = NULL, *der = NULL;
      if (own && !adhoc_app_entitlements(kTeam, ident.UTF8String, &xml, &s.ents_xml_len, &der, &s.ents_der_len)) return kNotSigned;
      s.ents_xml = xml;
      s.ents_der = der;
      const enum AdhocSignResult r = adhoc_sign_file_info(path.fileSystemRepresentation, &s);
      free(xml);
      free(der);
      if (r == ADHOC_SIGN_ERROR) return say(@"cannot sign %@", rel), kNotSigned;
      made += r == ADHOC_SIGN_SIGNED;
    }
  }
  if (made) say(@"signed %d programs", made);
  return nil;
}

// Tells containermanagerd which groups a bundle is in, as installd does from the signature at a native install.
static BOOL tellGroups(NSString* ident, uint64_t dataClass, NSString* parent, NSArray* groups) {
  uint64_t (*set)(const char*, void*, void*) = (uint64_t (*)(const char*, void*, void*))dlsym(RTLD_DEFAULT, "container_set_code_signing_info_for_identifier");
  void* (*toXpc)(CFTypeRef) = (void* (*)(CFTypeRef))dlsym(RTLD_DEFAULT, "_CFXPCCreateXPCObjectFromCFObject");
  void (*drop)(void*) = (void (*)(void*))dlsym(RTLD_DEFAULT, "xpc_release");
  if (!set || !toXpc || !drop) return NO;
  NSMutableDictionary* options = [@{@"com.apple.MobileContainerManager.DataContainerClass" : @(dataClass)} mutableCopy];
  if (parent) options[@"com.apple.MobileContainerManager.ParentBundleID"] = parent;
  NSDictionary* claimed = @{@"com.apple.MobileContainerManager.Entitlements" : @{@"com.apple.security.application-groups" : groups}};
  void *c = toXpc((__bridge CFTypeRef)claimed), *o = toXpc((__bridge CFTypeRef)options);
  const BOOL ok = c && o && set(ident.UTF8String, c, o) == 1;
  if (c) drop(c);
  if (o) drop(o);
  return ok;
}

// The containers of the app, its groups and its extensions. The path of the bundle's, or nil.
static NSString* makeContainers(NSString* ident, NSString* app) {
  NSString* bundle = container(@"MCMAppContainer", ident, YES);
  if (!bundle || !container(@"MCMAppDataContainer", ident, YES)) return nil;
  NSArray* groups = groupsOf(app);
  for (NSString* g in groups)
    if (!container(@"MCMSharedDataContainer", g, YES)) return nil;
  if (groups.count && !tellGroups(ident, 2 /* an app's data */, nil, groups)) say(@"%@: its groups are not known to containermanagerd", ident);
  for (NSString* ext in extensionsOf(app)) {
    NSString* sub = infoString(infoOf(ext), @"CFBundleIdentifier");
    NSArray* own = groupsOf(ext);
    if (!container(@"MCMPluginKitPluginDataContainer", sub, YES)) return nil;
    if (own.count && !tellGroups(sub, 4 /* an extension's data */, ident, own)) say(@"%@: its groups are not known to containermanagerd", sub);
  }
  return bundle;
}

static BOOL receipt(NSString* entry, NSString* stage, NSString* detail) {
  NSString* dir = at(kInbox, @".results");
  if ((mkdir(dir.fileSystemRepresentation, 0700) && errno != EEXIST) || !realDirectory(dir)) return NO;
  return [[NSString stringWithFormat:@"%@\n%@", stage, detail ?: @""] writeToFile:at(dir, entry.lastPathComponent) atomically:YES encoding:NSUTF8StringEncoding error:nil];
}
static BOOL isEnd(NSString* stage) { return [@[ @"installed", @"removed", @"invalid", @"failed", @"restored" ] containsObject:stage]; }

// The job was done, and only its files are still there.
static BOOL completed(NSString* entry) {
  NSString* path = at(at(kInbox, @".results"), entry.lastPathComponent);
  NSString* s = regularMarker(path) ? [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil] : nil;
  return isEnd([s componentsSeparatedByString:@"\n"].firstObject);
}

static BOOL canRetire(NSString* entry) {
  if (regularMarker(at(entry, @".committed"))) return YES;
  return absent(at(entry, @".previous")) && (absent(at(entry, @".install.plist")) || regularMarker(at(entry, @".rolled-back")));
}
// In one rename: half a job must not look like a new one at the next start.
static BOOL retire(NSString* entry) {
  NSString* trash = at(kTransactions, [@".retired-" stringByAppendingString:NSUUID.UUID.UUIDString]);
  if (!canRetire(entry) || !moveAside(entry, trash)) return NO;
  stopPoint("the job is put aside");
  [NSFileManager.defaultManager removeItemAtPath:trash error:nil];
  return YES;
}

// A container without an app would be named to installd for ever.
static void dropEmptyContainer(NSString* ident) {
  NSString* dir = container(@"MCMAppContainer", ident, NO);
  for (NSString* n in dir ? [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil] : @[ @"x.app" ])
    if ([n.pathExtension isEqual:@"app"]) return;
  destroy(@"MCMAppContainer", ident);
}

// What an end is called follows from how far the job came; replaceInstall says "failed", "restored" and "recovery" itself.
typedef struct {
  NSString* why;
  NSString* detail;  // the identifier, where nothing went wrong
  NSString* stage;
} Outcome;

static Outcome recover(NSString* entry, ReportInstall report) {
  NSDictionary* j = installDictionary(at(entry, @".install.plist"));
  NSString* ident = infoString(j, @"id");
  if (!ident) return (Outcome){@"Cannot read the installation journal.", nil, @"recovery"};
  const BOOL previous = infoString(j, @"old") != nil;
  if (!regularMarker(at(entry, @".rolled-back"))) {
    report(@"restoring", nil);
    NSString* dir = containersReady() ? container(@"MCMAppContainer", ident, NO) : nil;
    if (!dir || !restoreInstall(entry, j, dir, registration) || !markInstall(entry, @".rolled-back"))
      return (Outcome){@"Installation was interrupted. Putting things back is tried again at the next start.", nil, @"recovery"};
  }
  if (!previous) dropEmptyContainer(ident);
  return previous ? (Outcome){@"Installation was interrupted. The previous app was restored.", nil, @"restored"}
                  : (Outcome){@"Installation was interrupted.", nil, @"failed"};
}

static Outcome install(NSString* entry, NSSet* blocked, ReportInstall report) {
#define INVALID(WHY) ((Outcome){WHY, nil, @"invalid"})
#define FAILED(WHY) ((Outcome){WHY, nil, @"failed"})
  NSString* committed = infoString(installDictionary(at(entry, @".install.plist")), @"id");
  if (regularMarker(at(entry, @".committed"))) return (Outcome){nil, committed, @"installed"};
  if (!absent(at(entry, @".install.plist"))) return recover(entry, report);
  if (!absent(at(entry, @".previous"))) return (Outcome){@"Cannot recover the previous app without a journal.", nil, @"recovery"};
  report(@"checking", nil);
  NSString *input = at(entry, @"input"), *payload = at(input, @"Payload");
  Note note = ^(NSString* s) { say(@"%@: %@", entry.lastPathComponent, s); };
  for (NSString* n in [NSFileManager.defaultManager contentsOfDirectoryAtPath:input error:nil]) {
    if ([n.pathExtension caseInsensitiveCompare:@"ipa"] != NSOrderedSame || [n hasPrefix:@"."] || !regularMarker(at(input, n))) continue;
    if (realDirectory(payload)) [NSFileManager.defaultManager removeItemAtPath:payload error:nil];  // of an interrupted try
    NSString* why = unpackIPA(at(input, n), input, roomAt(input), note);
    if (why) return INVALID(why);
    stopPoint("the archive is unpacked");
    unlink(at(input, n).fileSystemRepresentation);
    break;
  }
  NSString* app = onlyApp(payload);
  if (!app) return INVALID(kNotOneApp);
  if (!gFirmware) return FAILED(kNoList);
  NSString* why = appProblem(app, systemVersion(), applesNames(), note);
  if (why) return INVALID(why);
  if (roomAt(input) < kKeepFree) return INVALID(kNoRoom);
  NSDictionary* info = infoOf(app);
  NSString* ident = infoString(info, @"CFBundleIdentifier");
  if ([blocked containsObject:ident]) return (Outcome){nil, nil, @"waiting"};
  if ((why = sign(app))) return FAILED(why);
  stopPoint("the app is signed");
  if (!containersReady()) return FAILED(kNotReady);
  if (olderVersion(info, container(@"MCMAppContainer", ident, NO)))
    return INVALID(@"A newer version is installed. To install this version, remove the newer app first. This deletes its data.");
  NSString* dir = makeContainers(ident, app);
  if (!dir) return dropEmptyContainer(ident), FAILED(kNoContainer);
  stopPoint("the containers are there");
  endApp(ident);
  __block NSString* last = @"failed";
  why = replaceInstall(entry, dir, ident, app.lastPathComponent, [workspace() applicationIsInstalled:ident], info, registration, ^(NSString* s, NSString* d) {
    if ([@[ @"failed", @"restored", @"recovery" ] containsObject:s]) last = s;
    report(s, d);
  });
  if (!why) return (Outcome){nil, ident, @"installed"};
  if ([last isEqual:@"failed"]) dropEmptyContainer(ident);
  return (Outcome){why, nil, last};
}

// A saved list is only an upper bound. Another owner may have appeared since the record was written.
static NSArray* unusedGroups(NSArray* candidates, NSString* except) {
  if (!candidates.count) return @[];
  NSMutableArray* groups = [candidates mutableCopy];
  BOOL complete = eachApp(^(NSString* uuid, NSString* other) {
    if (!groups.count || [uuid isEqual:except]) return;
    NSArray* owned = readableGroups(other);
    if (owned) [groups removeObjectsInArray:owned];
    else [groups removeAllObjects];
  });
  if (!complete) return @[];
  for (NSString* g in [groups copy])
    if (!ownGroup(g, applesNames())) [groups removeObject:g];
  return groups;
}

// What the app leaves when its bundle is gone: groups that no other app is in, and its extensions. Written down first, because
// an interrupted removal has no bundle to read it from any more.
static NSDictionary* whatItHas(NSString* ident, NSString* app) {
  NSMutableArray* subs = [NSMutableArray array];
  for (NSString* ext in extensionsOf(app)) {
    NSString* sub = infoString(infoOf(ext), @"CFBundleIdentifier");
    if ([sub hasPrefix:[ident stringByAppendingString:@"."]]) [subs addObject:sub];
  }
  NSArray* groups = unusedGroups(groupsOf(app), app.stringByDeletingLastPathComponent.lastPathComponent);
  return @{@"id" : ident, @"extensions" : subs, @"groups" : groups};
}

static BOOL triedTooOften(NSString* entry);

static Outcome removeApp(NSString* entry, NSSet* blocked, ReportInstall report) {
  NSString* ident = [[NSString stringWithContentsOfFile:at(entry, @"input/Remove") encoding:NSUTF8StringEncoding error:nil]
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  if (!gFirmware) return FAILED(kNoList);
  if (!soundIdent(ident)) return INVALID(kNotInstalled);
  if (applesName(ident, applesNames())) return INVALID(kNotRemovable);
  // Wait through a second recovery attempt. Then return the button to the wearer.
  // Only a fresh request after that failure can skip native uninstall (which can delete groups).
  NSString* offers = at(kTransactions, @".keep-groups");
  NSString* offer = at(offers, ident);
  BOOL keep = regularMarker(at(entry, @".keep-groups"));
  if (!keep && ![blocked containsObject:ident]) {
    NSString* prior = [NSString stringWithContentsOfFile:offer encoding:NSUTF8StringEncoding error:nil];
    if (prior.length && [entry.lastPathComponent compare:prior] == NSOrderedDescending &&
        completed(at(kTransactions, prior)) && absent(at(kTransactions, prior))) {
      if (!markInstall(entry, @".keep-groups")) return FAILED(kNotAllRemoved);
      keep = YES;
    }
  }
  if ([blocked containsObject:ident] || (blocked.count && !keep)) {
    if (absent(at(entry, @".deferred")) && markInstall(entry, @".deferred")) return (Outcome){nil, nil, @"waiting"};
    if ([blocked containsObject:ident])
      return FAILED(([NSString stringWithFormat:@"Cannot remove %@ while its previous version is being restored.", ident]));
    mkdir(offers.fileSystemRepresentation, 0700);
    if (![entry.lastPathComponent writeToFile:offer atomically:YES encoding:NSUTF8StringEncoding error:nil]) return FAILED(kNotAllRemoved);
    NSString* why = [NSString stringWithFormat:@"An interrupted install could not be restored. Choose Remove again for %@ "
                                              @"to keep shared data and delete only this app and its private data.", ident];
    return FAILED(why);
  }
  if (triedTooOften(entry)) return FAILED(kGaveUp);
  unlink(offer.fileSystemRepresentation);
  report(@"removing", ident);
  if (!containersReady()) return FAILED(kNotReady);
  NSString* record = at(entry, @".remove.plist");
  NSDictionary* has = installDictionary(record);
  if (!has) {
    NSString *dir = container(@"MCMAppContainer", ident, NO), *app = nil;
    for (NSString* n in dir ? [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil] : @[])
      if (appName(n)) app = at(dir, n);
    if (!app) return INVALID(kNotInstalled);
    has = whatItHas(ident, app);
    if (![[NSPropertyListSerialization dataWithPropertyList:has format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil] writeToFile:record atomically:YES])
      return FAILED(kNotAllRemoved);
  }
  stopPoint("what it has is written down");
  endApp(ident);
  if (!keep && [workspace() applicationIsInstalled:ident]) {
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block NSError* why = nil;
    [NSClassFromString(@"IXAppInstallCoordinator") uninstallAppWithBundleID:ident requestUserConfirmation:NO completion:^(__unused NSInteger how, NSError* e) {
      why = e;
      dispatch_semaphore_signal(done);
    }];
    const BOOL late = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) != 0;
    say(@"%@: visionOS's own removal: %@", ident, late ? @"no answer" : why ? why.description : @"done");
    stopPoint("visionOS removed it");
  }
  // Nothing of this is there after visionOS's own removal but what that leaves; all of it after one that failed.
  BOOL ok = destroy(@"MCMAppContainer", ident);
  ok = destroy(@"MCMAppDataContainer", ident) && ok;
  for (NSString* sub in has[@"extensions"]) ok = destroy(@"MCMPluginKitPluginDataContainer", sub) && ok;
  stopPoint("its containers are gone");
  NSArray* groups = keep ? @[] : unusedGroups(has[@"groups"], nil);
  for (NSString* g in groups) ok = destroy(@"MCMSharedDataContainer", g) && ok;
  // cfprefsd keeps the settings of these apps in the shared place, not in their containers as on a real device.
  for (NSString* one in [[has[@"extensions"] arrayByAddingObjectsFromArray:groups] arrayByAddingObject:ident]) {
    NSString* p = at(kSettings, [one stringByAppendingString:@".plist"]);
    if (!unlink(p.fileSystemRepresentation)) say(@"%@: its settings are gone", one);
    ok = absent(p) && ok;
  }
  if ([workspace() applicationIsInstalled:ident]) ok = rebuildDatabase() && ![workspace() applicationIsInstalled:ident] && ok;
  return ok ? (Outcome){nil, ident, @"removed"} : FAILED(kNotAllRemoved);
}

// A job that ended this program before is not tried for ever: it would keep those behind it waiting at every start.
static BOOL triedTooOften(NSString* entry) {
  NSString* path = at(entry, @".tries");
  const int n = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil].intValue + 1;
  [[NSString stringWithFormat:@"%d", n] writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil];
  return n > kMostTries;
}

static BOOL interrupted(NSString* entry) {
  return !absent(at(entry, @".install.plist")) || !absent(at(entry, @".previous"));
}

static void rememberRecovery(NSString* entry, NSMutableSet* blocked) {
  if (!canRetire(entry))
    [blocked addObject:infoString(installDictionary(at(entry, @".install.plist")), @"id") ?: @""];
}

static void work(NSString* entry, NSMutableSet* blocked) {
  NSString* job = entry.lastPathComponent;
  NSDate* t = NSDate.date;
  if (!(completed(entry) && canRetire(entry))) {
    __block NSString* before = nil;
    ReportInstall report = ^(NSString* stage, NSString* detail) {
      if ([stage isEqual:before]) return;
      before = stage;
      say(@"%@: %@ %@", job, stage, detail ?: @"");
      // The ends are written below, when nothing more is to be done.
      if (!isEnd(stage) && ![stage isEqual:@"recovery"]) receipt(entry, stage, detail);
      stopPoint(stage.UTF8String);
    };
    const BOOL begun = interrupted(entry);
    Outcome o;
    if (!begun && regularMarker(at(entry, @"input/Remove"))) o = removeApp(entry, blocked, report);
    else if (!begun && triedTooOften(entry)) o = FAILED(kGaveUp);
    else o = install(entry, blocked, report);
    say(@"%@: %@, %@ (%.1f s)", job, o.stage, o.why ?: o.detail ?: @"-", -t.timeIntervalSinceNow);
    stopPoint("the work is done, its result is not written");
    if (!receipt(entry, o.stage, o.why ?: o.detail)) {
      rememberRecovery(entry, blocked);
      return say(@"%@: cannot write its result", job);
    }
    stopPoint("the result is written");
    if ([o.stage isEqual:@"waiting"]) {
      unlink(at(entry, @".tries").fileSystemRepresentation);  // it was not its turn
      return;
    }
  }
  if (!retire(entry)) rememberRecovery(entry, blocked);
}

static void scan(void) {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSArray* new = [[fm contentsOfDirectoryAtPath:kInbox error:nil] sortedArrayUsingSelector:@selector(compare:)];
  NSArray* old = [[fm contentsOfDirectoryAtPath:kTransactions error:nil] sortedArrayUsingSelector:@selector(compare:)];
  if (!old && mkdir(kTransactions.fileSystemRepresentation, 0700)) return say(@"%@: %s", kTransactions, strerror(errno));
  if (!realDirectory(kTransactions)) return;
  if (!gFirmware) gFirmware = firmwareIdents();
  NSMutableSet* blocked = [NSMutableSet set];
  // Interrupted installs first, then what was taken over but not begun, then the new.
  for (int begun = 1; begun >= 0; --begun)
    for (NSString* n in old) {
      NSString* entry = at(kTransactions, n);
      if (!realDirectory(entry)) continue;
      if ([n hasPrefix:@"."]) {
        if ([n hasPrefix:@".retired-"]) [fm removeItemAtPath:entry error:nil];
      } else if (interrupted(entry) == begun) {
        if (!begun && !realDirectory(at(entry, @"input"))) rmdir(entry.fileSystemRepresentation);
        else @autoreleasepool { work(entry, blocked); }
      }
    }
  for (NSString* n in new) {
    if ([n hasPrefix:@"."] || [n hasSuffix:@".part"]) continue;
    NSString* entry = at(kTransactions, n);
    if (claimInstall(at(kInbox, n), entry)) @autoreleasepool { work(entry, blocked); }
  }
}

int main(void) {
  @autoreleasepool {
    openLog();
    umask(022);
    signal(SIGPIPE, SIG_IGN);
    setlocale(LC_CTYPE, "en_US.UTF-8");  // libarchive gives names in it
    void (*busy)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "xpc_transaction_begin");
    if (busy) busy();  // or it may be ended as idle in the middle
    int* fds = NULL;
    size_t n = 0;
    const int err = launch_activate_socket("Wake", &fds, &n);
    if (err) say(@"no socket: %s", strerror(err));
    struct pollfd p = {n ? fds[0] : -1, POLLIN, 0};
    BOOL loaded = NO;
    do {
      // Everybody who came by now is served by the scan that follows.
      while (p.fd >= 0 && poll(&p, 1, 0) > 0) {
        const int c = accept(p.fd, NULL, NULL);
        if (c < 0) break;
        close(c);
      }
      if (!loaded) {
        static const char* const kNeeded[] = {"/System/Library/PrivateFrameworks/MobileContainerManager.framework/MobileContainerManager",
                                              "/System/Library/Frameworks/CoreServices.framework/CoreServices",
                                              "/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination",
                                              "/System/Library/PrivateFrameworks/RunningBoardServices.framework/RunningBoardServices"};
        for (size_t i = 0; i < sizeof kNeeded / sizeof *kNeeded; ++i)
          if (!dlopen(kNeeded[i], RTLD_NOW)) return say(@"%s", dlerror()), 1;
        loaded = YES;
      }
      @autoreleasepool { scan(); }
    } while (p.fd >= 0 && poll(&p, 1, kIdleSeconds * 1000) > 0);
    return 0;
  }
}
