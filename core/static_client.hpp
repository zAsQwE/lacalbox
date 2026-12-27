#pragma once
#include "http.hpp"
#include <string>
#include <vector>
namespace lbx {
std::string contentType(const std::string &path);
class ClientFiles {
  public:
    void setDirectory(const std::string &path) {
        selected_ = path;
    }
    void setFallbacks(const std::vector<std::string> &paths) {
        fallbacks_ = paths;
    }
    void setCacheDirectory(const std::string &) {}
    void setEndpoints(const std::string &http, const std::string &tls) {
        http_ = http;
        tls_ = tls;
    }
    const std::string &directory() const {
        return selected_;
    }
    bool installed() const;
    bool serve(const Request &request, Response &response);

  private:
    std::string selected_, http_, tls_;
    std::vector<std::string> fallbacks_;
};
} // namespace lbx
