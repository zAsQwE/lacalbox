#pragma once
#include "files.hpp"
#include "http.hpp"
#include "third_party/json.hpp"
#include <map>

namespace lbx {
class Controller {
  public:
    void load(const fs::path &root, const std::string &language);
    bool serve(const Request &request, Response &response) const;
    bool enabled() const { return !language_.empty(); }
    const std::string &language() const { return language_; }
    nlohmann::json variants(const std::string &tag) const;
    nlohmann::json game(const std::string &tag) const;
    nlohmann::json bundle(const std::string &tag, const std::string &id) const;

  private:
    fs::path resolve(const std::string &path, bool russian = false) const;
    void addVariant(const std::string &tag, const std::string &branch, const std::string &language,
                    const nlohmann::json &entry);
    fs::path root_;
    std::string language_;
    nlohmann::json assets_, games_;
    std::map<std::string, nlohmann::json> variants_;
    std::map<std::string, std::string> logos_;
};
} // namespace lbx
