#pragma once
#include "files.hpp"
#include "third_party/json.hpp"
#include <vector>
namespace lbx {
using json = nlohmann::json;
struct Settings {
    bool configured = false, qr = true, autoStart = true;
    bool speech = false, dodo = false;
    int preparedPack = 0;
    std::string qrPosition = "bottom-right", language = "ru", host, game;
    int httpPort = 8080, tlsPort = 8443;
    std::vector<std::string> gameArgs;
    json toJson() const;
    static Settings fromJson(const json &value);
    static Settings load(const fs::path &directory);
    void save(const fs::path &directory) const;
    void validate() const;
};
std::vector<std::string> discoverGames(const fs::path &gameDir, const fs::path &self);
int gamePack(const fs::path &gameDir);
std::string installedSteamAppId(const fs::path &gameDir);
std::vector<std::string> gameCommand(const Settings &settings, const fs::path &gameDir,
                                     const std::vector<std::string> &steamCommand);
std::string childCaPath(const fs::path &path, const std::vector<std::string> &command);
std::string gameCaOption(const fs::path &path, const fs::path &gameDir, const std::vector<std::string> &command);
} // namespace lbx
