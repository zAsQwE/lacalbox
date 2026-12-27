#include "game_port.hpp"
#ifdef __linux__
#include "platform.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif
namespace lbx {
namespace {
#ifdef __linux__
struct Descriptor {
    int fd = -1;
    ~Descriptor() { if (fd >= 0) ::close(fd); }
    int release() { const int result = fd; fd = -1; return result; }
};

bool isLocalTlsListener(int fd) {
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    int listening = 0;
    socklen_t optionSize = sizeof(listening);
    return getsockname(fd, reinterpret_cast<sockaddr *>(&address), &size) == 0 &&
           address.sin_family == AF_INET && address.sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
           ntohs(address.sin_port) == 443 &&
           getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &optionSize) == 0 && listening;
}

bool checkPeer(int fd, uid_t uid) {
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) == 0 && credentials.uid == uid;
}

bool unixAddress(const std::string &path, sockaddr_un &address) {
    if (path.size() >= sizeof(address.sun_path))
        return false;
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return true;
}

int transferListener(int peer, int fd = -1) {
    char marker = 'L';
    iovec data{&marker, 1};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    if (fd >= 0) {
        auto *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(fd));
        std::memcpy(CMSG_DATA(header), &fd, sizeof(fd));
        return sendmsg(peer, &message, MSG_NOSIGNAL) == 1 ? 0 : -1;
    }
    if (recvmsg(peer, &message, MSG_CMSG_CLOEXEC) != 1)
        return -1;
    auto *header = CMSG_FIRSTHDR(&message);
    if (!header || header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS ||
        header->cmsg_len != CMSG_LEN(sizeof(fd)))
        return -1;
    std::memcpy(&fd, CMSG_DATA(header), sizeof(fd));
    return fd;
}

Socket requestLoopbackListener(const fs::path &program, std::string &error) {
    const fs::path pkexec = "/usr/bin/pkexec";
    if (!fs::is_regular_file(pkexec))
        return invalidSocket;
    char base[] = "/tmp/lacalbox-port-XXXXXX";
    if (!mkdtemp(base)) {
        error = std::strerror(errno);
        return invalidSocket;
    }
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignore; fs::remove_all(directory, ignore); }
    } cleanup{base};
    const auto path = (cleanup.directory / "bind.sock").u8string();
    sockaddr_un address{};
    Descriptor request{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    if (request.fd < 0 || !unixAddress(path, address) ||
        bind(request.fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || listen(request.fd, 1) != 0) {
        error = std::strerror(errno);
        return invalidSocket;
    }
    std::cout << "Pack 7 требует HTTPS на 127.0.0.1:443. Подтверди разрешение на открытие этого порта." << std::endl;
    ChildProcess helper;
    helper.start({pkexec.u8string(), program.u8string(), "--bind-local-game-tls", path}, cleanup.directory);
    for (int attempt = 0; attempt < 1200; ++attempt) {
        pollfd waiting{request.fd, POLLIN, 0};
        if (poll(&waiting, 1, 100) > 0) {
            Descriptor peer{accept4(request.fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)};
            if (peer.fd < 0 || !checkPeer(peer.fd, 0))
                continue;
            pollfd ready{peer.fd, POLLIN, 0};
            if (poll(&ready, 1, 2000) <= 0)
                break;
            Descriptor socket{transferListener(peer.fd)};
            if (socket.fd >= 0 && isLocalTlsListener(socket.fd))
                return socket.release();
            break;
        }
        if (!helper.running())
            break;
    }
    error = "не удалось получить разрешение для 127.0.0.1:443";
    return invalidSocket;
}
#endif
}

Socket openLocalGameTls(const fs::path &program, std::string &error) {
#ifdef __linux__
    // Standard socket activation also permits a verified, already bound listener.
    const char *listenPid = std::getenv("LISTEN_PID"), *listenFds = std::getenv("LISTEN_FDS");
    if (listenPid && std::to_string(getpid()) == listenPid && listenFds && std::string(listenFds) == "1" &&
        isLocalTlsListener(3)) {
        const auto fd = fcntl(3, F_DUPFD_CLOEXEC, 4);
        if (fd >= 0 && setNonBlocking(fd)) {
            ::close(3);
            return fd;
        }
        if (fd >= 0)
            ::close(fd);
    }
#else
    (void)program;
#endif
    const auto socket = listenOn(443, error, "127.0.0.1");
#ifdef __linux__
    if (socket < 0 && (error == std::strerror(EACCES) || error == std::strerror(EPERM)))
        return requestLoopbackListener(program, error);
#endif
    return socket;
}

#ifdef __linux__
int bindLocalGameTlsHelper(const std::string &socketPath) {
    const auto path = filePath(socketPath);
    const auto directory = path.parent_path();
    if (geteuid() != 0 || path.filename() != "bind.sock" || directory.parent_path() != "/tmp" ||
        directory.filename().u8string().rfind("lacalbox-port-", 0) != 0)
        return 1;
    const char *caller = std::getenv("PKEXEC_UID");
    struct stat properties{};
    if (!caller || lstat(directory.c_str(), &properties) != 0 || !S_ISDIR(properties.st_mode) ||
        (properties.st_mode & 0777) != 0700 || std::to_string(properties.st_uid) != caller || properties.st_uid == 0)
        return 1;
    sockaddr_un address{};
    Descriptor peer{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    if (peer.fd < 0 || !unixAddress(socketPath, address) ||
        connect(peer.fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
        !checkPeer(peer.fd, properties.st_uid))
        return 1;
    std::string error;
    Descriptor listener{listenOn(443, error, "127.0.0.1")};
    if (listener.fd < 0) {
        std::cerr << "127.0.0.1:443: " << error << '\n';
        return 1;
    }
    return transferListener(peer.fd, listener.fd) == 0 ? 0 : 1;
}
#endif
}
