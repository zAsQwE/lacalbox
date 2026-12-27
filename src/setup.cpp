#include "setup.hpp"
#include "clients.hpp"
#include "offline.hpp"
#include "platform.hpp"
#include <algorithm>
#include <iostream>
namespace lbx {
namespace {
struct Cancelled {};
std::string prompt(const std::string &text, const std::string &fallback = {}) {
    std::cout << text;
    if (!fallback.empty())
        std::cout << " [" << fallback << "]";
    std::cout << ": " << std::flush;
    std::string result;
    if (!readTerminalLine(result))
        throw Cancelled{};
    if (!result.empty() && result.back() == '\r')
        result.pop_back();
    if (result == "0" && fallback != "0")
        throw Cancelled{};
    return result.empty() ? fallback : result;
}
size_t choose(const std::string &title, const std::vector<std::string> &choices, size_t selected = 0) {
    std::cout << '\n' << title << '\n';
    for (size_t i = 0; i < choices.size(); ++i)
        std::cout << "  " << i + 1 << ". " << choices[i] << '\n';
    for (;;) {
        const auto answer = prompt("Номер (0 — отмена)", std::to_string(selected + 1));
        for (size_t i = 0; i < choices.size(); ++i)
            if (answer == std::to_string(i + 1))
                return i;
        std::cout << "Выберите номер из списка.\n";
    }
}
bool yesNo(const std::string &title, bool yes) {
    return choose(title, {"Да", "Нет"}, yes ? 0 : 1) == 0;
}
fs::path selectedPath(std::string value) {
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        value = value.substr(1, value.size() - 2);
    return filePath(value);
}
int readPort(const std::string &name, int fallback) {
    const auto value = prompt(name, std::to_string(fallback));
    size_t read = 0;
    const int port = std::stoi(value, &read);
    if (read != value.size())
        throw std::runtime_error("Введите номер порта целиком");
    return port;
}
}
bool runSetup(Settings &settings, const fs::path &data, const fs::path &gameDir, const fs::path &executable,
              bool steam, bool serverOnly, int pack) {
    Settings next = settings;
    std::cout << "\nLocalBox C++ | Настройка офлайн-игры\n";
    if (pack)
        std::cout << "Определён Jackbox Party Pack " << pack << '\n';
    try {
        if (!serverOnly && !steam) {
            auto games = discoverGames(gameDir, executable);
            auto choices = games;
            choices.push_back("Ввести путь вручную");
            size_t preferred = 0;
            for (size_t i = 0; i < games.size(); ++i)
                if (games[i] == next.game)
                    preferred = i;
            for (;;) {
                const auto index = choose("Исполняемый файл игры", choices, preferred);
                next.game = index < games.size() ? games[index] : selectedPath(prompt("Путь к игре", next.game)).u8string();
                try {
                    gameCommand(next, gameDir, {});
                    break;
                } catch (const std::exception &error) {
                    std::cout << error.what() << '\n';
                }
            }
        } else if (steam) {
            std::cout << "Игра и параметры запуска получены от Steam.\n";
        }
        next.language = choose("Язык контроллера", {"Русский", "English"}, next.language == "en" ? 1 : 0)
                      ? "en" : "ru";
        const bool installed = clientReady(data / "client");
        fs::path nearby;
        for (const auto &candidate : {gameDir / "localbox-controller", gameDir / "localbox-controller.zip", gameDir / "client"})
            if (fs::exists(candidate)) {
                nearby = candidate;
                break;
            }
        auto sources = std::vector<std::string>{"Импортировать localbox-controller из папки или ZIP", "Скачать localbox-controller с GitHub"};
        if (installed)
            sources.insert(sources.begin(), "Использовать сохранённый клиент");
        size_t source = 0;
        fs::path input;
        auto chooseClient = [&] {
            source = choose("Откуда взять контроллер?", sources, installed ? 0 : 1);
            if (source == (installed ? 1 : 0))
                input = selectedPath(prompt("Путь к папке клиента или ZIP", nearby.u8string()));
        };
        chooseClient();
        next.qr = yesNo("Показывать QR-код в лобби?", next.qr);
        if (next.qr) {
            const std::vector<std::string> corners = {"bottom-right", "bottom-left", "top-right", "top-left"};
            const auto corner = std::find(corners.begin(), corners.end(), next.qrPosition);
            next.qrPosition = corners[choose("Положение QR-кода", {"Справа внизу", "Слева внизу", "Справа вверху", "Слева вверху"},
                                             static_cast<size_t>(corner - corners.begin()))];
        }
        if (!serverOnly)
            next.autoStart = yesNo("В следующий раз сразу запускать локальную игру?", next.autoStart);
        if (yesNo("Изменить адрес или порты?", false)) {
            for (;;) {
                try {
                    next.host = prompt("IP компьютера или auto", next.host.empty() ? "auto" : next.host);
                    if (next.host == "auto")
                        next.host.clear();
                    next.httpPort = readPort("Порт HTTP", next.httpPort);
                    next.tlsPort = readPort("Игровой порт", next.tlsPort);
                    next.validate();
                    break;
                } catch (const std::exception &error) {
                    std::cout << error.what() << '\n';
                }
            }
        }
        next.speech = false;
        if ((pack == 5 || pack == 10) && yesNo("Включить офлайн-озвучку (TTS)?", settings.speech)) {
            next.speech = speechAvailable(data);
            if (!next.speech)
                std::cout << "Офлайн-движок не найден. В Linux можно использовать espeak-ng из PATH или localbox/tools.\n";
        }
        next.dodo = false;
        fs::path dodoSource;
        if (pack == 10 && yesNo("Подготовить FFmpeg и локальные ресурсы Додо Ре Ми?", settings.preparedPack != 10 || settings.dodo)) {
            dodoSource = selectedPath(prompt("Путь к Pack 10 или папке NopusOpus", gameDir.u8string()));
            next.dodo = true;
        }
        if (!yesNo(serverOnly ? "Сохранить настройки и запустить сервер?" : "Сохранить настройки и запустить игру?", true))
            return false;
        for (;;) {
            try {
                DownloadState download;
                if (source == (installed ? 1 : 0)) {
                    std::cout << "Копирую клиент…" << std::endl;
                    importClient(input, data, download);
                } else if (!installed || source != 0) {
                    std::cout << "Скачиваю клиент…" << std::endl;
                    downloadClient(data, download);
                }
                break;
            } catch (const std::exception &error) {
                std::cout << error.what() << '\n';
                chooseClient();
            }
        }
        if (next.dodo) {
            try {
                const auto imported = importDodo(dodoSource, data);
                std::cout << "Додо Ре Ми — сэмплы инструментов: " << imported.samples
                          << ", файлы песен: " << imported.backingTracks << '\n';
                if (!imported.samples)
                    std::cout << "Сэмплы инструментов не найдены. Укажите папку с локальными аудиофайлами через --setup.\n";
            } catch (const std::exception &error) {
                std::cout << "Импорт Додо Ре Ми: " << error.what() << '\n';
            }
            try {
                const auto ffmpeg = installFfmpeg(data);
                std::cout << "FFmpeg: " << ffmpeg.u8string() << '\n';
            } catch (const std::exception &error) {
                std::cout << "FFmpeg: " << error.what() << "\nПовторить подготовку можно через --setup.\n";
            }
        }
        next.preparedPack = pack;
        next.configured = true;
        next.save(data);
        settings = next;
        return true;
    } catch (const Cancelled &) {
        std::cout << "\nНастройка отменена. Для первого запуска откройте lacalbox --setup в терминале.\n";
        return false;
    }
}
}
