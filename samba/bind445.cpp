// The only installed program with CAP_NET_BIND_SERVICE. No config, interpreter,
// subprocesses or arbitrary ports. Return one bound TCP socket to the caller.
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(445);
    if (argc != 2 || getuid() == 0 || inet_pton(AF_INET, argv[1], &addr.sin_addr) != 1)
        return 2;
    unsigned int ip = ntohl(addr.sin_addr.s_addr);
    if (ip != INADDR_LOOPBACK && ip >> 24 != 10 &&
        ip >> 20 != 0xac1 && ip >> 16 != 0xc0a8)
        return 2;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
        bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) || listen(fd, 64)) {
        perror("ScopeFS TCP 445");
        return 1;
    }
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    char marker = 'S';
    iovec io{&marker, 1};
    msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(fd));
    memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    return sendmsg(STDOUT_FILENO, &msg, MSG_NOSIGNAL) == 1 ? 0 : 1;
}
