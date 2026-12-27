#pragma once
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace lbx {
namespace fs = std::filesystem;
inline fs::path filePath(const std::string &value) {
    return fs::u8path(value);
}
inline FILE *openFile(const char *path, const char *mode) {
#ifdef _WIN32
    std::wstring wideMode;
    for (const char *p = mode; *p; ++p)
        wideMode += wchar_t(*p);
    return _wfopen(filePath(path).c_str(), wideMode.c_str());
#else
    return std::fopen(path, mode);
#endif
}
inline void createDirectories(const std::string &path) {
    fs::create_directories(filePath(path));
}
struct FileInfo {
    bool regular = false;
    long long size = 0;
};
inline bool fileInfo(const std::string &path, FileInfo &info) {
    std::error_code error;
    auto p = filePath(path);
    auto state = fs::status(p, error);
    if (error || !fs::exists(state))
        return false;
    info.regular = fs::is_regular_file(state);
    info.size = info.regular ? static_cast<long long>(fs::file_size(p, error)) : 0;
    return !error;
}
inline std::string readText(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read: " + path.u8string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
// Renaming within the same directory leaves the old save intact on a failed write.
void writeText(const fs::path &path, const std::string &value, bool privateFile = false,
               bool preservePermissions = false);
} // namespace lbx
