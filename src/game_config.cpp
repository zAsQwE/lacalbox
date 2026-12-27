#include "game_config.hpp"
#include "third_party/json.hpp"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <regex>
#ifdef __linux__
#include <cstdlib>
#endif
namespace lbx {
namespace {
using json = nlohmann::json;
constexpr auto configName = "jbg.config.jet";
constexpr auto maxConfigSize = 1024 * 1024;

fs::path gameConfigPath(const fs::path &gameDir, const fs::path &relative) {
    if (relative.generic_u8string().find_first_of("\\:") != std::string::npos)
        return {};
    if (relative != configName &&
        (relative.filename() != configName || relative.parent_path().parent_path() != "games" ||
         relative.parent_path().filename() == "." || relative.parent_path().filename() == ".."))
        return {};
    auto path = gameDir;
    for (const auto &part : relative) {
        path /= part;
        if (fs::is_symlink(path))
            return {};
    }
    return fs::is_regular_file(path) && fs::file_size(path) <= maxConfigSize ? path : fs::path{};
}

std::vector<fs::path> gameConfigFiles(const fs::path &gameDir) {
    std::vector<fs::path> paths{configName};
    const auto games = gameDir / "games";
    if (fs::is_directory(games) && !fs::is_symlink(games))
        for (const auto &entry : fs::directory_iterator(games))
            if (entry.is_directory() && !entry.is_symlink())
                paths.push_back(fs::path("games") / entry.path().filename() / configName);
    return paths;
}

std::string withServerUrl(const std::string &source, const std::string &serverUrl) {
    auto expected = json::parse(source, nullptr, false, true);
    if (!expected.is_object())
        return source;
    if (!expected.contains("serverUrl")) {
        expected["serverUrl"] = serverUrl;
        return expected.dump(2) + "\n";
    }
    if (!expected["serverUrl"].is_string() || expected["serverUrl"] == serverUrl)
        return source;
    expected["serverUrl"] = serverUrl;
    const auto value = json(serverUrl).dump();
    // Verify that the changed string is the top-level setting. This preserves
    // comments, formatting and settings in nested objects.
    static const std::regex key(R"re("serverUrl"\s*:\s*("[^"\r\n]{0,1024}"))re");
    const auto end = std::sregex_iterator();
    for (auto match = std::sregex_iterator(source.begin(), source.end(), key); match != end; ++match) {
        auto edited = source;
        edited.replace(match->position(1), match->length(1), value);
        if (json::parse(edited, nullptr, false, true) == expected)
            return edited;
    }
    throw std::runtime_error("Could not identify the serverUrl value in jbg.config.jet");
}

void replaceText(const fs::path &path, const std::string &text, bool backup) {
    auto temporary = path;
    temporary += ".new";
    if (fs::is_symlink(path) || fs::is_symlink(temporary))
        throw std::runtime_error("Cannot replace a symbolic link: " + path.u8string());
    if (fs::is_regular_file(temporary))
        fs::remove(temporary);
    writeText(path, text, backup, !backup);
}
}

GameProtocols gameProtocols(const fs::path &gameDir) {
    GameProtocols protocols;
    for (const auto &relative : gameConfigFiles(gameDir)) {
        const auto path = gameConfigPath(gameDir, relative);
        if (path.empty())
            continue;
        const auto config = json::parse(readText(path), nullptr, false, true);
        if (!config.is_object() || !config.contains("serverUrl") || !config["serverUrl"].is_string())
            continue;
        auto url = config["serverUrl"].get<std::string>();
        std::transform(url.begin(), url.end(), url.begin(), [](unsigned char ch) { return std::tolower(ch); });
        const auto scheme = url.find("://");
        const auto start = scheme == std::string::npos ? 0 : scheme + 3;
        const auto end = url.find_first_of(":/", start);
        const auto host = url.substr(start, end == std::string::npos ? end : end - start);
        if (host == "blobcast.jackboxgames.com" || host == "blobcast-test.jackboxgames.com")
            protocols.blobcast = true;
        if (host == "ecast.jackboxgames.com" || host == "ecast-test.jackboxgames.com")
            protocols.ecast = true;
    }
    return protocols;
}

GameConfigSession::GameConfigSession(const fs::path &gameDir, const fs::path &data)
    : gameDir_(gameDir), backup_(data / "jbg-config-session.json") {
    restore();
}
GameConfigSession::~GameConfigSession() {
    try {
        restore();
    } catch (const std::exception &error) {
        std::cerr << "Восстановление jbg.config.jet: " << error.what() << '\n';
    }
}

size_t GameConfigSession::apply(const std::string &serverUrl) {
    auto backup = json::array();
    for (const auto &relative : gameConfigFiles(gameDir_)) {
        const auto path = gameConfigPath(gameDir_, relative);
        if (path.empty())
            continue;
        const auto original = readText(path);
        const auto patched = withServerUrl(original, serverUrl);
        if (original != patched)
            backup.push_back({{"path", relative.generic_u8string()}, {"original", original}, {"patched", patched}});
    }
    if (backup.empty())
        return 0;
    replaceText(backup_, backup.dump(), true);
    for (const auto &entry : backup) {
        const auto path = gameConfigPath(gameDir_, filePath(entry.at("path").get<std::string>()));
        if (path.empty() || readText(path) != entry.at("original").get<std::string>())
            throw std::runtime_error("Game configuration changed during preparation");
        replaceText(path, entry.at("patched").get<std::string>(), false);
    }
    return backup.size();
}

void GameConfigSession::restore() {
    if (fs::is_symlink(backup_))
        throw std::runtime_error("Game configuration backup is a symbolic link");
    if (!fs::exists(backup_))
        return;
    const auto backup = json::parse(readText(backup_));
    if (!backup.is_array())
        throw std::runtime_error("Invalid game configuration backup");
    for (const auto &entry : backup) {
        const auto path = gameConfigPath(gameDir_, filePath(entry.at("path").get<std::string>()));
        if (!path.empty() && readText(path) == entry.at("patched").get<std::string>())
            replaceText(path, entry.at("original").get<std::string>(), false);
    }
    fs::remove(backup_);
}

void removeServerOverrides(std::vector<std::string> &command) {
    std::vector<std::string> result;
    for (size_t i = 0; i < command.size(); ++i) {
        if (command[i] == "-cafile" && i + 1 < command.size() && command[i + 1].rfind('-', 0) != 0) {
            ++i;
            continue;
        }
        if (command[i] != "-jbg.config") {
            result.push_back(command[i]);
            continue;
        }
        const auto begin = result.size();
        result.push_back(command[i]);
        while (i + 1 < command.size() && command[i + 1].rfind('-', 0) != 0 &&
               command[i + 1].find('=') != std::string::npos) {
            ++i;
            if (command[i].rfind("serverUrl=", 0) != 0)
                result.push_back(command[i]);
        }
        if (result.size() == begin + 1)
            result.pop_back();
    }
    command.swap(result);
}

#ifdef __linux__
namespace {
bool pack3Program(const fs::path &name) {
    return name == "TJPP3_OpenGL" || name == "TJPP3_Vulkan" || name == "Launcher.sh";
}

void linkGameAsset(const fs::path &source, const fs::path &target) {
    if (source.filename() == configName)
        fs::copy_file(source, target);
    else
        fs::create_symlink(source, target);
}
}

Pack3LaunchDirectory::~Pack3LaunchDirectory() {
    if (!directory_.empty()) {
        std::error_code error;
        fs::remove_all(directory_, error);
    }
}

fs::path Pack3LaunchDirectory::prepare(const fs::path &gameDir, const fs::path &data,
                                       std::vector<std::string> &command) {
    const auto games = gameDir / "games";
    const auto upper = games / "TriviaDeath";
    const auto lower = games / "triviadeath";
    if (fs::exists(upper / "triviadeath.swf") || !fs::is_regular_file(lower / "triviadeath.swf"))
        return gameDir;
    const auto program = std::find_if(command.begin(), command.end(), [&](const std::string &argument) {
        const auto candidate = (gameDir / filePath(argument)).lexically_normal();
        return candidate.parent_path() == gameDir && pack3Program(candidate.filename()) && fs::is_regular_file(candidate);
    });
    if (program == command.end())
        return gameDir;

    auto directory = (data / "pack3-XXXXXX").string();
    if (!::mkdtemp(directory.data()))
        throw std::runtime_error("Не удалось создать временную папку запуска Pack 3");
    directory_ = fs::path(directory);
    for (const auto &entry : fs::directory_iterator(gameDir)) {
        const auto name = entry.path().filename();
        if (entry.path() == data || name == "games" || name == "localbox" || name == "lacalbox" ||
            name == "TJPP3-log.txt")
            continue;
        const auto target = directory_ / name;
        // The native executable resolves its own path to find the game assets.
        if (pack3Program(name))
            fs::copy_file(entry.path(), target);
        else
            linkGameAsset(entry.path(), target);
    }
    const auto stagedGames = directory_ / "games";
    fs::create_directory(stagedGames);
    for (const auto &entry : fs::directory_iterator(games)) {
        const auto name = entry.path().filename();
        if (name == "TriviaDeath")
            continue;
        const auto target = stagedGames / name;
        if (!entry.is_directory()) {
            linkGameAsset(entry.path(), target);
            continue;
        }
        fs::create_directory(target);
        for (const auto &asset : fs::directory_iterator(entry))
            linkGameAsset(asset.path(), target / asset.path().filename());
    }
    fs::create_directory_symlink("triviadeath", stagedGames / "TriviaDeath");
    *program = (directory_ / filePath(*program).filename()).u8string();
    return directory_;
}
#endif
}
