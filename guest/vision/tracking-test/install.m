// SPDX-License-Identifier: GPL-3.0-or-later

// Pision: puts one app into a visionOS root, for tests. visionOS has no installer of ours yet, and iDroid's daemon
// (guest/installer) is built for iOS and does much more; this does what that one does for a single app: a bundle
// container and a data container of containermanagerd's, and a new LaunchServices database, for which installd tells what
// it finds in its containers. Runs as root in the booted system (scripts/install-tracking-test.sh).
//   vision-install DIRECTORY           what is asked for there: NAME.app is put in, in place of an older one; a file
//                                      `remove` names the bundle to take out, with its data; with a file `try` the
//                                      app's refusal test runs too, from where it was put and as an app's user (launchd
//                                      starts no program from there as a job). Nothing there: nothing is done
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern id os_transaction_create(const char* name) NS_RETURNS_RETAINED;  // libSystem's, not in the SDK
@interface LSApplicationWorkspace : NSObject
+ (instancetype)defaultWorkspace;
- (BOOL)_LSPrivateRebuildApplicationDatabasesForSystemApps:(BOOL)system internal:(BOOL)internal user:(BOOL)user;
- (BOOL)applicationIsInstalled:(NSString*)bundleID;
@end
@interface LSApplicationProxy : NSObject
+ (instancetype)applicationProxyForIdentifier:(NSString*)ident;
- (NSURL*)bundleURL;
@end
@interface MCMContainer : NSObject
+ (instancetype)containerWithIdentifier:(NSString*)ident createIfNecessary:(BOOL)create existed:(BOOL*)existed error:(NSError**)error;
@property(readonly) NSURL* url;
@end

static void say(NSString* line) {
  printf("vision-install: %s\n", line.UTF8String);
  fflush(stdout);
}
static NSURL* container(NSString* cls, NSString* ident, BOOL create, NSError** why) {
  BOOL existed = NO;
  return [[NSClassFromString(cls) containerWithIdentifier:ident createIfNecessary:create existed:&existed error:why] url];
}
static BOOL rebuild(NSString* ident) {
  LSApplicationWorkspace* ws = [NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
  const BOOL rebuilt = [ws _LSPrivateRebuildApplicationDatabasesForSystemApps:YES internal:NO user:NO];
  say([NSString stringWithFormat:@"LaunchServices made its database again: %@", rebuilt ? @"yes" : @"NO"]);
  return [ws applicationIsInstalled:ident];
}
static BOOL clear(NSURL* dir, BOOL (^which)(NSString*)) {
  NSFileManager* fm = NSFileManager.defaultManager;
  BOOL ok = YES;
  for (NSString* name in [fm contentsOfDirectoryAtPath:dir.path error:nil])
    if (which(name)) ok = [fm removeItemAtPath:[dir.path stringByAppendingPathComponent:name] error:nil] && ok;
  return ok;
}

static int try(NSString* program) {
  const pid_t child = fork();
  if (!child) {
    if (setgid(501) || setuid(501)) _exit(2);
    execl(program.fileSystemRepresentation, program.fileSystemRepresentation, "--refusals", "5", "0", NULL);
    _exit(3);
  }
  int status = 0;
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) return say(@"its refusal test did not end"), 1;
  return WEXITSTATUS(status);
}

static int put(NSString* app, BOOL then) {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSDictionary* info = [NSDictionary dictionaryWithContentsOfFile:[app stringByAppendingPathComponent:@"Info.plist"]];
  NSString* ident = info[@"CFBundleIdentifier"];
  if (![ident isKindOfClass:NSString.class] || ![app.pathExtension isEqual:@"app"]) return say(@"that is no app"), 1;
  NSError* why = nil;
  NSURL *bundle = nil, *data = nil;
  say([NSString stringWithFormat:@"asking for containers for %@", ident]);
  // The daemons that answer start with the system, as this does.
  for (int i = 0; i < 60 && !(bundle && data); ++i) {
    if (i == 1) say([NSString stringWithFormat:@"waiting for them: %@", why]);
    if (i) sleep(1);
    bundle = container(@"MCMAppContainer", ident, YES, &why);
    data = container(@"MCMAppDataContainer", ident, YES, &why);
  }
  if (!bundle || !data) return say([NSString stringWithFormat:@"no container for it: %@", why]), 1;
  NSString* to = [bundle.path stringByAppendingPathComponent:app.lastPathComponent];
  if (!clear(bundle, ^(NSString* name) { return [name.pathExtension isEqual:@"app"]; }) || ![fm copyItemAtPath:app toPath:to error:&why])
    return say([NSString stringWithFormat:@"cannot put it into its container: %@", why]), 1;
  chmod(to.fileSystemRepresentation, 0755);
  for (NSString* name in [fm enumeratorAtPath:to]) chmod([to stringByAppendingPathComponent:name].fileSystemRepresentation, 0755);
  say([NSString stringWithFormat:@"%@ is in %@", ident, to]);
  for (int i = 0; i < 10; ++i) {
    if (i) sleep(3);
    if (!rebuild(ident)) continue;
    LSApplicationProxy* proxy = [NSClassFromString(@"LSApplicationProxy") applicationProxyForIdentifier:ident];
    NSString* at = proxy.bundleURL.path;
    say([NSString stringWithFormat:@"%@ is installed%@", ident, [at.lastPathComponent isEqual:to.lastPathComponent] ? @"" : @", but from another place"]);
    return then ? try([to stringByAppendingPathComponent:info[@"CFBundleExecutable"]]) : 0;
  }
  return say(@"LaunchServices does not know it"), 1;
}

static int takeOut(NSString* ident) {
  NSError* why = nil;
  NSURL *bundle = container(@"MCMAppContainer", ident, NO, &why), *data = container(@"MCMAppDataContainer", ident, NO, &why);
  // The containers themselves stay, empty: they are containermanagerd's, and an app that comes back gets them again.
  BOOL ok = clear(bundle, ^(NSString* name) { return [name.pathExtension isEqual:@"app"]; });
  ok = clear(data, ^(NSString* name) { return (BOOL)![name hasPrefix:@".com.apple"]; }) && ok;
  const BOOL there = rebuild(ident);
  say([NSString stringWithFormat:@"%@: %@", ident, there ? @"STILL installed" : ok ? @"taken out" : @"taken out, but not all of its files"]);
  return there || !ok;
}

int main(int argc, char** argv) {
  @autoreleasepool {
    // It has something to do until it ends. Without its word for that visionOS may end it as idle after 30 s, while it
    // waits for containermanagerd or installd (docs/vision/memory.md).
    static id busy __attribute__((unused));
    busy = os_transaction_create("dev.pision.vision-install");
    // Not in the SDK, and nothing else here brings them in.
    static const char* const kNeeded[] = {"/System/Library/PrivateFrameworks/MobileContainerManager.framework/MobileContainerManager",
                                          "/System/Library/Frameworks/CoreServices.framework/CoreServices"};
    for (int i = 0; i < 2; ++i)
      if (!dlopen(kNeeded[i], RTLD_NOW)) return say(@(dlerror())), 1;
    if (argc == 3 && !strcmp(argv[1], "remove")) return takeOut(@(argv[2]));
    if (argc != 2) return say(@"which directory?"), 1;
    NSFileManager* fm = NSFileManager.defaultManager;
    NSString* dir = @(argv[1]);
    NSString* gone = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:@"remove"] encoding:NSUTF8StringEncoding error:nil];
    gone = [gone stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (gone.length) return takeOut(gone);
    for (NSString* name in [fm contentsOfDirectoryAtPath:dir error:nil])
      if ([name.pathExtension isEqual:@"app"])
        return put([dir stringByAppendingPathComponent:name], [fm fileExistsAtPath:[dir stringByAppendingPathComponent:@"try"]]);
    return say(@"nothing to do"), 0;
  }
}
