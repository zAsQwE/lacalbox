#pragma once
#include "files.hpp"
#include <string>
namespace lbx {
bool speechAvailable(const fs::path &data);
bool synthesizeSpeech(const fs::path &data, const std::string &text, const fs::path &output, bool russian);
fs::path installFfmpeg(const fs::path &data);
struct DodoImport {
    size_t samples = 0, backingTracks = 0;
};
DodoImport importDodo(const fs::path &source, const fs::path &data);
fs::path dodoAsset(const fs::path &data, const std::string &requestPath);
}
