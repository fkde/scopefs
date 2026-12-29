#pragma once

#import <AppKit/AppKit.h>
#include <chrono>
#include <csignal>
#include <functional>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Args = NSArray<NSString *>;
using Active = std::function<bool()>;
using Receive = std::function<void(NSString *)>;

extern volatile sig_atomic_t stopped;
inline void check(bool result, NSString *message = @"Bitte die Demo und die aktiven Freigaben prüfen.") {
  if (!result)
    throw std::runtime_error(message.UTF8String);
}
inline NSString *vmPath(NSString *file) {
  return [@".vm" stringByAppendingPathComponent:file].stringByStandardizingPath;
}
inline NSString *baseDirectory() {
  return [NSHomeDirectory() stringByAppendingPathComponent:@"ScopeFS"];
}
inline NSData *bytes(NSString *s) { return [s dataUsingEncoding:NSUTF8StringEncoding]; }
inline NSString *string(NSData *data) {
  auto *text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
  check(text != nil);
  return text;
}
bool matches(NSString *text, NSString *pattern);
bool fileType(NSString *path, mode_t type);
int exclusiveFile(NSString *path, bool nonblocking = false);
Args *sshCommand(Args *extra, NSString *remote = nil);
NSArray *jsonRows(NSString *text);

class Process {
  NSTask *task;
  NSFileHandle *input = nil;
  NSFileHandle *output = nil;

public:
  Process(Args *args, bool capture, bool pipeInput = false, NSDictionary *extra = nil,
          bool silent = false);
  Process(const Process &) = delete;
  ~Process();
  bool running() const;
  void writeInput(NSData *data);
  void closeInput();
  NSData *readChunk();
  bool lines(const Active &active, const Receive &consume);
  int finish(int seconds);
};

NSString *capture(Args *cmd, int timeout, bool silent = false);
NSString *demoHost(NSString *container = @"scopefs");
void clipboard(Args *args);
void projectCommand(Args *args);
void testProjects(Args *args);
void testParsing();
void testClipboardParser();

@interface Project : NSObject
@property(copy) NSString *remote;
@property(copy) NSString *password;
@property BOOL readOnly;
@end
using Projects = NSDictionary<NSString *, Project *>;
Projects *projects();
NSString *mounted(NSString *path);
bool attach(NSString *path, Project *row);
void eject(NSString *name, NSString *base);
