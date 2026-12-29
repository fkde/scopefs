#import "Host.h"
#include <dirent.h>
#include <sys/mount.h>

@implementation Project
@end

// Supply the password only on stdin. The private pty and the mount command
// never receive the owner account or a URL containing a password.
static constexpr auto login = R"(
log_user 0
set timeout 25
fconfigure stdin -encoding binary -translation lf
if {[gets stdin secret] < 1} {exit 1}
spawn -noecho /sbin/mount_smbfs -s -o $env(flags) $env(remote) $env(here)
expect {
    -glob "*assword for $env(host):*" {
      after 300
      fconfigure $spawn_id -encoding binary -translation binary
      puts -nonewline $spawn_id "$secret\r"
      flush $spawn_id
    }
    eof {exit [lindex [wait] 3]}
    timeout {exit 3}
}
unset secret
expect {
    timeout {exit 4}
    eof {exit [lindex [wait] 3]}
}
)";

static bool validName(NSString *name) {
  return matches(name, @"[\\p{L}\\p{N}_ .-]+") &&
         [name isEqual:[name stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@" ."]]];
}

static bool validUser(NSString *user) { return matches(user, @"[a-z][a-z0-9_-]{0,30}"); }

static Projects *parseProjects(NSArray *items, NSString *host) {
  NSMutableDictionary<NSString *, Project *> *rows = [NSMutableDictionary dictionary];
  auto prefix = @"smb://127.0.0.1/";
  auto allowed = [NSCharacterSet characterSetWithCharactersInString:
                  @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"];
  for (NSArray *item in items) {
    check([item isKindOfClass:NSArray.class] && item.count == 4);
    for (id part in item)
      check([part isKindOfClass:NSString.class]);
    NSString *user = item[0], *url = item[1], *password = item[2], *mode = item[3];
    check([url hasPrefix:prefix]);
    auto *name = [url substringFromIndex:prefix.length].stringByRemovingPercentEncoding;
    check(validName(name) && !rows[name] && validUser(user) &&
          matches(password, @"[^\\x00-\\x1f\\x7f-\\x9f]+") && bytes(password).length <= 96 &&
          ([mode isEqual:@"read_only"] || [mode isEqual:@"direct"]),
          @"Ungültige Projektfreigabe.");
    auto *row = [Project new];
    auto *encoded = [name stringByAddingPercentEncodingWithAllowedCharacters:allowed];
    row.remote = [NSString stringWithFormat:@"//%@@%@/%@", user, host, encoded];
    row.password = password;
    row.readOnly = [mode isEqual:@"read_only"];
    rows[name] = row;
  }
  check(rows.count > 0);
  return rows;
}

void testParsing() {
  NSString *url = @"smb://127.0.0.1/Gr%C3%BC%C3%9Fe%20A";
  NSArray *example = @[@"vol1", url, @"sample", @"read_only"];
  auto *row = parseProjects(@[example], @"10.0.0.1")[@"Grüße A"];
  check(row.readOnly && [row.remote isEqual:@"//vol1@10.0.0.1/Gr%C3%BC%C3%9Fe%20A"]);
  for (NSArray *bad in @[@[example, example], @[@[@"owner@", url, @"sample", @"direct"]],
                      @[@[@"vol", @"smb://127.0.0.1/..%2Fname", @"sample", @"direct"]],
                      @[@[@"vol", url, @"secret\r", @"direct"]]]) {
    bool rejected = false;
    try {
      parseProjects(bad, @"10.0.0.1");
    } catch (const std::exception &) {
      rejected = true;
    }
    check(rejected);
  }
}

Projects *projects() {
  check(fileType(vmPath(@"monitor"), S_IFSOCK) && fileType(vmPath(@"shares"), S_IFREG),
        @"Bitte die ScopeFS-Demo mit Freigaben starten.");
  auto cmd = sshCommand(@[], @"exec \"$HOME/scopefs/build/vm-guest\" projects");
  auto data = capture(cmd, 30, true);
  return parseProjects(jsonRows(data), demoHost());
}

NSString *mounted(NSString *path) {
  auto marker = [NSString stringWithFormat:@" on %@ (smbfs,", path];
  for (NSString *line in [capture(@[@"/sbin/mount"], 15) componentsSeparatedByString:@"\n"]) {
    auto range = [line rangeOfString:marker];
    if (range.location != NSNotFound)
      return [line substringToIndex:range.location];
  }
  return nil;
}

static void ensureDirectory(NSString *path, bool empty) {
  auto *name = path.fileSystemRepresentation;
  struct stat st{}, parent{};
  auto *up = path.stringByDeletingLastPathComponent;
  check((mkdir(name, 0700) == 0 || errno == EEXIST) && !lstat(name, &st) &&
        S_ISDIR(st.st_mode) && st.st_uid == getuid() && !stat(up.fileSystemRepresentation, &parent) &&
        parent.st_dev == st.st_dev && st.st_ino != parent.st_ino,
        @"Bitte den lokalen Projektordner und seine Zugriffsrechte prüfen.");
  if (empty) {
    auto *content = [NSFileManager.defaultManager contentsOfDirectoryAtPath:path error:nil];
    check(content && content.count == 0, @"Der lokale Projektordner ist belegt.");
  }
}

bool attach(NSString *path, Project *row) {
  check(!fileType(path, S_IFLNK), @"Kein Einbinden über einen symbolischen Link möglich.");
  auto *current = mounted(path);
  if (current) {
    check([current.stringByRemovingPercentEncoding isEqual:row.remote.stringByRemovingPercentEncoding],
          @"Anderes Volume an diesem Pfad. Bitte im Finder prüfen.");
    DIR *dir = opendir(path.fileSystemRepresentation);
    check(dir != nullptr, @"Das Projekt antwortet nicht. Bitte im Finder auswerfen und erneut öffnen.");
    errno = 0;
    bool ok = readdir(dir) || !errno;
    closedir(dir);
    check(ok, @"Das Projekt antwortet nicht. Bitte im Finder auswerfen und erneut öffnen.");
    return false;
  }
  ensureDirectory(path, true);
  auto *host = [[row.remote componentsSeparatedByString:@"@"][1] componentsSeparatedByString:@"/"][0];
  auto *flags = @"nodev,nosuid,noexec,soft,sessionencrypt,nobrowse";
  if (row.readOnly)
    flags = [flags stringByAppendingString:@",ro"];
  Process proc(@[@"/usr/bin/expect", @"-c", @(login)], false, true,
               @{@"host":host, @"remote":row.remote, @"here":path, @"flags":flags}, true);
  proc.writeInput(bytes([row.password stringByAppendingString:@"\n"]));
  auto status = proc.finish(60);
  check(status == 0 && [mounted(path).stringByRemovingPercentEncoding
                              isEqual:row.remote.stringByRemovingPercentEncoding],
        [NSString stringWithFormat:@"%@ konnte nicht verbunden werden (Status %d). Bitte die Freigabe prüfen.",
                                  path.lastPathComponent, status]);
  return true;
}

void eject(NSString *name, NSString *base) {
  check(validName(name), @"Bitte nur den Namen eines Projekts angeben.");
  auto *path = [base stringByAppendingPathComponent:name];
  auto *remote = mounted(path).stringByRemovingPercentEncoding;
  auto *parts = [remote componentsSeparatedByString:@"@"];
  check(parts.count == 2 && [parts[0] hasPrefix:@"//"] &&
        validUser([parts[0] substringFromIndex:2]) &&
        [parts[1] isEqual:[NSString stringWithFormat:@"%@/%@", demoHost(), name]],
        @"Hier ist kein ScopeFS-Projekt verbunden.");
  check(!Process(@[@"/sbin/umount", path], false).finish(60),
        @"Bitte offene Dateien schließen und erneut versuchen.");
  std::printf("Getrennt %s\n", path.UTF8String);
}

void projectCommand(Args *args) {
  if ([args isEqual:@[@"--help"]] || [args isEqual:@[@"-h"]]) {
    std::puts("ScopeFS-Projekte.command [--no-open] [--eject PROJEKT]");
    return;
  }
  bool noOpen = false;
  NSString *remove = nil;
  for (NSUInteger i = 0; i < args.count; ++i) {
    if ([args[i] isEqual:@"--no-open"])
      noOpen = true;
    else if ([args[i] isEqual:@"--eject"] && !remove && i + 1 < args.count)
      remove = args[++i];
    else
      check(false, @"ScopeFS-Projekte.command [--no-open] [--eject PROJEKT]");
  }
  check(fileType(@".vm", S_IFDIR), @"Bitte die ScopeFS-Demo starten.");
  int lock = exclusiveFile(vmPath(@"projects.lock"));
  auto *base = baseDirectory();
  ensureDirectory(base, false);
  if (remove) {
    eject(remove, base);
  } else {
    auto *shares = projects();
    for (NSString *name in [shares.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
      auto *path = [base stringByAppendingPathComponent:name];
      bool created = attach(path, shares[name]);
      std::printf("%s %s\n", created ? "Verbunden" : "Bereits verbunden", path.UTF8String);
      std::fflush(stdout);
    }
    if (!noOpen)
      check(!Process(@[@"/usr/bin/open", base], false).finish(30));
    std::puts("Im Ordnerdialog mit ⌘⇧G direkt zum Projektpfad gehen. „Verbinden als“ wechselt das Konto.");
    std::puts("Die Ordner bleiben verbunden. Zum Trennen im Terminal diesen Starter mit --eject und dem Projektnamen aufrufen.");
  }
  close(lock);
}
