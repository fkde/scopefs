// Exercise read-only samples, keeping all original mounts in place.
#import "Host.h"
#include <memory>
#include <thread>
#include <vector>

namespace {
void checkPicker(NSString *path) {
  auto *app = NSApplication.sharedApplication;
  [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
  [app finishLaunching];
  auto *panel = NSOpenPanel.openPanel;
  panel.title = @"ScopeFS · Test der Projektauswahl";
  panel.canChooseFiles = NO;
  panel.canChooseDirectories = YES;
  panel.canCreateDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.directoryURL = [NSURL fileURLWithPath:path isDirectory:YES];
  __block BOOL done = NO;
  auto *loop = NSRunLoop.currentRunLoop;
  [panel beginWithCompletionHandler:^(NSModalResponse) { done = YES; }];
  auto deadline = Clock::now() + 8s;
  bool selected = false;
  while (!stopped && !done && !selected && Clock::now() < deadline) {
    [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    if (panel.visible && [panel.directoryURL.path isEqual:path])
      for (NSURL *url in panel.URLs)
        selected |= [url.path isEqual:path];
  }
  if (!done)
    [panel cancel:nil];
  [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.3]];
  check(selected, @"The project was not selected in the folder picker");
  std::puts("Project selectable in a native macOS folder picker");
}

void checkFinder(bool picker) {
  auto *path = @"/Volumes/Example";
  auto *host = demoHost();
  auto *marker = [NSString stringWithFormat:@"@%@/Example on %@ (smbfs,", host, path];
  auto session = [&]() -> NSArray * {
    for (NSString *line in [capture(@[@"/sbin/mount"], 15) componentsSeparatedByString:@"\n"]) {
      if (![line containsString:marker])
        continue;
      struct stat st {};
      check(![line containsString:@"nobrowse"] && !stat(path.fileSystemRepresentation, &st));
      return @[@(st.st_dev), line];
    }
    throw std::runtime_error("Missing native Example mount");
  };
  auto *original = session();
  auto *file = [path stringByAppendingPathComponent:@"composer.json"];
  auto *held = [NSFileHandle fileHandleForReadingAtPath:file];
  auto *data = [held readDataToEndOfFileAndReturnError:nil];
  check(data.length > 0);
  auto *again = [NSMutableData dataWithLength:data.length];
  for (int i = 0; i < 2; ++i) {
    auto *listing = capture(@[@"/usr/bin/smbutil", @"view", @"-N",
                               [@"//" stringByAppendingString:host]], 30);
    check([listing containsString:@"Example"]);
    auto *url = [NSString stringWithFormat:@"smb://%@/Example", host];
    check(Process(@[@"/usr/bin/open", @"-g", url], false).finish(30) == 0);
    std::this_thread::sleep_for(2s);
    check([session() isEqual:original] &&
          pread(held.fileDescriptor, again.mutableBytes, data.length, 0) == ssize_t(data.length) &&
          [again isEqual:data]);
  }
  if (picker)
    checkPicker(path);
  check([session() isEqual:original] && [[NSData dataWithContentsOfFile:file] isEqual:data]);
  check(![NSFileManager.defaultManager fileExistsAtPath:[path stringByAppendingPathComponent:@".env"]]);
  [held closeFile];
  std::puts("Finder URL reopened twice, listing and original file descriptor retained");
}

NSArray<NSURL *> *visible(NSURL *url, Args *keys = nil) {
  auto *items = [NSFileManager.defaultManager contentsOfDirectoryAtURL:url
                                         includingPropertiesForKeys:keys
                                                            options:NSDirectoryEnumerationSkipsHiddenFiles
                                                              error:nil];
  check(items != nil);
  return items;
}

void checkFolder(NSURL *url, Project *row, Args *keys) {
  auto *path = url.path;
  check(path && [mounted(path) isEqual:row.remote], @"Run ScopeFS-Projekte.command first");
  check(!attach(path, row), @"A second invocation should reuse the mount");
  auto *values = [url resourceValuesForKeys:[keys arrayByAddingObject:NSURLIsHiddenKey] error:nil];
  check([values[NSURLIsDirectoryKey] boolValue] && [values[NSURLIsReadableKey] boolValue] &&
        [values[NSURLVolumeIsReadOnlyKey] boolValue] && [values[NSURLIsHiddenKey] isEqual:@NO]);
  check([values[NSURLVolumeIsBrowsableKey] isEqual:@NO], @"Reconnect the project with the new launcher");
  auto *items = [NSSet setWithArray:[visible(url) valueForKey:@"lastPathComponent"]];
  check([[NSSet setWithArray:@[@"composer.json", @"README.md", @"src"]] isSubsetOfSet:items]);
  std::printf("%s visible as folder, read-only and reusable\n", path.lastPathComponent.UTF8String);
  std::fflush(stdout);
}

void reader(NSString *path) {
  for (int i = 0; i < 25; ++i) {
    check(!stopped);
    auto *file = [path stringByAppendingPathComponent:@"composer.json"];
    auto *json = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    check([[json stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet] isEqual:@"{}"]);
    check(fileType([path stringByAppendingPathComponent:@"src/Allowed.php"], S_IFREG));
    for (NSString *name in @[@".env", @".gitea/deploy.yaml", @"debug.log"])
      check(![NSFileManager.defaultManager fileExistsAtPath:[path stringByAppendingPathComponent:name]]);
    std::this_thread::sleep_for(250ms);
  }
}

void checkEncryption(NSString *path) {
  auto *status = capture(@[@"/usr/bin/smbutil", @"statshares", @"-m", path], 30);
  NSMutableDictionary *fields = [NSMutableDictionary dictionary];
  for (NSString *line in [status componentsSeparatedByString:@"\n"]) {
    auto *parts = [line componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    auto *tokens = [parts filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"length > 0"]];
    if (tokens.count == 2)
      fields[tokens[0]] = tokens[1];
  }
  check([fields[@"SMB_VERSION"] hasPrefix:@"SMB_3"] &&
        [fields[@"SIGNING_ON"] isEqual:@"TRUE"] && [fields[@"ENCRYPTION_REQUIRED"] isEqual:@"TRUE"]);
}

void parallelReaders(Args *paths, NSString *second) {
  auto *all = [paths arrayByAddingObject:second];
  for (NSString *path in all)
    checkEncryption(path);
  std::vector<std::unique_ptr<Process>> jobs;
  auto *binary = NSProcessInfo.processInfo.arguments.firstObject;
  for (NSString *path in @[paths.firstObject, paths.firstObject, paths.lastObject, second])
    jobs.push_back(std::make_unique<Process>(@[binary, @"test-projects", @"--reader", path], false));
  for (auto &job : jobs)
    check(job->finish(60) == 0);
  std::printf("%lu encrypted mounts and four concurrent readers OK\n", (unsigned long)all.count);
}

void checkParallel(Args *paths, Project *row) {
  char pattern[] = ".vm/parallel.XXXXXXXX";
  check(mkdtemp(pattern));
  auto *base = [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:@(pattern)];
  auto *name = paths.firstObject.lastPathComponent;
  auto *second = [base stringByAppendingPathComponent:name];
  // Never recursively delete a directory that could still contain a mount.
  auto cleanup = [&] {
    if ([mounted(second) isEqual:row.remote])
      eject(name, base);
    check(!rmdir(second.fileSystemRepresentation) || errno == ENOENT);
    check(!rmdir(base.fileSystemRepresentation));
  };
  try {
    check(attach(second, row));
    parallelReaders(paths, second);
  } catch (...) {
    // Let the cleanup commands finish after Ctrl+C.
    stopped = 0;
    cleanup();
    throw;
  }
  cleanup();
}
} // namespace

void testProjects(Args *args) {
  auto *usage = @"test-projects [--finder] [--picker]";
  if ([args isEqual:@[@"--help"]] || [args isEqual:@[@"-h"]]) {
    std::puts(usage.UTF8String);
    return;
  }
  if (args.count == 2 && [args[0] isEqual:@"--reader"])
    return reader(args[1]);
  bool picker = [args containsObject:@"--picker"];
  bool finder = [args containsObject:@"--finder"];
  check(args.count == NSUInteger(picker) + NSUInteger(finder), usage);
  if (finder)
    return checkFinder(picker);
  auto *shares = projects();
  auto *keys = @[NSURLIsDirectoryKey, NSURLIsReadableKey, NSURLVolumeIsBrowsableKey, NSURLVolumeIsReadOnlyKey];
  auto *base = [NSURL fileURLWithPath:baseDirectory() isDirectory:YES];
  NSMutableDictionary<NSString *, NSURL *> *folders = [NSMutableDictionary dictionary];
  for (NSURL *url in visible(base, keys))
    folders[url.path] = url;
  NSMutableArray<NSString *> *paths = [NSMutableArray array];
  for (NSString *name in @[@"Example", @"PHP Coding"]) {
    if (!shares[name].readOnly)
      continue;
    auto *path = [base.path stringByAppendingPathComponent:name];
    checkFolder(folders[path], shares[name], keys);
    [paths addObject:path];
  }
  check(paths.count > 0, @"Activate a read-only sample project");
  if (picker)
    checkPicker(paths.firstObject);
  checkParallel(paths, shares[paths.firstObject.lastPathComponent]);
  for (NSString *path in paths)
    check([mounted(path) isEqual:shares[path.lastPathComponent].remote] &&
          fileType([path stringByAppendingPathComponent:@"composer.json"], S_IFREG));
  std::puts("Original mounts still readable after disconnecting the extra session");
}
