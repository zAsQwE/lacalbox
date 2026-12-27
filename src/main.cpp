#include "clients.hpp"
#include "game_config.hpp"
#include "game_port.hpp"
#include "offline.hpp"
#include "overlay.hpp"
#include "platform.hpp"
#include "resources.hpp"
#include "server.hpp"
#include "settings.hpp"
#include "setup.hpp"
#include "tls.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <iostream>
#include <optional>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif
namespace {
volatile std::sig_atomic_t stopped = 0;
struct Options {
    bool setup = false, server = false, openConsole = true, help = false, noQr = false, licenses = false;
    std::string data, language, import, game, host;
    bool download = false;
    int port = 0, tls = 0;
    std::vector<std::string> steam;
};
Options arguments(const std::vector<std::string> &args) {
    Options result;
    for (size_t i = 1; i < args.size(); i++) {
        const auto &option = args[i];
        auto next = [&]() {
            if (i + 1 == args.size())
                throw std::runtime_error("Missing value for " + option);
            return args[++i];
        };
        if (option == "--steam") {
            result.steam.assign(args.begin() + static_cast<std::ptrdiff_t>(i + 1), args.end());
            if (result.steam.empty())
                throw std::runtime_error("--steam needs Steam's %command%");
            break;
        }
        if (option == "--setup")
            result.setup = true;
        else if (option == "--licenses")
            result.licenses = true;
        else if (option == "--server")
            result.server = true;
        else if (option == "--no-terminal" || option == "--no-browser")
            result.openConsole = false;
        else if (option == "--no-qr")
            result.noQr = true;
        else if (option == "--data-dir")
            result.data = next();
        else if (option == "--language")
            result.language = next();
        else if (option == "--client") {
            const auto legacy = next();
            result.language = legacy == "client" ? "en" : legacy == "client-ru" ? "ru" : legacy;
        }
        else if (option == "--import")
            result.import = next();
        else if (option == "--download") {
            result.download = true;
            if (i + 1 < args.size() && (args[i + 1] == "client" || args[i + 1] == "client-ru"))
                result.language = args[++i] == "client" ? "en" : "ru";
        }
        else if (option == "--game")
            result.game = next();
        else if (option == "--host")
            result.host = next();
        else if (option == "--port")
            result.port = std::stoi(next());
        else if (option == "--tls-port")
            result.tls = std::stoi(next());
        else if (option == "--help" || option == "-h")
            result.help = true;
        else
            throw std::runtime_error("Unknown option: " + option);
    }
    return result;
}
int run(const std::vector<std::string> &args) {
    using namespace lbx;
#ifdef __linux__
    if (args.size() == 3 && args[1] == "--bind-local-game-tls")
        return bindLocalGameTlsHelper(args[2]);
#endif
    const auto flags = arguments(args);
    if (flags.licenses) {
        std::cout << localboxLicenses;
        return 0;
    }
    if (flags.help) {
        std::cout << "LocalBox C++ portable\n"
                     "  lacalbox [--setup] [--steam <original Steam command...>]\n"
                     "  lacalbox --server [--no-terminal] [--import CLIENT_FOLDER_OR_ZIP]\n"
                     "  --language ru|en          --download\n"
                     "  --game EXECUTABLE          --host LAN_IP\n"
                     "  --port 8080               --tls-port 8443   --no-qr\n"
                     "  --data-dir FOLDER         (default: localbox next to this program)\n";
        return 0;
    }
    const auto executable = executablePath(args.front());
    if (flags.openConsole)
        if (const auto result = openTerminal(executable, args))
            return *result;
    std::signal(SIGINT, [](int) { stopped = 1; });
    std::signal(SIGTERM, [](int) { stopped = 1; });
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    initializeSockets();
    const auto gameDir = executable.parent_path();
    const auto pack = gamePack(gameDir);
    const auto data = flags.data.empty() ? gameDir / "localbox" : fs::absolute(filePath(flags.data));
    if (fs::exists(data) && !fs::is_directory(data))
        throw std::runtime_error("Data path is a file: " + data.u8string() +
                                 ". Name the program lacalbox and keep data in the localbox folder");
    fs::create_directories(data);
#ifndef _WIN32
    fs::permissions(data, fs::perms::owner_all, fs::perm_options::replace);
#endif
    InstanceLock instance(data / "instance.lock");
    Settings settings = Settings::load(data);
    if (!flags.language.empty())
        settings.language = flags.language;
    if (!flags.game.empty()) {
        auto path = filePath(flags.game);
        if (path.is_absolute()) {
            auto relative = path.lexically_relative(gameDir);
            settings.game = relative.empty() ? path.u8string() : relative.u8string();
        } else
            settings.game = flags.game;
    }
    if (!flags.host.empty())
        settings.host = flags.host;
    if (flags.port)
        settings.httpPort = flags.port;
    if (flags.tls)
        settings.tlsPort = flags.tls;
    if (flags.noQr)
        settings.qr = false;
    settings.validate();
    DownloadState download;
    if (!flags.import.empty()) {
        importClient(filePath(flags.import), data, download);
        if (flags.server)
            settings.configured = true;
    }
    if (flags.download) {
        downloadClient(data, download);
        if (flags.server)
            settings.configured = true;
    }
    bool missingGame = false;
    if (!flags.server && flags.steam.empty())
        try {
            gameCommand(settings, gameDir, {});
        } catch (const std::exception &) {
            missingGame = true;
            settings.game.clear();
        }
    const bool packSetup = (pack == 5 || pack == 10) && settings.preparedPack != pack && terminalInput();
    if (flags.setup || packSetup || !settings.configured || !clientReady(data / "client") || missingGame ||
        (!flags.server && !settings.autoStart)) {
        if (!runSetup(settings, data, gameDir, executable, !flags.steam.empty(), flags.server, pack))
            return 0;
    }
    settings.save(data);
    // Recover an interrupted session before inspecting the original connection settings.
    {
        const GameConfigSession recoverPreviousLaunch(gameDir, data);
    }
    const auto host = settings.host.empty() ? localAddress() : settings.host;
    const auto tlsAddress = host + ":" + std::to_string(settings.tlsPort);
    const bool pack3Game = pack == 3 && !flags.server;
    const auto protocols = flags.server ? GameProtocols{} : gameProtocols(gameDir);
    const bool ecastGame = !flags.server && (pack >= 6 || protocols.ecast);
    const bool blobcastGame = !flags.server && (protocols.blobcast || (pack >= 1 && pack <= 5));
    const auto certs = data / "certs";
    const auto ca = certs / "ca.pem";
    const auto caKey = certs / "ca-key.pem";
    std::string failure;
    if (!ensureCertificateAuthority(ca.u8string(), caKey.u8string(), failure))
        throw std::runtime_error("CA: " + failure);
    std::string roots;
    try {
        roots = systemCertificates();
    } catch (const std::exception &e) {
        std::cout << e.what() << "; local connections use this save's CA" << std::endl;
    }
    const auto caBundle = certs / "localbox-ca-bundle.pem";
    writeText(caBundle, readText(ca) + "\n" + roots);
    Server server;
    ServerOptions options;
    options.httpPorts = {settings.httpPort};
    options.tlsPorts = {settings.tlsPort};
    // Native Blobcast clients append their own port to the discovery hostname.
    constexpr int blobcastHttpPort = 38202;
    constexpr int blobcastTlsPort = 38203;
    if (blobcastGame || !ecastGame) {
        if (settings.httpPort != blobcastHttpPort && settings.tlsPort != blobcastHttpPort)
            options.httpPorts.push_back(blobcastHttpPort);
        options.blobcastTlsPort = blobcastTlsPort;
    }
    options.serverUrl = tlsAddress;
    options.clientDir = (data / "client").u8string();
    options.controllerLanguage = settings.language;
    options.storageDir = (data / "storage").u8string();
    options.caCert = ca.u8string();
    options.caKey = caKey.u8string();
    options.certDir = certs.u8string();
    options.gamesJson = localboxGamesJson;
    options.log = [](const std::string &line) { std::cout << line << std::endl; };
    if (ecastGame)
        options.openLocalGameTls = [&](std::string &error) { return openLocalGameTls(executable, error); };
    if ((pack == 5 || pack == 10) && settings.speech && speechAvailable(data))
        options.speech = [&](const std::string &text, const std::string &file) {
            return synthesizeSpeech(data, text, filePath(file), settings.language == "ru");
        };
    options.extraRoute = [&](const Request &request, Response &response) {
        if (pack == 10 && settings.dodo && (request.method == "GET" || request.method == "HEAD")) {
            if (const auto file = dodoAsset(data, request.path); !file.empty()) {
                response.file = file.u8string();
                response.set("Content-Type", contentType(response.file));
                response.set("Access-Control-Allow-Origin", "*");
                return true;
            }
        }
        if (request.path == "/localbox/ca.pem" && (request.method == "GET" || request.method == "HEAD")) {
            response.file = ca.u8string();
            response.set("Content-Type", "application/x-pem-file");
            response.set("Content-Disposition", "attachment; filename=localbox-ca.pem");
            return true;
        }
        if (request.path == "/localbox/qr.svg" && request.method == "GET") {
            auto state = server.status();
            std::string code;
            for (const auto &room : state.value("rooms", json::array()))
                if (room.value("qrVisible", false)) {
                    code = room.value("code", "");
                    break;
                }
            response = code.empty() ? Response::text(404, "No lobby")
                                    : Response::text(200, qrSvg("https://" + tlsAddress + "/?code=" + code),
                                                     "image/svg+xml");
            response.set("Cache-Control", "no-store");
            return true;
        }
        return false;
    };
    if (!server.start(options, failure))
        throw std::runtime_error(failure);
    if (!flags.server && pack == 7 && !server.hasLocalGameTls())
        throw std::runtime_error("Для Pack 7 нужен свободный HTTPS-порт 127.0.0.1:443 и разрешение на его открытие");
    if (blobcastGame && !ecastGame && (!server.hasBlobcastTls() ||
        std::find(server.ports().begin(), server.ports().end(), blobcastHttpPort) == server.ports().end()))
        throw std::runtime_error("Для Blobcast нужны свободные порты 38202 (HTTP) и 38203 (HTTPS)");
    if (!server.hasTlsPort(settings.tlsPort) ||
        std::find(server.ports().begin(), server.ports().end(), settings.httpPort) == server.ports().end()) {
        server.stop();
        throw std::runtime_error(
            "Both configured HTTP and HTTPS ports must be available; game was not started");
    }
    std::cout << "READY https://" << tlsAddress << "/" << std::endl;
    std::cout << "Контроллер: https://" << tlsAddress << "/\nCA браузера: " << ca.u8string() << std::endl;
    const std::string gameAddress = server.hasLocalGameTls() ? "127.0.0.1" : tlsAddress;
#ifdef __linux__
    Pack3LaunchDirectory pack3Directory;
#endif
    std::optional<GameConfigSession> gameConfig;
    ChildProcess game;
    if (!flags.server) {
        auto command = gameCommand(settings, gameDir, flags.steam);
        if (!command.empty() && fs::exists(filePath(command.front())) &&
            fs::equivalent(filePath(command.front()), executable))
            throw std::runtime_error("The selected game is LocalBox itself");
        auto launchDir = gameDir;
#ifdef __linux__
        if (pack3Game)
            launchDir = pack3Directory.prepare(gameDir, data, command);
#endif
        if (launchDir != gameDir)
            std::cout << "Pack 3: путь TriviaDeath подготовлен во временной папке запуска" << std::endl;
        gameConfig.emplace(launchDir, launchDir == gameDir ? data : launchDir);
        const auto updated = gameConfig->apply(gameAddress);
        if (updated)
            std::cout << "jbg.config.jet: обновлено " << updated << " · serverUrl=" << gameAddress << std::endl;
        removeServerOverrides(command);
        auto bundle = childCaPath(caBundle, command);
        auto option = gameCaOption(caBundle, launchDir, command);
        command.insert(command.end(), {"-cafile", option, "-jbg.config", "serverUrl=" + gameAddress});
        std::map<std::string, std::string> gameEnv{{"SSL_CERT_FILE", bundle}};
        if (flags.steam.empty()) {
            // Direct starts use the installed title's identity with the normal Steam client.
            if (const auto appId = installedSteamAppId(gameDir); !appId.empty()) {
                gameEnv.emplace("SteamAppId", appId);
                gameEnv.emplace("SteamGameId", appId);
                std::cout << "Запуск из папки через установленный Steam · AppID " << appId << '\n';
            }
        }
        std::cout << "CA-файл игры: " << option << std::endl;
        game.start(command, launchDir, gameEnv);
        std::cout << "Game started; server will stop when it exits" << std::endl;
    }
    std::unique_ptr<QrOverlay> overlay;
    if (settings.qr) {
        overlay = std::make_unique<QrOverlay>();
        if (!overlay->available())
            std::cout << "QR window unavailable on this display; SVG remains available at /localbox/qr.svg"
                      << std::endl;
    }
    auto nextStatus = std::chrono::steady_clock::now();
    while (!stopped && (flags.server || game.running())) {
        if (overlay) {
            overlay->pump();
            auto now = std::chrono::steady_clock::now();
            if (now >= nextStatus) {
                auto state = server.status();
                json active;
                for (const auto &room : state.value("rooms", json::array()))
                    if (room.value("qrVisible", false))
                        active = room;
                overlay->update(
                    active.is_null() ? "" : active.value("id", ""),
                    active.is_null() ? "" : active.value("code", ""),
                    active.is_null() ? "" : "https://" + tlsAddress + "/?code=" + active.value("code", ""),
                    settings.qrPosition, !active.is_null());
                nextStatus = now + std::chrono::milliseconds(400);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (stopped)
        game.terminate();
    server.stop();
    return flags.server ? 0 : game.exitCode();
}
} // namespace
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 0; i < argc; i++)
        args.push_back(std::filesystem::path(argv[i]).u8string());
    try {
        return run(args);
    } catch (const std::exception &e) {
        std::cerr << "LocalBox: " << e.what() << std::endl;
        DWORD process;
        if (GetConsoleProcessList(&process, 1) == 1 && lbx::terminalInput()) {
            std::cout << "Нажмите Enter для выхода…" << std::flush;
            std::string line;
            lbx::readTerminalLine(line);
        }
        return 1;
    }
}
#else
int main(int argc, char **argv) {
    try {
        return run({argv, argv + argc});
    } catch (const std::exception &e) {
        std::cerr << "LocalBox: " << e.what() << std::endl;
        return 1;
    }
}
#endif
