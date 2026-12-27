#include "settings.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#ifndef _WIN32
#include <unistd.h>
#endif
namespace lbx {
json Settings::toJson() const {
    return {{"version", 1},
            {"configured", configured},
            {"qr", qr},
            {"qr_position", qrPosition},
            {"autostart", autoStart},
            {"speech", speech},
            {"dodo", dodo},
            {"prepared_pack", preparedPack},
            {"language", language},
            {"host", host},
            {"http_port", httpPort},
            {"tls_port", tlsPort},
            {"game", game},
            {"game_args", gameArgs}};
}
Settings Settings::fromJson(const json &value) {
    if (!value.is_object() || value.value("version", 1) != 1)
        throw std::runtime_error("Unsupported LocalBox save format");
    Settings s;
    s.configured = value.value("configured", false);
    s.qr = value.value("qr", true);
    s.qrPosition = value.value("qr_position", s.qrPosition);
    s.autoStart = value.value("autostart", true);
    s.speech = value.value("speech", false);
    s.dodo = value.value("dodo", false);
    s.preparedPack = value.value("prepared_pack", 0);
    s.language = value.value("language", value.value("client", std::string{}) == "client" ? "en" : "ru");
    s.host = value.value("host", "");
    s.game = value.value("game", "");
    s.httpPort = value.value("http_port", 8080);
    s.tlsPort = value.value("tls_port", 8443);
    s.gameArgs = value.value("game_args", std::vector<std::string>{});
    s.validate();
    return s;
}
int gamePack(const fs::path &gameDir) {
    const auto games = gameDir / "games";
    if (fs::is_directory(games / "NopusOpus") || fs::is_directory(games / "RiskyText"))
        return 10;
    if (fs::is_directory(games / "RapBattle"))
        return 5;
    auto name = gameDir.filename().u8string();
    static const std::regex pack(R"(^(?:the[ _-]+)?jackbox[ _-]+(?:party[ _-]+)?pack(?:[ _-]*([0-9]{1,2}))?$)",
                                 std::regex::icase);
    std::smatch match;
    if (!std::regex_match(name, match, pack)) {
        const auto manifest = gameDir / "gameManifest.json";
        if (!fs::is_regular_file(manifest) || fs::file_size(manifest) > 1024 * 1024)
            return 0;
        const auto info = json::parse(readText(manifest), nullptr, false, true);
        if (!info.is_object() || !info.contains("gameName") || !info["gameName"].is_string())
            return 0;
        name = info["gameName"].get<std::string>();
        if (!std::regex_match(name, match, pack))
            return 0;
    }
    return match[1].matched ? std::stoi(match[1]) : 1;
}
std::string installedSteamAppId(const fs::path &gameDir) {
    const auto common = gameDir.parent_path();
    const auto steamapps = common.parent_path();
    if (common.filename() != "common" || steamapps.filename() != "steamapps")
        return {};
    static const std::regex manifestName(R"(appmanifest_([1-9][0-9]{0,9})\.acf)");
    static const std::regex entryId(R"re("appid"\s*"([1-9][0-9]{0,9})")re");
    static const std::regex installDir(R"re("installdir"\s*"([^"\r\n]{1,512})")re");
    std::error_code error;
    const auto end = fs::directory_iterator();
    for (auto item = fs::directory_iterator(steamapps, error); !error && item != end; item.increment(error)) {
        const auto name = item->path().filename().u8string();
        std::smatch filename;
        if (!std::regex_match(name, filename, manifestName))
            continue;
        std::error_code fileError;
        if (!item->is_regular_file(fileError) || item->file_size(fileError) > 1024 * 1024 || fileError)
            continue;
        std::ifstream input(item->path(), std::ios::binary);
        const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        std::smatch folder, id;
        if (std::regex_search(source, folder, installDir) && filePath(folder[1].str()) == gameDir.filename() &&
            std::regex_search(source, id, entryId) && id[1].str() == filename[1].str())
            return id[1].str();
    }
    return {};
}
Settings Settings::load(const fs::path &directory) {
    auto path = directory / "settings.json";
    if (!fs::exists(path))
        return {};
    auto content = readText(path);
    if (content.rfind("\xef\xbb\xbf", 0) == 0)
        content.erase(0, 3);
    return fromJson(json::parse(content));
}
void Settings::save(const fs::path &directory) const {
    validate();
    writeText(directory / "settings.json", toJson().dump(2) + "\n", true);
}
void Settings::validate() const {
    if (httpPort < 1024 || httpPort > 65535 || tlsPort < 1024 || tlsPort > 65535 || httpPort == tlsPort)
        throw std::runtime_error("Choose two different ports between 1024 and 65535");
    if (language != "ru" && language != "en")
        throw std::runtime_error("Язык контроллера должен быть ru или en");
    if (qrPosition != "top-left" && qrPosition != "top-right" && qrPosition != "bottom-left" &&
        qrPosition != "bottom-right")
        throw std::runtime_error("Unknown QR corner");
    if (!host.empty() &&
        (host.size() > 253 || host.front() == '-' ||
         host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") !=
             std::string::npos))
        throw std::runtime_error("Enter an IP address or hostname without a port or scheme");
    if (game.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid game filename");
    for (const auto &arg : gameArgs)
        if (arg.find('\0') != std::string::npos)
            throw std::runtime_error("Invalid game argument");
}
std::vector<std::string> discoverGames(const fs::path &directory, const fs::path &self) {
    std::vector<std::pair<int, std::string>> found;
    if (!fs::is_directory(directory))
        return {};
    for (const auto &entry : fs::directory_iterator(directory)) {
        if (entry.is_symlink() || fs::equivalent(entry.path(), self))
            continue;
        auto name = entry.path().filename().u8string();
        auto lowerName = name;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        if (lowerName.rfind("localbox", 0) == 0 || lowerName.find("unins") != std::string::npos ||
            lowerName.find("crash") != std::string::npos || lowerName.find("unitycrash") != std::string::npos)
            continue;
        bool executable = false;
#ifdef _WIN32
        executable = entry.is_regular_file() && entry.path().extension() == ".exe";
#elif defined(__APPLE__)
        executable = (entry.is_directory() && entry.path().extension() == ".app") ||
                     (entry.is_regular_file() && access(entry.path().c_str(), X_OK) == 0 &&
                      entry.path().extension().empty());
#else
        executable = entry.is_regular_file() &&
                     (entry.path().extension() == ".exe" ||
                      (access(entry.path().c_str(), X_OK) == 0 && entry.path().extension() != ".sh"));
#endif
        if (executable)
            found.push_back({lowerName.find("jackbox") != std::string::npos ? 0 : 1, name});
    }
    std::sort(found.begin(), found.end());
    std::vector<std::string> result;
    for (const auto &item : found)
        result.push_back(item.second);
    return result;
}
std::vector<std::string> gameCommand(const Settings &s, const fs::path &gameDir,
                                     const std::vector<std::string> &steam) {
    if (!steam.empty())
        return steam;
    if (s.game.empty())
        throw std::runtime_error(
            "Select a game executable, or launch LocalBox through Steam with --steam %command%");
    auto path = filePath(s.game);
    if (path.is_relative())
        path = gameDir / path;
#ifdef __APPLE__
    if (path.extension() == ".app") {
        auto mac = path / "Contents/MacOS";
        std::vector<fs::path> executables;
        if (fs::is_directory(mac))
            for (const auto &entry : fs::directory_iterator(mac))
                if (entry.is_regular_file() && access(entry.path().c_str(), X_OK) == 0)
                    executables.push_back(entry.path());
        if (executables.size() != 1)
            throw std::runtime_error("Choose the game's Contents/MacOS executable explicitly");
        path = executables.front();
    }
#endif
    if (!fs::is_regular_file(path))
        throw std::runtime_error("Game executable is missing: " + path.u8string());
    std::vector<std::string> command{fs::absolute(path).u8string()};
    command.insert(command.end(), s.gameArgs.begin(), s.gameArgs.end());
    return command;
}
std::string childCaPath(const fs::path &path, const std::vector<std::string> &command) {
    auto result = fs::absolute(path).u8string();
#ifndef _WIN32
    for (auto argument : command) {
        std::transform(argument.begin(), argument.end(), argument.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        if (argument.size() > 4 && argument.substr(argument.size() - 4) == ".exe") {
            result = "Z:" + result;
            break;
        }
    }
#endif
    return result;
}
std::string gameCaOption(const fs::path &path, const fs::path &gameDir, const std::vector<std::string> &command) {
#if defined(__linux__)
    // The native Steam Launcher.sh in older packs expands $@ without quotes.
    // Its game process runs from the game directory, so an argument without
    // spaces can refer to the same CA bundle using its relative pathname.
    const auto relative = path.lexically_relative(gameDir).generic_u8string();
    if (!relative.empty() && relative.find_first_of(" \t\r\n*?[") == std::string::npos &&
        std::any_of(command.begin(), command.end(), [](const auto &argument) {
            return filePath(argument).filename() == "Launcher.sh";
        }))
        return relative;
#else
    (void)gameDir;
#endif
    return childCaPath(path, command);
}
} // namespace lbx
