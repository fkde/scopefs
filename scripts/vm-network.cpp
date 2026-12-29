// Private TCP forwarder for the OrbStack demo. No SMB parsing or credentials.
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr size_t limit = 64;

// The OrbStack gateway and the adjacent Mac bridge are the only peers.
// Restrict the gateway to RFC 1918 addresses even if a route is misconfigured.
uint32_t privateGateway(std::istream &routes) {
  std::string line, device, destination;
  uint32_t raw;
  while (std::getline(routes, line)) {
    std::istringstream row(line);
    if (!(row >> device >> destination >> std::hex >> raw) ||
        device != "eth0" || destination != "00000000")
      continue;
    auto ip = ntohl(raw);
    if ((ip & 255) == 1 && (ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8))
      return ip;
  }
  return 0;
}

bool resolve(const char *host, uint16_t port, sockaddr_in &address) {
  addrinfo hint{}, *result = nullptr;
  hint.ai_family = AF_INET;
  hint.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, nullptr, &hint, &result))
    return false;
  address = *reinterpret_cast<sockaddr_in *>(result->ai_addr);
  address.sin_port = htons(port);
  freeaddrinfo(result);
  return address.sin_addr.s_addr != INADDR_ANY;
}

bool allowed(uint32_t ip, uint32_t gateway) {
  return gateway && (ip == gateway || ip == gateway - 1);
}

struct Buffer {
  std::array<char, 131072> data;
  size_t start = 0, end = 0;
  bool empty() const { return start == end; }
  bool readFrom(int fd) {
    auto count = recv(fd, data.data(), data.size(), 0);
    if (count < 0)
      return errno == EAGAIN || errno == EINTR;
    start = 0;
    end = count;
    return count > 0;
  }
  bool sendTo(int fd) {
    auto count = send(fd, data.data() + start, end - start, MSG_NOSIGNAL);
    if (count < 0)
      return errno == EAGAIN || errno == EINTR;
    start += count;
    return count > 0;
  }
};

struct Session {
  int peer, upstream;
  bool connecting = true;
  Clock::time_point deadline = Clock::now() + 5s;
  Buffer request, response;
  Session(int fd) : peer(fd), upstream(socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0)) {}
  ~Session() {
    close(peer);
    if (upstream >= 0)
      close(upstream);
  }
  bool begin(const sockaddr_in &host) {
    if (upstream < 0)
      return false;
    connecting = connect(upstream, reinterpret_cast<const sockaddr *>(&host), sizeof(host)) != 0;
    return !connecting || errno == EINPROGRESS;
  }
  static pollfd watch(int fd, const Buffer &from, const Buffer &to) {
    const auto flags = (from.empty() ? POLLIN : 0) | (to.empty() ? 0 : POLLOUT);
    return {fd, static_cast<short>(flags), 0};
  }
  void prepare(pollfd *pair) const {
    pair[0] = watch(peer, request, response);
    pair[1] = connecting ? pollfd{upstream, POLLOUT, 0} : watch(upstream, response, request);
  }
  static bool forward(const pollfd &event, Buffer &from, Buffer &to) {
    if (event.revents & (POLLERR | POLLNVAL))
      return false;
    if ((event.revents & POLLOUT) && !to.empty() && !to.sendTo(event.fd))
      return false;
    if (from.empty() && (event.revents & (POLLIN | POLLHUP)))
      return from.readFrom(event.fd);
    return !(event.revents & POLLHUP);
  }
  bool pump(const pollfd *pair) {
    if (connecting) {
      if (Clock::now() >= deadline)
        return false;
      if (pair[1].revents) {
        int error = 0;
        socklen_t len = sizeof(error);
        if (getsockopt(upstream, SOL_SOCKET, SO_ERROR, &error, &len) || error)
          return false;
        connecting = false;
      }
    }
    return forward(pair[0], request, response) &&
           (!pair[1].revents || forward(pair[1], response, request));
  }
};
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string(argv[1]) == "--test") {
    std::istringstream valid("lo 00000000 0100007f\neth0 00000000 010011AC\n");
    std::istringstream invalid("eth0 00000000 01010101\neth0 00000000 0201A8C0\n");
    if (privateGateway(valid) != 0xac110001 || privateGateway(invalid))
      return 1;
    if (!allowed(0xac110001, 0xac110001) || !allowed(0xac110000, 0xac110001) ||
        allowed(0xac110002, 0xac110001) || allowed(0, 0))
      return 1;
    sockaddr_in local{};
    if (!resolve("127.0.0.1", 445, local) || ntohl(local.sin_addr.s_addr) != INADDR_LOOPBACK ||
        ntohs(local.sin_port) != 445)
      return 1;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
      return 1;
    Buffer b;
    char data[3] = {};
    if (write(pair[0], "abc", 3) != 3 || !b.readFrom(pair[1]) || !b.sendTo(pair[1]) ||
        !b.empty() || read(pair[0], data, 3) != 3 || std::string(data, 3) != "abc")
      return 1;
    close(pair[0]);
    close(pair[1]);
    return 0;
  }

  std::ifstream routes("/proc/net/route");
  const auto gateway = privateGateway(routes);
  char hostname[256] = {};
  sockaddr_in local{}, remote{};
  if (argc != 1 || getuid() == 0 || !gateway || gethostname(hostname, sizeof(hostname)) ||
      !resolve(hostname, 445, local) || !resolve("host.docker.internal", 1445, remote))
    return 1;
  int listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr *>(&local), sizeof(local)) ||
      listen(listener, 64))
    return 1;
  std::puts("ScopeFS network ready");
  std::fflush(stdout);

  std::array<std::unique_ptr<Session>, limit> slots{};
  std::array<pollfd, 1 + 2 * limit> events{};
  events[0] = {listener, POLLIN, 0};
  for (;;) {
    for (size_t i = 0; i < slots.size(); ++i) {
      auto *pair = &events[1 + 2 * i];
      if (slots[i])
        slots[i]->prepare(pair);
      else
        pair[0].fd = pair[1].fd = -1;
    }
    if (poll(events.data(), events.size(), 250) < 0) {
      if (errno == EINTR)
        continue;
      return 1;
    }
    for (size_t i = 0; i < slots.size(); ++i)
      if (slots[i] && !slots[i]->pump(&events[1 + 2 * i]))
        slots[i].reset();
    if (!(events[0].revents & POLLIN))
      continue;
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    int fd = accept4(listener, reinterpret_cast<sockaddr *>(&peer), &len, SOCK_NONBLOCK);
    if (fd < 0)
      continue;
    auto ip = ntohl(peer.sin_addr.s_addr);
    if (allowed(ip, gateway)) {
      for (auto &slot : slots) {
        if (!slot) {
          auto session = std::make_unique<Session>(fd);
          if (session->begin(remote))
            slot = std::move(session);
          fd = -1;
          break;
        }
      }
    }
    if (fd >= 0)
      close(fd);
  }
}
