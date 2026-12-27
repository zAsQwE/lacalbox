#include "net.hpp"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <mutex>
#include <stdexcept>
#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <unistd.h>
#endif

namespace lbx {
void initializeSockets() {
#ifdef _WIN32
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data))
            throw std::runtime_error("WSAStartup failed");
    });
#endif
}
std::string socketError() {
#ifdef _WIN32
    return "Winsock error " + std::to_string(WSAGetLastError());
#else
    return std::strerror(errno);
#endif
}
bool socketWouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}
bool socketInterrupted() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}
bool setNonBlocking(Socket fd) {
#ifdef _WIN32
    u_long yes = 1;
    return ioctlsocket(fd, FIONBIO, &yes) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}
void closeSocket(Socket fd) {
    if (fd < 0)
        return;
#ifdef _WIN32
    shutdown(fd, SD_BOTH);
    closesocket(fd);
#else
    shutdown(fd, SHUT_RDWR);
    close(fd);
#endif
}
void setNoDelay(Socket fd) {
    int yes = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&yes), sizeof(yes));
}
long receive(Socket fd, void *data, size_t size) {
    return ::recv(fd, static_cast<char *>(data), static_cast<int>(std::min(size, size_t(INT_MAX))), 0);
}
long receivePeek(Socket fd, void *data, size_t size) {
    return ::recv(fd, static_cast<char *>(data), static_cast<int>(std::min(size, size_t(INT_MAX))), MSG_PEEK);
}
long transmit(Socket fd, const void *data, size_t size) {
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    return ::send(fd, static_cast<const char *>(data), static_cast<int>(std::min(size, size_t(INT_MAX))),
                  flags);
}
Socket listenOn(int port, std::string &error, const std::string &bindAddress) {
    initializeSockets();
    Socket fd = static_cast<Socket>(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) {
        error = socketError();
        return invalidSocket;
    }
    int yes = 1;
#ifdef _WIN32
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&yes), sizeof(yes));
#else
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, bindAddress.c_str(), &address.sin_addr) != 1 ||
        bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || listen(fd, 64) != 0 ||
        !setNonBlocking(fd)) {
        error = socketError();
        closeSocket(fd);
        return invalidSocket;
    }
    return fd;
}
int socketPort(Socket fd) {
    sockaddr_in address{};
    SocketLength length = sizeof(address);
    return getsockname(fd, reinterpret_cast<sockaddr *>(&address), &length) == 0 ? ntohs(address.sin_port)
                                                                                 : 0;
}
int pollSockets(SocketPoll *sockets, size_t count, int timeout) {
#ifdef _WIN32
    std::vector<WSAPOLLFD> values;
    for (size_t i = 0; i < count; i++)
        values.push_back({static_cast<SOCKET>(sockets[i].fd), sockets[i].events, 0});
    int result = WSAPoll(values.data(), static_cast<ULONG>(count), timeout);
#else
    std::vector<pollfd> values;
    for (size_t i = 0; i < count; i++)
        values.push_back({sockets[i].fd, sockets[i].events, 0});
    int result = ::poll(values.data(), values.size(), timeout);
#endif
    for (size_t i = 0; i < count; i++)
        sockets[i].revents = values[i].revents;
    return result;
}
Socket connectTo(const std::string &host, int port) {
    initializeSockets();
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo *addresses = nullptr;
    const auto service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &addresses))
        throw std::runtime_error("DNS: " + host);
    Socket result = invalidSocket;
    for (auto p = addresses; p; p = p->ai_next) {
        Socket fd = static_cast<Socket>(socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (fd < 0)
            continue;
#ifdef _WIN32
        DWORD timeout = 30000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
#else
        timeval timeout{30, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
        if (connect(fd, p->ai_addr, static_cast<SocketLength>(p->ai_addrlen)) == 0) {
            result = fd;
            break;
        }
        closeSocket(fd);
    }
    freeaddrinfo(addresses);
    if (result < 0)
        throw std::runtime_error("Connection failed: " + host + ": " + socketError());
    return result;
}
static int rankAddress(std::string name, const std::string &ip) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    for (const char *prefix :
         {"lo", "tun", "tap", "wg", "utun", "docker", "veth", "virbr", "tailscale", "ham"})
        if (name.rfind(prefix, 0) == 0)
            return 99;
    in_addr address{};
    if (inet_pton(AF_INET, ip.c_str(), &address) != 1)
        return 99;
    auto n = ntohl(address.s_addr);
    if ((n >> 24) == 127 || (n >> 16) == 0xa9fe || n == 0)
        return 99;
    bool lan = (n >> 24) == 10 || (n >> 20) == 0xac1 || (n >> 16) == 0xc0a8;
    return lan ? 0 : 50;
}
std::string localAddress() {
    initializeSockets();
    std::string best;
    int rank = 99;
    auto consider = [&](const std::string &name, sockaddr *value) {
        if (!value || value->sa_family != AF_INET)
            return;
        char ip[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(value)->sin_addr, ip, sizeof(ip));
        int next = rankAddress(name, ip);
        if (next < rank) {
            rank = next;
            best = ip;
        }
    };
#ifdef _WIN32
    ULONG size = 16000;
    std::vector<unsigned char> data(size);
    auto adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(data.data());
    auto code = GetAdaptersAddresses(
        AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
        adapters, &size);
    if (code == ERROR_BUFFER_OVERFLOW) {
        data.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(data.data());
        code = GetAdaptersAddresses(AF_INET, 0, nullptr, adapters, &size);
    }
    if (code == NO_ERROR)
        for (auto p = adapters; p; p = p->Next)
            if (p->OperStatus == IfOperStatusUp)
                for (auto a = p->FirstUnicastAddress; a; a = a->Next)
                    consider(p->AdapterName, a->Address.lpSockaddr);
#else
    ifaddrs *list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (auto p = list; p; p = p->ifa_next)
            consider(p->ifa_name, p->ifa_addr);
        freeifaddrs(list);
    }
#endif
    return best.empty() ? "127.0.0.1" : best;
}
} // namespace lbx
