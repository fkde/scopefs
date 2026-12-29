// Run from the checkout root through macos/run. No shell for remote data.
#import "Host.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <poll.h>
#include <set>
#include <sys/file.h>
#include <sys/socket.h>
#include <thread>

volatile sig_atomic_t stopped;

bool matches(NSString *text, NSString *pattern) {
  if (![text isKindOfClass:NSString.class] || !text.length)
    return false;
  auto full = [NSString stringWithFormat:@"\\A(?:%@)\\z", pattern];
  return [text rangeOfString:full options:NSRegularExpressionSearch].location != NSNotFound;
}

bool fileType(NSString *path, mode_t type) {
  struct stat st {};
  return lstat(path.fileSystemRepresentation, &st) == 0 && (st.st_mode & S_IFMT) == type;
}

int exclusiveFile(NSString *path, bool nonblocking) {
  int fd = open(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
  check(fd >= 0);
  if (flock(fd, LOCK_EX | (nonblocking ? LOCK_NB : 0))) {
    int err = errno;
    close(fd);
    if (err == EWOULDBLOCK && nonblocking)
      return -1;
    check(false);
  }
  return fd;
}

Args *sshCommand(Args *extra, NSString *remote) {
  NSMutableArray *args = [@[@"/usr/bin/ssh", @"-T", @"-F", @"/dev/null", @"-i", vmPath(@"key"),
                 @"-o", @"IdentitiesOnly=yes", @"-o", @"BatchMode=yes",
                 @"-o", @"StrictHostKeyChecking=yes", @"-o",
                 [@"UserKnownHostsFile=" stringByAppendingString:vmPath(@"known_hosts")],
                 @"-o", @"ConnectTimeout=6", @"-o", @"ServerAliveInterval=10",
                 @"-p", @"22491"] mutableCopy];
  [args addObjectsFromArray:extra];
  [args addObject:@"demo@127.0.0.1"];
  if (remote)
    [args addObject:remote];
  return args;
}

NSArray *jsonRows(NSString *text) {
  id rows = [NSJSONSerialization JSONObjectWithData:bytes(text) options:0 error:nil];
  check([rows isKindOfClass:NSArray.class]);
  return rows;
}

Process::Process(Args *args, bool capture, bool pipeInput, NSDictionary *extra, bool silent) {
  task = [NSTask new];
  task.executableURL = [NSURL fileURLWithPath:args.firstObject];
  task.arguments = [args subarrayWithRange:NSMakeRange(1, args.count - 1)];
  if (extra) {
    NSMutableDictionary *env = [NSProcessInfo.processInfo.environment mutableCopy];
    [env addEntriesFromDictionary:extra];
    task.environment = env;
  }
  if (pipeInput) {
    auto *pipe = [NSPipe pipe];
    task.standardInput = pipe;
    input = pipe.fileHandleForWriting;
  } else {
    task.standardInput = NSFileHandle.fileHandleWithNullDevice;
  }
  if (capture) {
    auto *pipe = [NSPipe pipe];
    task.standardOutput = pipe;
    output = pipe.fileHandleForReading;
  } else {
    task.standardOutput = NSFileHandle.fileHandleWithNullDevice;
  }
  if (silent)
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
  check([task launchAndReturnError:nil]);
}

Process::~Process() {
  closeInput();
  [output closeFile];
  if (task.running) {
    [task terminate];
    const auto deadline = Clock::now() + 3s;
    while (task.running && Clock::now() < deadline)
      std::this_thread::sleep_for(20ms);
    if (task.running)
      kill(task.processIdentifier, SIGKILL);
  }
}

bool Process::running() const { return task.running; }
void Process::closeInput() {
  [input closeFile];
  input = nil;
}
void Process::writeInput(NSData *data) {
  check(input && [input writeData:data error:nil]);
}

NSData *Process::readChunk() {
  pollfd event{output.fileDescriptor, POLLIN, 0};
  int result = poll(&event, 1, 400);
  if (result == 0 || (result < 0 && errno == EINTR))
    return nil;
  check(result > 0);
  char chunk[65536];
  auto size = read(output.fileDescriptor, chunk, sizeof(chunk));
  if (size < 0 && errno == EINTR)
    return nil;
  check(size >= 0);
  return [NSData dataWithBytes:chunk length:size];
}

// Bound records and wake up periodically even if the SSH peer is silent.
bool Process::lines(const Active &active, const Receive &consume) {
  auto *buffer = [NSMutableData data];
  while (active()) {
    @autoreleasepool {
      auto *chunk = readChunk();
      if (!chunk)
        continue;
      if (!chunk.length)
        return true;
      [buffer appendData:chunk];
      while (auto end = static_cast<const char *>(memchr(buffer.bytes, '\n', buffer.length))) {
        size_t n = end - static_cast<const char *>(buffer.bytes);
        check(n <= 1500000);
        auto *line = [[NSString alloc] initWithBytes:buffer.bytes length:n encoding:NSUTF8StringEncoding];
        check(line != nil);
        consume(line);
        [buffer replaceBytesInRange:NSMakeRange(0, n + 1) withBytes:nullptr length:0];
      }
      check(buffer.length <= 1500000, @"Zu große Nachricht aus der Demo.");
    }
  }
  return false;
}

int Process::finish(int seconds) {
  closeInput();
  const auto deadline = Clock::now() + std::chrono::seconds(seconds);
  while (task.running && Clock::now() < deadline && !stopped)
    std::this_thread::sleep_for(20ms);
  check(!task.running, @"Zeitüberschreitung beim Verbinden mit der Demo.");
  return task.terminationStatus;
}

NSString *capture(Args *cmd, int timeout, bool silent) {
  Process proc(cmd, true, false, nil, silent);
  const auto deadline = Clock::now() + std::chrono::seconds(timeout);
  auto *result = [NSMutableData data];
  for (;;) {
    check(!stopped && Clock::now() < deadline);
    auto *chunk = proc.readChunk();
    if (!chunk)
      continue;
    if (!chunk.length)
      break;
    [result appendData:chunk];
    check(result.length <= 4 * 1024 * 1024);
  }
  check(proc.finish(2) == 0);
  return string(result);
}

static NSArray *words(NSString *text) {
  auto *parts = [text componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  return [parts filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"length > 0"]];
}

static bool privateIP(NSString *host, in_addr &address) {
  if (inet_pton(AF_INET, host.UTF8String, &address) != 1)
    return false;
  auto ip = ntohl(address.s_addr);
  return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
}

NSString *demoHost(NSString *container) {
  check(fileType(vmPath(@"monitor"), S_IFSOCK) && fileType(vmPath(@"shares"), S_IFREG));
  check([container isEqual:@"scopefs"] || matches(container, @"[0-9a-f]{64}"));
  auto format = @"{{.Name}} {{.State.Running}} {{index .Config.Labels \"dev.scopefs.vm\"}} "
                 "{{range $name, $net := .NetworkSettings.Networks}}{{$name}} {{$net.IPAddress}} {{end}}";
  auto args = @[@"/usr/bin/env", @"docker", @"--context", @"orbstack", @"inspect",
                @"--type=container", @"-f", format, container];
  auto fields = words(capture(args, 6));
  check(fields.count == 5 && [fields[0] isEqual:@"/scopefs"] && [fields[1] isEqual:@"true"]);
  NSString *pid = fields[2], *host = fields[4];
  check(matches(pid, @"[1-9][0-9]+") &&
        [fields[3] isEqual:[@"scopefs-mac-" stringByAppendingString:pid]]);
  auto listeners = words(capture(@[@"/usr/sbin/lsof", @"-nP", @"-a", @"-p", pid,
                                  @"-iTCP@127.0.0.1:1445", @"-sTCP:LISTEN", @"-t"], 6));
  sockaddr_in target{};
  target.sin_family = AF_INET;
  target.sin_port = htons(445);
  check([listeners isEqual:@[pid]] && privateIP(host, target.sin_addr));
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  check(fd >= 0);
  bool ok = fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
  if (ok && connect(fd, reinterpret_cast<sockaddr *>(&target), sizeof(target))) {
    pollfd p{fd, POLLOUT, 0};
    int error = 0;
    socklen_t len = sizeof(error);
    ok = errno == EINPROGRESS && poll(&p, 1, 2000) == 1 &&
         !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) && !error;
  }
  close(fd);
  check(ok, @"Die private IP der ScopeFS-Demo ist nicht verfügbar.");
  return host;
}

static std::set<int> ports(NSArray *rows, bool platform) {
  std::set<int> active;
  for (NSDictionary *row in rows) {
    check([row isKindOfClass:NSDictionary.class]);
    if (![row[@"status"] isEqual:@"active"])
      continue;
    NSDictionary *smb = row[@"samba"];
    if (![smb isKindOfClass:NSDictionary.class])
      continue;
    bool ready = [smb[@"state"] isEqual:@"ready"];
    if (platform && (ready || [smb[@"state"] isEqual:@"mounted"]))
      active.insert(1445);
    NSNumber *port = smb[@"port"];
    if (ready && [port isKindOfClass:NSNumber.class] &&
        CFGetTypeID((__bridge CFTypeRef)port) != CFBooleanGetTypeID() &&
        !CFNumberIsFloatType((__bridge CFNumberRef)port)) {
      auto n = port.longLongValue;
      if (n == 1445 || (n >= 24450 && n <= 24481))
        active.insert(int(n));
    }
  }
  return active;
}

static void forwardShares() {
  for (int attempt = 0; attempt < 40 && !stopped; ++attempt) {
    Process status(sshCommand(@[], @"while :; do "
      "if test -s \"$XDG_RUNTIME_DIR/scopefs/platform.json\"; then echo platform; fi; "
      "scopefsctl status --json 2>/dev/null || echo '[]'; sleep 4; done"), true);
    std::map<int, std::unique_ptr<Process>> connections;
    bool seen = false, platform = false;
    status.lines([] { return !stopped; }, [&](NSString *line) {
      seen = true;
      if ([line isEqual:@"platform"]) {
        platform = true;
        return;
      }
      auto desired = ports(jsonRows(line), platform);
      platform = false;
      std::erase_if(connections, [&](const auto &entry) {
        return !desired.contains(entry.first) || !entry.second->running();
      });
      for (int port : desired) {
        if (connections.contains(port))
          continue;
        auto pair = [NSString stringWithFormat:@"127.0.0.1:%d:127.0.0.1:%d", port, port];
        auto args = sshCommand(@[@"-N", @"-o", @"ExitOnForwardFailure=yes", @"-L", pair]);
        connections.emplace(port, std::make_unique<Process>(args, false));
      }
    });
    if (seen || !fileType(vmPath(@"monitor"), S_IFSOCK))
      break;
    std::this_thread::sleep_for(3s);
  }
}

int main(int argc, char **argv) {
  umask(0077);
  std::signal(SIGINT, [](int) { stopped = 1; });
  std::signal(SIGTERM, [](int) { stopped = 1; });
  std::signal(SIGPIPE, SIG_IGN);
  @autoreleasepool {
    try {
      check(argc >= 2);
      NSString *mode = @(argv[1]);
      auto args = [NSProcessInfo.processInfo.arguments subarrayWithRange:NSMakeRange(2, argc - 2)];
      if ([mode isEqual:@"ip"] && args.count <= 1)
        std::puts(demoHost(args.count ? args.firstObject : @"scopefs").UTF8String);
      else if ([mode isEqual:@"shares"] && !args.count)
        forwardShares();
      else if ([mode isEqual:@"projects"])
        projectCommand(args);
      else if ([mode isEqual:@"test-projects"])
        testProjects(args);
      else if ([mode isEqual:@"clipboard"])
        clipboard(args);
      else if ([mode isEqual:@"self-test"] && !args.count) {
        in_addr ip{};
        check(privateIP(@"10.1.1.2", ip) && privateIP(@"172.31.0.1", ip));
        check(!privateIP(@"172.32.0.1", ip) && !privateIP(@"127.0.0.1", ip));
        check([capture(@[@"/bin/echo", @"ScopeFS"], 2) isEqual:@"ScopeFS\n"]);
        Process pipe(@[@"/bin/cat"], true, true);
        pipe.writeInput(bytes(@"READY\nTEXT YQ==\n"));
        pipe.closeInput();
        NSMutableArray *lines = [NSMutableArray array];
        check(pipe.lines([] { return !stopped; }, [&](NSString *line) { [lines addObject:line]; }));
        check(pipe.finish(2) == 0 && [lines isEqual:@[@"READY", @"TEXT YQ=="]]);
        auto row = ^NSDictionary *(NSNumber *port) {
          return @{@"status":@"active", @"samba":@{@"state":@"ready", @"port":port}};
        };
        auto found = ports(@[row(@24450), row(@24481), row(@24449), row(@445), row(@24452.0),
                             @{@"status":@"inactive", @"samba":@{@"state":@"ready", @"port":@24451}}],
                           true);
        check(found == std::set<int>{1445, 24450, 24481});
        auto mounted = @[@{@"status":@"active", @"samba":@{@"state":@"mounted", @"port":NSNull.null}}];
        check(ports(mounted, false).empty() && ports(mounted, true) == std::set<int>{1445});
        testParsing();
        testClipboardParser();
        std::puts("Private addresses, ports, launch, projects, URL encoding and clipboard messages OK");
      } else {
        return 2;
      }
    } catch (const std::exception &e) {
      if (!stopped)
        std::fprintf(stderr, "%s\n", e.what());
      return stopped ? 0 : 1;
    }
  }
  return 0;
}
