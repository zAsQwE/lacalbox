// LocalBox for Switch — the server: one event loop (poll) over all sockets, HTTP routes,
// WebSocket connections and the engine. Engine state is touched only from the loop thread
// (and from status(), under Engine::mu).
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine.hpp"
#include "controller.hpp"
#include "net.hpp"
#include "static_client.hpp"
#include "tls.hpp"

namespace lbx {

struct ServerOptions {
    std::string bindAddress = "0.0.0.0";
    std::vector<int> httpPorts = {8080};
    // HTTPS/WSS for games on a PC: needs the LocalBox CA (certificate + key) copied from the PC.
    std::vector<int> tlsPorts = {8443};
    std::string caCert, caKey;                // localbox-ca.pem, localbox-ca-key.pem
    std::string certDir;                      // where this device's own certificate is kept
    std::string serverUrl;                    // address games and phones use; "" = this device's LAN address
    std::string clientDir;                    // selected web client (client or client-ru)
    std::string controllerLanguage;          // empty for legacy serving on Switch
    std::vector<std::string> clientFallbacks; // other clients for missing files ("" = next to clientDir)
    std::string storageDir = "storage";
    std::string gamesJson; // contents of games.json (appId <-> appTag, player limits)
    // Size limits; a background module with a few megabytes of memory sets smaller ones.
    size_t maxBody = 12 * 1024 * 1024;    // HTTP request body (gallery uploads of old games)
    size_t maxMessage = 16 * 1024 * 1024; // one WebSocket message
    size_t maxQueued = 32 * 1024 * 1024;  // unsent data per client before it is dropped
    size_t maxConnections = 256;          // open connections; more are refused at once
    int httpIdleSeconds = 60;             // plain HTTP keep-alive kept this long without requests
    std::function<bool(const Request &, Response &)> extraRoute;
    std::function<bool(const std::string &, const std::string &)> speech;
    std::function<Socket(std::string &)> openLocalGameTls;
    int blobcastTlsPort = 0;
    Logger log = [](const std::string &) {};
};

struct Connection;

class Server {
  public:
    ~Server();
    // Binds what it can; false only if no port at all could be opened.
    bool start(const ServerOptions &options, std::string &error);
    void stop();
    bool running() const {
        return running_;
    }
    bool secure() const {
        return !tlsPorts_.empty();
    }
    bool hasTlsPort(int port) const;
    bool hasLocalGameTls() const {
        return localGameTls_ != invalidSocket;
    }
    bool hasBlobcastTls() const {
        return blobcastTls_ != invalidSocket;
    }
    const std::vector<int> &ports() const {
        return boundPorts_;
    }
    std::string serverUrl() const {
        return engine_.serverUrl;
    }
    json status();

  private:
    void loop();
    void accept(Socket listener);
    void readFrom(const std::shared_ptr<Connection> &c);
    void process(const std::shared_ptr<Connection> &c);
    void handleRequest(const std::shared_ptr<Connection> &c, Request &request);
    void upgrade(const std::shared_ptr<Connection> &c, const Request &request);
    void handleFrames(const std::shared_ptr<Connection> &c);
    void flush(const std::shared_ptr<Connection> &c);
    void drop(const std::shared_ptr<Connection> &c);
    void tlsFailed(const std::shared_ptr<Connection> &c);
    void connectionFailed(const std::shared_ptr<Connection> &c, const char *reason);
    void startTls();
    Response route(const Request &request);
    bool controllerApi(const Request &request, Response &response);
    Response generateSpeech(const Request &request);

    ServerOptions options_;
    Engine engine_;
    ClientFiles client_;
    Controller controller_;
    std::vector<Socket> listeners_;
    std::vector<int> boundPorts_;
    std::vector<Socket> tlsListeners_;
    Socket localGameTls_ = invalidSocket;
    Socket blobcastTls_ = invalidSocket;
    std::vector<int> tlsPorts_;
    std::unique_ptr<TlsServer> tls_;
    std::map<std::string, Clock::time_point> tlsErrors_;
    std::map<Socket, std::shared_ptr<Connection>> connections_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace lbx
