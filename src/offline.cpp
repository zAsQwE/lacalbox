#include "offline.hpp"
#include "clients.hpp"
#include "platform.hpp"
#include "tls.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
namespace lbx {
namespace {
fs::path speechProgram(const fs::path &data) {
#ifdef _WIN32
    std::wstring system(32768, L'\0');
    const auto size = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    return size && size < system.size()
        ? fs::path(system.substr(0, size)) / "WindowsPowerShell" / "v1.0" / "powershell.exe" : fs::path();
#elif defined(__APPLE__)
    return "/usr/bin/say";
#else
    auto bundled = data / "tools" / "espeak-ng";
    if (fs::is_regular_file(bundled) && access(bundled.c_str(), X_OK) == 0)
        return bundled;
    const auto *environment = std::getenv("PATH");
    std::istringstream paths(environment ? environment : "");
    std::string directory;
    while (std::getline(paths, directory, ':')) {
        auto executable = filePath(directory) / "espeak-ng";
        if (!directory.empty() && executable.is_absolute() && fs::is_regular_file(executable) && access(executable.c_str(), X_OK) == 0)
            return executable;
    }
    return {};
#endif
}
}
bool speechAvailable(const fs::path &data) {
    const auto executable = speechProgram(data);
    return !executable.empty() && fs::is_regular_file(executable);
}
bool synthesizeSpeech(const fs::path &data, const std::string &text, const fs::path &output, bool russian) {
    if (text.empty() || text.find('\0') != std::string::npos)
        return false;
    const auto executable = speechProgram(data);
    if (executable.empty() || !fs::is_regular_file(executable))
        return false;
    auto input = output;
    input += ".txt";
    struct RemoveInput {
        fs::path path;
        ~RemoveInput() { std::error_code error; fs::remove(path, error); }
    } cleanup{input};
    try {
        writeText(input, text, true);
        ChildProcess process;
#ifdef _WIN32
        const char *script = R"PS($ErrorActionPreference='Stop'; Add-Type -AssemblyName System.Speech;
$s=New-Object System.Speech.Synthesis.SpeechSynthesizer;
try { $v=$s.GetInstalledVoices() | Where-Object { $_.Enabled -and $_.VoiceInfo.Culture.TwoLetterISOLanguageName -eq $env:LOCALBOX_SPEECH_LANG } | Select-Object -First 1;
if ($v) { $s.SelectVoice($v.VoiceInfo.Name) }; $s.SetOutputToWaveFile($env:LOCALBOX_SPEECH_OUT);
$s.Speak([System.IO.File]::ReadAllText($env:LOCALBOX_SPEECH_IN)); } finally { $s.Dispose() })PS";
        process.start({executable.u8string(), "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", script}, data,
                      {{"LOCALBOX_SPEECH_IN", input.u8string()}, {"LOCALBOX_SPEECH_OUT", output.u8string()},
                       {"LOCALBOX_SPEECH_LANG", russian ? "ru" : "en"}});
#elif defined(__APPLE__)
        std::vector<std::string> command{executable.u8string(), "-f", input.u8string(), "-o", output.u8string(),
                                         "--file-format=WAVE", "--data-format=LEI16@22050"};
        if (russian)
            command.insert(command.end(), {"-v", "Milena"});
        process.start(command, data);
#else
        process.start({executable.u8string(), "-b", "1", "-v", russian ? "ru" : "en",
                       "-f", input.u8string(), "-w", output.u8string()}, data);
#endif
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (process.running() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (process.running())
            process.terminate();
        else if (process.exitCode() == 0 && fs::is_regular_file(output) && fs::file_size(output) > 44)
            return true;
    } catch (const std::exception &error) {
        std::cerr << "TTS: " << error.what() << '\n';
    }
    std::error_code error;
    fs::remove(output, error);
    return false;
}
fs::path installFfmpeg(const fs::path &data) {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    const char *asset = "ffmpeg-win32-x64", *name = "ffmpeg.exe";
    const char *digest = "04e1307997530f9cf2fe35cba2ca7e8875ca91da02f89d6c7243df819c94ad00";
    const uint64_t size = 82797568;
#elif defined(__APPLE__) && defined(__aarch64__)
    const char *asset = "ffmpeg-darwin-arm64", *name = "ffmpeg";
    const char *digest = "a90e3db6a3fd35f6074b013f948b1aa45b31c6375489d39e572bea3f18336584";
    const uint64_t size = 45568216;
#elif defined(__APPLE__) && defined(__x86_64__)
    const char *asset = "ffmpeg-darwin-x64", *name = "ffmpeg";
    const char *digest = "ebdddc936f61e14049a2d4b549a412b8a40deeff6540e58a9f2a2da9e6b18894";
    const uint64_t size = 78862176;
#elif defined(__linux__) && defined(__aarch64__)
    const char *asset = "ffmpeg-linux-arm64", *name = "ffmpeg";
    const char *digest = "6bb182d0d75d23028db82e9e4f723ca69b853d055698486e6984ddb2c06fb8ce";
    const uint64_t size = 51134160;
#elif defined(__linux__) && defined(__x86_64__)
    const char *asset = "ffmpeg-linux-x64", *name = "ffmpeg";
    const char *digest = "e7e7fb30477f717e6f55f9180a70386c62677ef8a4d4d1a5d948f4098aa3eb99";
    const uint64_t size = 79826272;
#else
    throw std::runtime_error("Для этой платформы нет портативной сборки FFmpeg");
    const char *asset = "", *name = "", *digest = "";
    const uint64_t size = 0;
#endif
    const auto target = data / "tools" / name;
    if (fs::is_regular_file(target) && !fs::is_symlink(target))
        return target;
    if (fs::is_symlink(target) || fs::is_symlink(target.parent_path()))
        throw std::runtime_error("Папка FFmpeg должна находиться внутри localbox/tools");
    std::cout << "Загружаю FFmpeg для Pack 10…" << std::endl;
    DownloadState download;
    downloadFile({std::string("https://github.com/eugeneware/ffmpeg-static/releases/download/b6.1.1/") + asset,
                  "b6.1.1", digest, size}, target, systemCertificates(), download);
#ifndef _WIN32
    fs::permissions(target, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::add);
#endif
    return target;
}
DodoImport importDodo(const fs::path &source, const fs::path &data) {
    auto game = source;
    for (const auto &candidate : {source / "games" / "NopusOpus", source / "NopusOpus", source,
                                 source.filename() == "instruments" || source.filename() == "songs" ? source.parent_path() : source})
        if (fs::is_directory(candidate / "instruments") || fs::is_directory(candidate / "songs")) {
            game = candidate;
            break;
        }
    const auto target = data / "nopus-opus";
    if (fs::is_symlink(target))
        throw std::runtime_error("Папка ресурсов должна находиться внутри localbox");
    DodoImport imported;
    for (const auto name : {std::string_view("instruments"), std::string_view("songs")}) {
        const auto base = game / name;
        if (!fs::is_directory(base) || fs::is_symlink(base))
            continue;
        for (auto entry = fs::recursive_directory_iterator(base); entry != fs::recursive_directory_iterator(); ++entry) {
            if (entry->is_symlink() || !entry->is_regular_file())
                continue;
            const auto &file = entry->path();
            const auto ext = file.extension();
            if (ext != ".ogg" && ext != ".wav" && ext != ".mp3" && ext != ".json")
                continue;
            const auto relative = file.lexically_relative(base);
            if (!safeArchivePath(relative.generic_u8string()))
                continue;
            auto to = target / name;
            if (fs::is_symlink(to))
                throw std::runtime_error("Ресурсы Додо Ре Ми не должны содержать ссылок");
            for (const auto &part : relative) {
                to /= part;
                if (fs::is_symlink(to))
                    throw std::runtime_error("Ресурсы Додо Ре Ми не должны содержать ссылок");
            }
            fs::create_directories(to.parent_path());
            if (!fs::is_regular_file(to) || !fs::equivalent(file, to)) {
                auto temporary = to;
                temporary += ".part";
                if (fs::is_symlink(temporary))
                    throw std::runtime_error("Недопустимый путь временного файла");
                fs::copy_file(file, temporary, fs::copy_options::overwrite_existing);
                fs::rename(temporary, to);
            }
            if (ext == ".json")
                continue;
            if (name == "instruments")
                ++imported.samples;
            else
                ++imported.backingTracks;
        }
    }
    return imported;
}
fs::path dodoAsset(const fs::path &data, const std::string &requestPath) {
    constexpr const char *prefix = "/nopus-opus/";
    if (requestPath.rfind(prefix, 0) != 0)
        return {};
    const auto relative = requestPath.substr(12);
    if ((relative.rfind("instruments/", 0) != 0 && relative.rfind("songs/", 0) != 0) || !safeArchivePath(relative))
        return {};
    auto file = data / "nopus-opus";
    if (fs::is_symlink(file))
        return {};
    for (const auto &part : filePath(relative)) {
        file /= part;
        if (fs::is_symlink(file))
            return {};
    }
    const auto ext = file.extension();
    if (ext != ".ogg" && ext != ".wav" && ext != ".mp3" && ext != ".json")
        return {};
    return fs::is_regular_file(file) ? file : fs::path{};
}
}
