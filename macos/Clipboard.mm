// One-way demo clipboard. Only process new events after the guest is ready.
#import "Host.h"
#include <fcntl.h>
#include <optional>
#include <thread>

namespace {
bool secretText(NSString *text) { return matches(text, @"[a-f0-9]{32}"); }

NSString *decode(NSString *line, bool &secret) {
  secret = [line hasPrefix:@"SECRET "];
  if (!secret && ![line hasPrefix:@"TEXT "])
    return nil;
  auto *data = [[NSData alloc] initWithBase64EncodedString:[line substringFromIndex:secret ? 7 : 5]
                                                  options:0];
  if (!data.length || data.length > 1024 * 1024)
    return nil;
  auto *text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
  secret |= secretText(text);
  return text;
}

struct Destination {
  bool testing;
  NSPasteboard *board;
  std::optional<NSInteger> secret;
  Clock::time_point deadline;

  explicit Destination(bool test)
      : testing(test), board(test ? NSPasteboard.pasteboardWithUniqueName : NSPasteboard.generalPasteboard) {}
  ~Destination() {
    expire(true);
    if (testing)
      [board releaseGlobally];
  }
  void expire(bool force = false) {
    if (secret && (force || Clock::now() >= deadline)) {
      // Do not touch a subsequent Mac copy.
      if (board.changeCount == *secret)
        [board clearContents];
      secret.reset();
    }
  }
  void put(NSString *text, bool password) {
    auto *item = [NSPasteboardItem new];
    check([item setString:text forType:NSPasteboardTypeString]);
    if (password) {
      check([item setData:NSData.data forType:@"org.nspasteboard.ConcealedType"]);
      check([item setData:NSData.data forType:@"org.nspasteboard.TransientType"]);
    }
    secret.reset();
    [board clearContents];
    check([board writeObjects:@[item]], @"macOS konnte den Text nicht übernehmen.");
    if (password) {
      secret = board.changeCount;
      deadline = Clock::now() + 30s;
    }
  }
};

void session(bool testing, const Active &active) {
  Destination target(testing);
  auto *remote = @"NO_AT_BRIDGE=1 DISPLAY=:0 XAUTHORITY=\"$HOME/.Xauthority\" "
                  "exec \"$HOME/scopefs/build/vm-clipboard\"";
  if (testing)
    remote = [remote stringByAppendingString:@" --test"];
  // Keep the input pipe open so the guest sees EOF when this helper exits.
  Process proc(sshCommand(@[], remote), true, true);
  bool started = false;
  bool eof = proc.lines([&] {
    target.expire();
    return active();
  }, [&](NSString *line) {
    if ([line isEqual:@"READY"]) {
      started = true;
      if (!testing) {
        std::puts("Aktiv bis zum Ausschalten der VM. Ubuntu → Mac, nur neuer Text. Mit Ctrl+C beenden.");
        std::fflush(stdout);
      }
    } else if (started && active()) {
      bool secret;
      if (auto *text = decode(line, secret))
        target.put(text, secret);
    }
  });
  if (!eof || !active())
    return;
  check(started && proc.finish(3) == 0,
        @"Verbindung zur VM beendet. Ist der Desktop gestartet?");
  if (testing) {
    auto *board = target.board;
    check([[board stringForType:NSPasteboardTypeString] isEqual:@"ScopeFS · Grüße\nZeile 2 🐧"]);
    target.put(@"ScopeFS · test", true);
    check([board.types containsObject:@"org.nspasteboard.ConcealedType"] &&
          [board.types containsObject:@"org.nspasteboard.TransientType"]);
    target.expire(true);
    check(![board stringForType:NSPasteboardTypeString]);
    auto *hex = @"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    target.put(hex, secretText(hex));
    check(target.secret.has_value());
    [board clearContents];
    check([board setString:@"Mac" forType:NSPasteboardTypeString]);
    target.expire(true);
    check([[board stringForType:NSPasteboardTypeString] isEqual:@"Mac"]);
    std::puts("Isolated X11 → macOS text, password expiry and local copy protection OK");
  }
}

void removeMarker(NSString *path) {
  check(!unlink(path.fileSystemRepresentation) || errno == ENOENT);
}
} // namespace

void testClipboardParser() {
  bool secret;
  auto encoded = [](NSString *s) { return [bytes(s) base64EncodedStringWithOptions:0]; };
  auto *text = @"ScopeFS · Grüße\nZeile 2 🐧";
  check([decode([@"TEXT " stringByAppendingString:encoded(text)], secret) isEqual:text] && !secret);
  check([decode([@"SECRET " stringByAppendingString:encoded(text)], secret) isEqual:text] && secret);
  auto *hex = @"0123456789abcdef0123456789abcdef";
  check([decode([@"TEXT " stringByAppendingString:encoded(hex)], secret) isEqual:hex] && secret);
  check(!decode(@"TEXT ****", secret) && !decode(@"TEXT /w==", secret) &&
        !decode(@"TEXT ", secret) && !decode(@"IGNORE YQ==", secret));
  auto *tooLarge = [NSMutableData dataWithLength:1024 * 1024 + 1];
  check(!decode([@"TEXT " stringByAppendingString:[tooLarge base64EncodedStringWithOptions:0]], secret));
}

void clipboard(Args *args) {
  auto *usage = @"VM-Zwischenablage.command [--test | --stop | --autostart on|off]";
  if ([args isEqual:@[@"--help"]] || [args isEqual:@[@"-h"]]) {
    std::puts(usage.UTF8String);
    return;
  }
  check(fileType(@".vm", S_IFDIR), @"Bitte die Demo vorbereiten.");
  auto *lockPath = vmPath(@"clipboard.lock");
  auto *autostart = vmPath(@"clipboard-autostart");
  if ([args isEqual:@[@"--autostart", @"on"]]) {
    int fd = open(autostart.fileSystemRepresentation, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
    check(fd >= 0);
    close(fd);
    std::puts("Automatischer Start für diese grafische Demo aktiviert.");
    return;
  }
  if ([args isEqual:@[@"--autostart", @"off"]]) {
    removeMarker(autostart);
    removeMarker(lockPath);
    std::puts("Übertragung und automatischer Start deaktiviert.");
    return;
  }
  if ([args isEqual:@[@"--stop"]]) {
    removeMarker(lockPath);
    return;
  }
  if ([args isEqual:@[@"--test"]])
    return session(true, [] { return !stopped; });
  NSInteger parent = 0;
  if (args.count) {
    check(args.count == 2 && [args[0] isEqual:@"--vm-pid"] && matches(args[1], @"[0-9]+"), usage);
    parent = args[1].integerValue;
    check(parent > 1 && getppid() == parent);
  }
  int fd = exclusiveFile(lockPath, true);
  if (fd < 0) {
    std::puts("Die Übertragung ist schon aktiv.");
    return;
  }
  auto active = [&] {
    struct stat st {};
    return !stopped && !fstat(fd, &st) && st.st_nlink &&
           (!parent || (getppid() == parent && fileType(autostart, S_IFREG)));
  };
  // Only an automatic session retries while the same parent QEMU process lives.
  while (active()) {
    @autoreleasepool {
      try {
        session(false, active);
      } catch (const std::exception &) {
        if (!parent && active())
          throw;
      }
    }
    if (!parent || !active())
      break;
    std::this_thread::sleep_for(2s);
  }
  close(fd);
}
