#pragma once
#include "net.hpp"
#include <memory>
#include <string>
#include <vector>

namespace lbx {
std::vector<unsigned char> randomBytes(size_t count);
std::string randomToken(size_t count = 24);
bool ensureCertificateAuthority(const std::string &certFile, const std::string &keyFile, std::string &error);
bool ensureServerCertificate(const std::string &caCert, const std::string &caKey, const std::string &dir,
                             const std::string &host, std::string &certFile, std::string &keyFile,
                             std::string &error);
class TlsServer;
class TlsSession {
  public:
    ~TlsSession();
    int handshake();
    long read(char *buffer, size_t size);
    long write(const char *data, size_t size);
    size_t buffered() const;
    bool wantsWrite() const {
        return wantWrite_;
    }
    bool established() const {
        return done_;
    }
    std::string lastError;

  private:
    friend class TlsServer;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool done_ = false, wantWrite_ = false;
};
class TlsServer {
  public:
    TlsServer();
    ~TlsServer();
    bool load(const std::string &certificate, const std::string &key, std::string &error);
    std::unique_ptr<TlsSession> accept(Socket fd);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Outbound downloads always verify both the system CA chain and the hostname.
class HttpsConnection {
  public:
    HttpsConnection(const std::string &host, int port, const std::string &roots);
    ~HttpsConnection();
    size_t read(char *data, size_t count);
    void write(const std::string &data);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace lbx
