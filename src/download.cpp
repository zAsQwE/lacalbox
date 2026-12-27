#include "download.hpp"
#include "http.hpp"
#include "tls.hpp"
#include <algorithm>
#include <limits>
#include <mbedtls/sha256.h>
#include <sstream>
#include <stdexcept>
namespace lbx {
using json = nlohmann::json;
void DownloadState::set(const std::string &value, uint64_t now, uint64_t size) {
    std::lock_guard<std::mutex> lock(mutex);
    message = value;
    current = now;
    total = size;
}
json DownloadState::status() const {
    std::lock_guard<std::mutex> lock(mutex);
    return {{"message", message}, {"current", current}, {"total", total}};
}
struct HttpsUrl {
    std::string host, path;
};
static HttpsUrl parseUrl(const std::string &url) {
    if (url.rfind("https://", 0) != 0 || url.find_first_of("\r\n\t ") != std::string::npos)
        throw std::runtime_error("Only HTTPS download URLs are accepted");
    auto slash = url.find('/', 8);
    auto host = lower(url.substr(8, slash == std::string::npos ? std::string::npos : slash - 8));
    if (host.empty() || host.find_first_of("@:?#\\") != std::string::npos)
        throw std::runtime_error("Invalid HTTPS download host");
    return {host, slash == std::string::npos ? "/" : url.substr(slash)};
}
bool allowedDownloadUrl(const std::string &url) {
    try {
        auto u = parseUrl(url);
        return u.host == "github.com" || u.host == "api.github.com" || u.host == "codeload.github.com" ||
               u.host == "release-assets.githubusercontent.com" || u.host == "objects.githubusercontent.com";
    } catch (...) {
        return false;
    }
}
class Reader {
    HttpsConnection &connection;
    std::string buffer;

  public:
    explicit Reader(HttpsConnection &c) : connection(c) {}
    std::string line() {
        for (;;) {
            auto end = buffer.find("\r\n");
            if (end != std::string::npos) {
                auto line = buffer.substr(0, end);
                buffer.erase(0, end + 2);
                return line;
            }
            if (buffer.size() > 65536)
                throw std::runtime_error("HTTPS header too large");
            char bytes[16384];
            auto count = connection.read(bytes, sizeof(bytes));
            if (!count)
                throw std::runtime_error("Truncated HTTPS response");
            buffer.append(bytes, count);
        }
    }
    void consume(uint64_t count, const std::function<void(const char *, size_t)> &write) {
        while (count) {
            if (!buffer.empty()) {
                size_t size = static_cast<size_t>(std::min(count, uint64_t(buffer.size())));
                write(buffer.data(), size);
                buffer.erase(0, size);
                count -= size;
                continue;
            }
            char bytes[65536];
            size_t size =
                connection.read(bytes, static_cast<size_t>(std::min(count, uint64_t(sizeof(bytes)))));
            if (!size)
                throw std::runtime_error("Truncated HTTPS download");
            write(bytes, size);
            count -= size;
        }
    }
    void toEnd(const std::function<void(const char *, size_t)> &write) {
        if (!buffer.empty()) {
            write(buffer.data(), buffer.size());
            buffer.clear();
        }
        char bytes[65536];
        while (auto size = connection.read(bytes, sizeof(bytes)))
            write(bytes, size);
    }
};
static uint64_t decimal(const std::string &value, int base = 10) {
    if (value.empty() || value.front() == '-' || value.front() == '+')
        throw std::runtime_error("Invalid download length");
    size_t read = 0;
    uint64_t number = std::stoull(value, &read, base);
    if (read != value.size())
        throw std::runtime_error("Invalid download length");
    return number;
}
static void fetch(std::string url, const std::string &roots, DownloadState &state,
                  const std::function<void(const char *, size_t)> &write) {
    for (int redirect = 0; redirect <= 5; redirect++) {
        if (state.cancel)
            throw std::runtime_error("Download cancelled");
        if (!allowedDownloadUrl(url))
            throw std::runtime_error("Download host is outside the GitHub allowlist");
        auto u = parseUrl(url);
        HttpsConnection connection(u.host, 443, roots);
        connection.write("GET " + u.path + " HTTP/1.1\r\nHost: " + u.host +
                         "\r\nUser-Agent: LocalBoxCPP/0.1\r\nAccept: "
                         "application/vnd.github+json\r\nConnection: close\r\n\r\n");
        Reader input(connection);
        auto status = input.line();
        std::istringstream first(status);
        std::string version;
        int code = 0;
        first >> version >> code;
        if (version.rfind("HTTP/", 0) != 0)
            throw std::runtime_error("Invalid HTTPS status");
        std::map<std::string, std::string> headers;
        size_t headerBytes = status.size();
        for (;;) {
            auto line = input.line();
            headerBytes += line.size();
            if (headerBytes > 65536)
                throw std::runtime_error("HTTPS headers exceed limit");
            if (line.empty())
                break;
            auto colon = line.find(':');
            if (colon == std::string::npos)
                throw std::runtime_error("Invalid HTTPS header");
            auto value = line.substr(colon + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            headers[lower(line.substr(0, colon))] = value;
        }
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            if (redirect == 5 || !headers.count("location"))
                throw std::runtime_error("Too many download redirects");
            url = headers["location"];
            if (url.rfind("/", 0) == 0 && url.rfind("//", 0) != 0)
                url = "https://" + u.host + url;
            if (!allowedDownloadUrl(url))
                throw std::runtime_error("Unsafe HTTPS redirect");
            continue;
        }
        if (code != 200)
            throw std::runtime_error("GitHub returned HTTP " + std::to_string(code));
        auto checkedWrite = [&](const char *data, size_t count) {
            if (state.cancel)
                throw std::runtime_error("Download cancelled");
            write(data, count);
        };
        if (headers.count("transfer-encoding")) {
            if (lower(headers["transfer-encoding"]) != "chunked")
                throw std::runtime_error("Unsupported transfer encoding");
            for (;;) {
                auto line = input.line();
                auto extension = line.find(';');
                auto size = decimal(line.substr(0, extension), 16);
                if (size > 3ULL * 1024 * 1024 * 1024)
                    throw std::runtime_error("Download chunk too large");
                if (!size) {
                    size_t trailer = 0;
                    while (!(line = input.line()).empty()) {
                        trailer += line.size();
                        if (trailer > 65536)
                            throw std::runtime_error("Response trailers too large");
                    }
                    break;
                }
                input.consume(size, checkedWrite);
                if (!input.line().empty())
                    throw std::runtime_error("Invalid chunk terminator");
            }
        } else if (headers.count("content-length"))
            input.consume(decimal(headers["content-length"]), checkedWrite);
        else
            input.toEnd(checkedWrite);
        return;
    }
    throw std::runtime_error("Download redirect limit");
}
std::string downloadFile(const DownloadPlan &plan, const fs::path &file, const std::string &roots,
                         DownloadState &state) {
    constexpr uint64_t maximum = 3ULL * 1024 * 1024 * 1024;
    if (plan.size > maximum)
        throw std::runtime_error("Client archive exceeds 3 GB");
    fs::create_directories(file.parent_path());
    auto temporary = file;
    temporary += ".part";
    auto available = fs::space(file.parent_path()).available;
    if (available < 128 * 1024 * 1024 || (plan.size && plan.size > available - 128 * 1024 * 1024))
        throw std::runtime_error("Недостаточно места для клиента");
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("Cannot create client archive");
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    uint64_t total = 0;
    try {
        fetch(plan.url, roots, state, [&](const char *bytes, size_t count) {
            if (total + count > maximum || total + count > available - 128 * 1024 * 1024 ||
                (plan.size && total + count > plan.size))
                throw std::runtime_error("Client archive exceeds expected size");
            out.write(bytes, static_cast<std::streamsize>(count));
            if (!out)
                throw std::runtime_error("Cannot write client archive");
            mbedtls_sha256_update(&sha, reinterpret_cast<const unsigned char *>(bytes), count);
            total += count;
            state.set("Скачиваю клиент…", total, plan.size);
        });
        out.close();
        if (!out || (plan.size && total != plan.size))
            throw std::runtime_error("Downloaded archive is incomplete");
        unsigned char digest[32];
        mbedtls_sha256_finish(&sha, digest);
        mbedtls_sha256_free(&sha);
        std::string hex;
        static const char *digits = "0123456789abcdef";
        for (auto b : digest) {
            hex += digits[b >> 4];
            hex += digits[b & 15];
        }
        if (!plan.sha256.empty() && plan.sha256 != hex)
            throw std::runtime_error("SHA-256 архива клиента не совпадает");
        fs::rename(temporary, file);
        return hex;
    } catch (...) {
        mbedtls_sha256_free(&sha);
        out.close();
        std::error_code error;
        fs::remove(temporary, error);
        throw;
    }
}
} // namespace lbx
