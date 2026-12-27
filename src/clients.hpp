#pragma once
#include "download.hpp"
namespace lbx {
bool clientReady(const fs::path &directory);
void importClient(const fs::path &source, const fs::path &data, DownloadState &state);
void downloadClient(const fs::path &data, DownloadState &state);
bool safeArchivePath(const std::string &name);
} // namespace lbx
