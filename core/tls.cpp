#include "tls.hpp"
#include "files.hpp"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <sstream>
#include <stdexcept>

namespace lbx {
namespace {
std::string describe(int code) {
    char value[256]{};
    mbedtls_strerror(code, value, sizeof(value));
    return value;
}
void checked(int code) {
    if (code != 0)
        throw std::runtime_error(describe(code));
}
struct Random {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    Random() {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        const char *label = "localboxcpp";
        int rc = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                       reinterpret_cast<const unsigned char *>(label), std::strlen(label));
        if (rc) {
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&entropy);
            checked(rc);
        }
    }
    ~Random() {
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
    }
};
struct Key {
    mbedtls_pk_context value;
    Key() {
        mbedtls_pk_init(&value);
    }
    ~Key() {
        mbedtls_pk_free(&value);
    }
    void load(const std::string &pem, Random &random) {
        checked(mbedtls_pk_parse_key(&value, reinterpret_cast<const unsigned char *>(pem.c_str()),
                                     pem.size() + 1, nullptr, 0, mbedtls_ctr_drbg_random, &random.drbg));
    }
    void generate(Random &random) {
        checked(mbedtls_pk_setup(&value, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)));
        checked(
            mbedtls_rsa_gen_key(mbedtls_pk_rsa(value), mbedtls_ctr_drbg_random, &random.drbg, 3072, 65537));
    }
    std::string pem() {
        unsigned char out[8192]{};
        checked(mbedtls_pk_write_key_pem(&value, out, sizeof(out)));
        return reinterpret_cast<char *>(out);
    }
};
struct Certificate {
    mbedtls_x509_crt value;
    Certificate() {
        mbedtls_x509_crt_init(&value);
    }
    ~Certificate() {
        mbedtls_x509_crt_free(&value);
    }
    void load(const std::string &pem) {
        checked(mbedtls_x509_crt_parse(&value, reinterpret_cast<const unsigned char *>(pem.c_str()),
                                       pem.size() + 1));
    }
};
std::string utc(time_t seconds) {
    std::tm value{};
#ifdef _WIN32
    gmtime_s(&value, &seconds);
#else
    gmtime_r(&seconds, &value);
#endif
    char out[16]{};
    std::strftime(out, sizeof(out), "%Y%m%d%H%M%S", &value);
    return out;
}
std::string der(unsigned char tag, const std::string &value) {
    std::string out(1, char(tag));
    if (value.size() < 128)
        out += char(value.size());
    else if (value.size() < 256) {
        out += char(0x81);
        out += char(value.size());
    } else {
        out += char(0x82);
        out += char(value.size() >> 8);
        out += char(value.size());
    }
    return out + value;
}
std::string makeCertificate(Key &key, Key &issuer, const std::string &subject, const std::string &issuerName,
                            bool root, const std::string &host, Random &random) {
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    try {
        auto serial = randomBytes(16);
        serial[0] &= 0x7f;
        serial[0] |= 1;
        mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&crt, &key.value);
        mbedtls_x509write_crt_set_issuer_key(&crt, &issuer.value);
        checked(mbedtls_x509write_crt_set_subject_name(&crt, subject.c_str()));
        checked(mbedtls_x509write_crt_set_issuer_name(&crt, issuerName.c_str()));
        checked(mbedtls_x509write_crt_set_serial_raw(&crt, serial.data(), serial.size()));
        auto now = std::time(nullptr);
        checked(mbedtls_x509write_crt_set_validity(&crt, utc(now - 3600).c_str(),
                                                   utc(now + (root ? 3650LL : 365LL) * 86400).c_str()));
        checked(mbedtls_x509write_crt_set_basic_constraints(&crt, root ? 1 : 0, root ? 0 : -1));
        checked(mbedtls_x509write_crt_set_key_usage(
            &crt, root ? MBEDTLS_X509_KU_KEY_CERT_SIGN | MBEDTLS_X509_KU_CRL_SIGN
                       : MBEDTLS_X509_KU_DIGITAL_SIGNATURE | MBEDTLS_X509_KU_KEY_ENCIPHERMENT));
        checked(mbedtls_x509write_crt_set_subject_key_identifier(&crt));
        checked(mbedtls_x509write_crt_set_authority_key_identifier(&crt));
        if (!root) {
            // Only our local server names, never third-party service hostnames.
            std::string names = der(0x82, "localhost");
            in_addr ip{};
            if (inet_pton(AF_INET, host.c_str(), &ip) == 1)
                names += der(0x87, std::string(reinterpret_cast<char *>(&ip), 4));
            else if (host != "localhost")
                names += der(0x82, host);
            if (host != "127.0.0.1") {
                inet_pton(AF_INET, "127.0.0.1", &ip);
                names += der(0x87, std::string(reinterpret_cast<char *>(&ip), 4));
            }
            auto san = der(0x30, names);
            auto usage = der(0x30, der(0x06, std::string("\x2b\x06\x01\x05\x05\x07\x03\x01", 8)));
            checked(mbedtls_x509write_crt_set_extension(
                &crt, MBEDTLS_OID_SUBJECT_ALT_NAME, MBEDTLS_OID_SIZE(MBEDTLS_OID_SUBJECT_ALT_NAME), 0,
                reinterpret_cast<const unsigned char *>(san.data()), san.size()));
            checked(mbedtls_x509write_crt_set_extension(
                &crt, MBEDTLS_OID_EXTENDED_KEY_USAGE, MBEDTLS_OID_SIZE(MBEDTLS_OID_EXTENDED_KEY_USAGE), 0,
                reinterpret_cast<const unsigned char *>(usage.data()), usage.size()));
        }
        unsigned char pem[16384]{};
        checked(mbedtls_x509write_crt_pem(&crt, pem, sizeof(pem), mbedtls_ctr_drbg_random, &random.drbg));
        std::string result = reinterpret_cast<char *>(pem);
        mbedtls_x509write_crt_free(&crt);
        return result;
    } catch (...) {
        mbedtls_x509write_crt_free(&crt);
        throw;
    }
}
int socketSend(void *context, const unsigned char *value, size_t size) {
    long n = transmit(*static_cast<Socket *>(context), value, size);
    if (n >= 0)
        return static_cast<int>(n);
    return socketWouldBlock() || socketInterrupted() ? MBEDTLS_ERR_SSL_WANT_WRITE
                                                     : MBEDTLS_ERR_NET_SEND_FAILED;
}
int socketRead(void *context, unsigned char *value, size_t size) {
    long n = receive(*static_cast<Socket *>(context), value, size);
    if (n >= 0)
        return static_cast<int>(n);
    return socketWouldBlock() || socketInterrupted() ? MBEDTLS_ERR_SSL_WANT_READ
                                                     : MBEDTLS_ERR_NET_RECV_FAILED;
}
} // namespace
std::vector<unsigned char> randomBytes(size_t count) {
    thread_local Random random;
    std::vector<unsigned char> bytes(count);
    for (size_t offset = 0; offset < count;) {
        size_t size = std::min(count - offset, size_t(256));
        checked(mbedtls_ctr_drbg_random(&random.drbg, bytes.data() + offset, size));
        offset += size;
    }
    return bytes;
}
std::string randomToken(size_t count) {
    static const char *digits = "0123456789abcdef";
    std::string out;
    for (auto b : randomBytes(count)) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}
bool ensureCertificateAuthority(const std::string &certFile, const std::string &keyFile, std::string &error) {
    try {
        bool cert = fs::exists(filePath(certFile)), key = fs::exists(filePath(keyFile));
        Random random;
        if (cert || key) {
            if (!cert || !key)
                throw std::runtime_error("Incomplete CA save; restore both ca.pem and ca-key.pem");
            Certificate ca;
            ca.load(readText(filePath(certFile)));
            Key privateKey;
            privateKey.load(readText(filePath(keyFile)), random);
            checked(mbedtls_pk_check_pair(&ca.value.pk, &privateKey.value, mbedtls_ctr_drbg_random,
                                          &random.drbg));
            if (!mbedtls_x509_crt_get_ca_istrue(&ca.value) || mbedtls_x509_time_is_past(&ca.value.valid_to))
                throw std::runtime_error("Saved CA is not a valid, unexpired certificate authority");
            return true;
        }
        Key privateKey;
        privateKey.generate(random);
        auto pem = makeCertificate(privateKey, privateKey, "O=LocalBox,CN=LocalBox Portable CA",
                                   "O=LocalBox,CN=LocalBox Portable CA", true, "", random);
        fs::create_directories(filePath(certFile).parent_path());
        writeText(filePath(keyFile), privateKey.pem(), true);
        writeText(filePath(certFile), pem);
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool ensureServerCertificate(const std::string &caFile, const std::string &caKeyFile, const std::string &dir,
                             const std::string &hostWithPort, std::string &certFile, std::string &keyFile,
                             std::string &error) {
    try {
        auto host = hostWithPort.substr(0, hostWithPort.find(':'));
        Random random;
        Certificate ca;
        auto caPem = readText(filePath(caFile));
        ca.load(caPem);
        Key issuer;
        issuer.load(readText(filePath(caKeyFile)), random);
        checked(mbedtls_pk_check_pair(&ca.value.pk, &issuer.value, mbedtls_ctr_drbg_random, &random.drbg));
        fs::create_directories(filePath(dir));
        certFile = dir + "/server.pem";
        keyFile = dir + "/server-key.pem";
        if (fs::exists(filePath(certFile)) && fs::exists(filePath(keyFile)))
            try {
                Certificate existing;
                existing.load(readText(filePath(certFile)));
                Key key;
                key.load(readText(filePath(keyFile)), random);
                uint32_t flags = 0;
                checked(mbedtls_pk_check_pair(&existing.value.pk, &key.value, mbedtls_ctr_drbg_random,
                                              &random.drbg));
                checked(mbedtls_x509_crt_verify(&existing.value, &ca.value, nullptr, host.c_str(), &flags,
                                                nullptr, nullptr));
                auto future = std::time(nullptr) + 30LL * 86400;
                auto until = utc(future);
                const auto &end = existing.value.valid_to;
                std::ostringstream expiry;
                expiry << std::setfill('0') << std::setw(4) << end.year << std::setw(2) << end.mon
                       << std::setw(2) << end.day << std::setw(2) << end.hour << std::setw(2) << end.min
                       << std::setw(2) << end.sec;
                if (expiry.str() > until)
                    return true;
            } catch (const std::exception &) { /* Renew a leaf for a changed LAN address or nearing expiry. */
            }
        Key key;
        key.generate(random);
        char name[512]{};
        if (mbedtls_x509_dn_gets(name, sizeof(name), &ca.value.subject) < 0)
            throw std::runtime_error("Invalid CA name");
        auto certificate = makeCertificate(key, issuer, "O=LocalBox,CN=" + host, name, false, host, random);
        writeText(filePath(keyFile), key.pem(), true);
        writeText(filePath(certFile), certificate + caPem);
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
struct TlsServer::Impl {
    Random random;
    Certificate cert;
    Key key;
    mbedtls_ssl_config config;
    Impl() {
        mbedtls_ssl_config_init(&config);
    }
    ~Impl() {
        mbedtls_ssl_config_free(&config);
    }
};
struct TlsSession::Impl {
    mbedtls_ssl_context ssl;
    Socket fd = invalidSocket;
    Impl() {
        mbedtls_ssl_init(&ssl);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
    }
};
TlsServer::TlsServer() : impl_(std::make_unique<Impl>()) {}
TlsServer::~TlsServer() = default;
TlsSession::~TlsSession() = default;
bool TlsServer::load(const std::string &cert, const std::string &key, std::string &error) {
    try {
        impl_->cert.load(readText(filePath(cert)));
        impl_->key.load(readText(filePath(key)), impl_->random);
        checked(mbedtls_pk_check_pair(&impl_->cert.value.pk, &impl_->key.value, mbedtls_ctr_drbg_random,
                                      &impl_->random.drbg));
        checked(mbedtls_ssl_config_defaults(&impl_->config, MBEDTLS_SSL_IS_SERVER,
                                            MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT));
        mbedtls_ssl_conf_min_tls_version(&impl_->config, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_rng(&impl_->config, mbedtls_ctr_drbg_random, &impl_->random.drbg);
        checked(mbedtls_ssl_conf_own_cert(&impl_->config, &impl_->cert.value, &impl_->key.value));
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
std::unique_ptr<TlsSession> TlsServer::accept(Socket fd) {
    auto session = std::unique_ptr<TlsSession>(new TlsSession);
    session->impl_ = std::make_unique<TlsSession::Impl>();
    session->impl_->fd = fd;
    if (mbedtls_ssl_setup(&session->impl_->ssl, &impl_->config))
        return nullptr;
    mbedtls_ssl_set_bio(&session->impl_->ssl, &session->impl_->fd, socketSend, socketRead, nullptr);
    return session;
}
int TlsSession::handshake() {
    int rc = mbedtls_ssl_handshake(&impl_->ssl);
    wantWrite_ = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    if (!rc) {
        done_ = true;
        return 1;
    }
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || wantWrite_)
        return 0;
    lastError = describe(rc);
    return -1;
}
long TlsSession::read(char *out, size_t count) {
    int rc = mbedtls_ssl_read(&impl_->ssl, reinterpret_cast<unsigned char *>(out), count);
    wantWrite_ = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    if (rc > 0)
        return rc;
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || wantWrite_)
        return 0;
    if (rc)
        lastError = describe(rc);
    return -1;
}
long TlsSession::write(const char *data, size_t count) {
    int rc = mbedtls_ssl_write(&impl_->ssl, reinterpret_cast<const unsigned char *>(data),
                               std::min(count, size_t(16384)));
    wantWrite_ = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    if (rc > 0)
        return rc;
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || wantWrite_)
        return 0;
    lastError = describe(rc);
    return -1;
}
size_t TlsSession::buffered() const {
    return mbedtls_ssl_get_bytes_avail(&impl_->ssl);
}
struct HttpsConnection::Impl {
    Random random;
    Certificate roots;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    Socket fd = invalidSocket;
    Impl() {
        mbedtls_ssl_config_init(&config);
        mbedtls_ssl_init(&ssl);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
        closeSocket(fd);
    }
};
HttpsConnection::HttpsConnection(const std::string &host, int port, const std::string &roots)
    : impl_(std::make_unique<Impl>()) {
    impl_->roots.load(roots);
    checked(mbedtls_ssl_config_defaults(&impl_->config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT));
    mbedtls_ssl_conf_min_tls_version(&impl_->config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&impl_->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&impl_->config, &impl_->roots.value, nullptr);
    mbedtls_ssl_conf_rng(&impl_->config, mbedtls_ctr_drbg_random, &impl_->random.drbg);
    checked(mbedtls_ssl_setup(&impl_->ssl, &impl_->config));
    checked(mbedtls_ssl_set_hostname(&impl_->ssl, host.c_str()));
    impl_->fd = connectTo(host, port);
    mbedtls_ssl_set_bio(&impl_->ssl, &impl_->fd, socketSend, socketRead, nullptr);
    checked(mbedtls_ssl_handshake(&impl_->ssl));
    if (mbedtls_ssl_get_verify_result(&impl_->ssl))
        throw std::runtime_error("HTTPS certificate verification failed");
}
HttpsConnection::~HttpsConnection() = default;
size_t HttpsConnection::read(char *data, size_t size) {
    int rc = mbedtls_ssl_read(&impl_->ssl, reinterpret_cast<unsigned char *>(data), size);
    if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
        return 0;
    checked(rc < 0 ? rc : 0);
    return static_cast<size_t>(rc);
}
void HttpsConnection::write(const std::string &data) {
    size_t offset = 0;
    while (offset < data.size()) {
        int rc = mbedtls_ssl_write(&impl_->ssl, reinterpret_cast<const unsigned char *>(data.data() + offset),
                                   std::min(data.size() - offset, size_t(16384)));
        checked(rc < 0 ? rc : 0);
        if (rc == 0)
            throw std::runtime_error("HTTPS connection closed");
        offset += static_cast<size_t>(rc);
    }
}
} // namespace lbx
