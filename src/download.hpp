#pragma once
#include "files.hpp"
#include "third_party/json.hpp"
#include <atomic>
#include <functional>
#include <mutex>
namespace lbx {
struct DownloadState {
    std::atomic<bool> cancel{false};
    mutable std::mutex mutex;
    std::string message;
    uint64_t current = 0, total = 0;
    void set(const std::string &value, uint64_t now = 0, uint64_t size = 0);
    nlohmann::json status() const;
};
struct DownloadPlan {
    std::string url, revision, sha256;
    uint64_t size = 0;
};
bool allowedDownloadUrl(const std::string &url);
std::string downloadFile(const DownloadPlan &plan, const fs::path &file, const std::string &roots,
                         DownloadState &state);
} // namespace lbx
