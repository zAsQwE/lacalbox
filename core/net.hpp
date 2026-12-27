#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#endif

namespace lbx {
#ifdef _WIN32
using Socket = std::intptr_t;
using SocketLength = int;
#else
using Socket = int;
using SocketLength = socklen_t;
#endif
constexpr Socket invalidSocket = -1;
struct SocketPoll {
    Socket fd;
    short events, revents;
};
void initializeSockets();
Socket listenOn(int port, std::string &error, const std::string &bindAddress = "0.0.0.0");
Socket connectTo(const std::string &host, int port);
int socketPort(Socket socket);
bool setNonBlocking(Socket socket);
void setNoDelay(Socket socket);
void closeSocket(Socket socket);
long receive(Socket socket, void *data, size_t size);
long receivePeek(Socket socket, void *data, size_t size);
long transmit(Socket socket, const void *data, size_t size);
bool socketWouldBlock();
bool socketInterrupted();
std::string socketError();
int pollSockets(SocketPoll *sockets, size_t count, int timeout);
std::string localAddress();
} // namespace lbx
