#include "platform.hpp"
#include "tls.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <set>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include "net.hpp"
#include <wincrypt.h>
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif

namespace lbx {
#ifdef _WIN32
static std::wstring wide(const std::string &input) {
    if (input.empty())
        return {};
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(),
                                     static_cast<int>(input.size()), nullptr, 0);
    if (!length)
        throw std::runtime_error("Invalid UTF-8 argument");
    std::wstring out(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()),
                        out.data(), length);
    return out;
}

#endif
void writeText(const fs::path &path, const std::string &value, bool privateFile, bool preservePermissions) {
    fs::create_directories(path.parent_path());
    auto temporary = path;
    temporary += ".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out)
            throw std::runtime_error("Cannot write: " + temporary.u8string());
#ifndef _WIN32
        if (privateFile)
            fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write,
                            fs::perm_options::replace);
        else if (preservePermissions)
            fs::permissions(temporary, fs::status(path).permissions(), fs::perm_options::replace);
#else
        (void)preservePermissions;
#endif
        out.write(value.data(), static_cast<std::streamsize>(value.size()));
        out.flush();
        out.close();
        if (!out)
            throw std::runtime_error("Cannot finish writing: " + temporary.u8string());
    }
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot save: " + path.u8string());
#else
    fs::rename(temporary, path);
#endif
}
fs::path executablePath(const std::string &argv0) {
#ifdef _WIN32
    std::vector<wchar_t> path(32768);
    DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (size && size < path.size())
        return fs::path(std::wstring(path.data(), size));
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> path(size);
    if (_NSGetExecutablePath(path.data(), &size) == 0)
        return fs::canonical(filePath(path.data()));
#else
    std::vector<char> path(65536);
    auto count = readlink("/proc/self/exe", path.data(), path.size());
    if (count > 0 && static_cast<size_t>(count) < path.size())
        return filePath(std::string(path.data(), count));
#endif
    return fs::canonical(filePath(argv0));
}
#ifndef __APPLE__
std::string systemCertificates() {
    std::string out;
#ifdef _WIN32
    for (const wchar_t *name : {L"ROOT"}) {
        HCERTSTORE store = CertOpenSystemStoreW(0, name);
        if (!store)
            continue;
        PCCERT_CONTEXT cert = nullptr;
        while ((cert = CertEnumCertificatesInStore(store, cert)) != nullptr) {
            DWORD size = 0;
            CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER, nullptr,
                                 &size);
            std::string pem(size, '\0');
            if (CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER,
                                     pem.data(), &size)) {
                pem.resize(size);
                if (!pem.empty() && pem.back() == '\0')
                    pem.pop_back();
                out += pem;
            }
        }
        CertCloseStore(store, 0);
    }
#else
    std::vector<std::string> files;
    if (const char *overridePath = std::getenv("SSL_CERT_FILE"))
        files.emplace_back(overridePath);
    for (const char *path :
         {"/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/cert.pem", "/etc/pki/tls/certs/ca-bundle.crt",
          "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"})
        files.emplace_back(path);
    std::set<fs::path> loaded;
    for (const auto &path : files)
        if (fs::is_regular_file(filePath(path))) {
            auto resolved = fs::canonical(filePath(path));
            if (loaded.insert(resolved).second)
                out += readText(resolved) + "\n";
        }
#endif
    if (out.empty())
        throw std::runtime_error("System CA certificates unavailable; HTTPS downloads cannot be verified");
    return out;
}
#endif
std::string windowsArgument(const std::string &value) {
    if (!value.empty() && value.find_first_of(" \t\n\v\"") == std::string::npos)
        return value;
    std::string out = "\"";
    size_t slashes = 0;
    for (char c : value) {
        if (c == '\\') {
            slashes++;
            continue;
        }
        if (c == '\"')
            out.append(slashes * 2 + 1, '\\');
        else
            out.append(slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + '\"';
}
struct ChildProcess::Impl {
    bool active = false;
    int result = 0;
#ifdef _WIN32
    HANDLE process = nullptr;
    ~Impl() {
        if (process)
            CloseHandle(process);
    }
#else
    pid_t pid = -1;
#endif
};
ChildProcess::ChildProcess() : impl_(std::make_unique<Impl>()) {}
ChildProcess::~ChildProcess() {
    if (impl_->active)
        terminate();
}
void ChildProcess::start(const std::vector<std::string> &command, const fs::path &directory,
                         const std::map<std::string, std::string> &environment) {
    if (command.empty() || command.front().empty())
        throw std::runtime_error("Game command is empty");
    if (impl_->active)
        throw std::runtime_error("A game is already running");
#ifdef _WIN32
    std::string line;
    for (const auto &arg : command) {
        if (!line.empty())
            line += ' ';
        line += windowsArgument(arg);
    }
    struct EnvironmentLess {
        bool operator()(const std::wstring &left, const std::wstring &right) const {
            return _wcsicmp(left.c_str(), right.c_str()) < 0;
        }
    };
    std::map<std::wstring, std::wstring, EnvironmentLess> values;
    wchar_t *block = GetEnvironmentStringsW();
    if (block) {
        for (auto p = block; *p; p += std::wcslen(p) + 1) {
            std::wstring entry = p;
            auto equal = entry.find(L'=', 1);
            if (equal != std::wstring::npos)
                values[entry.substr(0, equal)] = entry.substr(equal + 1);
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto &item : environment) {
        auto name = wide(item.first);
        for (auto it = values.begin(); it != values.end();) {
            if (_wcsicmp(it->first.c_str(), name.c_str()) == 0)
                it = values.erase(it);
            else
                ++it;
        }
        values[name] = wide(item.second);
    }
    std::vector<wchar_t> env;
    for (const auto &item : values) {
        auto row = item.first + L"=" + item.second;
        env.insert(env.end(), row.begin(), row.end());
        env.push_back(0);
    }
    env.push_back(0);
    auto wideLine = wide(line);
    std::vector<wchar_t> args(wideLine.begin(), wideLine.end());
    args.push_back(0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, args.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, env.data(),
                        directory.c_str(), &startup, &process))
        throw std::runtime_error("Game launch failed: Windows " + std::to_string(GetLastError()));
    CloseHandle(process.hThread);
    impl_->process = process.hProcess;
#else
    std::vector<char *> args;
    for (const auto &arg : command)
        args.push_back(const_cast<char *>(arg.c_str()));
    args.push_back(nullptr);
    std::map<std::string, std::string> values;
#ifdef __APPLE__
    char **inherited = *_NSGetEnviron();
#else
    char **inherited = ::environ;
#endif
    for (auto p = inherited; p && *p; ++p) {
        std::string item = *p;
        auto equal = item.find('=');
        if (equal != std::string::npos)
            values[item.substr(0, equal)] = item.substr(equal + 1);
    }
    for (const auto &item : environment)
        values[item.first] = item.second;
    std::vector<std::string> entries;
    for (const auto &item : values)
        entries.push_back(item.first + "=" + item.second);
    std::vector<char *> env;
    for (auto &item : entries)
        env.push_back(item.data());
    env.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int code = posix_spawn_file_actions_init(&actions);
    if (code)
        throw std::runtime_error(std::strerror(code));
    code = posix_spawnattr_init(&attributes);
    if (code) {
        posix_spawn_file_actions_destroy(&actions);
        throw std::runtime_error(std::strerror(code));
    }
    code = posix_spawn_file_actions_addchdir_np(&actions, directory.c_str());
    if (!code)
        code = posix_spawnattr_setpgroup(&attributes, 0);
    if (!code)
        code = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    pid_t pid = -1;
    if (!code)
        code = posix_spawnp(&pid, args[0], &actions, &attributes, args.data(), env.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    if (code)
        throw std::runtime_error("Game launch failed: " + std::string(std::strerror(code)));
    impl_->pid = pid;
#endif
    impl_->active = true;
}
bool ChildProcess::running() {
    if (!impl_->active)
        return false;
#ifdef _WIN32
    DWORD code = 0;
    if (!GetExitCodeProcess(impl_->process, &code) || code != STILL_ACTIVE) {
        impl_->result = static_cast<int>(code);
        impl_->active = false;
    }
#else
    int state = 0;
    pid_t done = waitpid(impl_->pid, &state, WNOHANG);
    if (done == impl_->pid) {
        impl_->result = WIFEXITED(state) ? WEXITSTATUS(state) : 128 + WTERMSIG(state);
        impl_->active = false;
    } else if (done < 0 && errno != EINTR) {
        impl_->result = 1;
        impl_->active = false;
    }
#endif
    return impl_->active;
}
int ChildProcess::exitCode() const {
    return impl_->result;
}
void ChildProcess::terminate() {
    if (!running())
        return;
#ifdef _WIN32
    TerminateProcess(impl_->process, 1);
    WaitForSingleObject(impl_->process, 3000);
#else
    kill(-impl_->pid, SIGTERM);
    for (int i = 0; i < 30 && running(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (running()) {
        kill(-impl_->pid, SIGKILL);
        waitpid(impl_->pid, nullptr, 0);
        impl_->active = false;
    }
#endif
    running();
}
bool terminalInput() {
#ifdef _WIN32
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDIN_FILENO);
#endif
}
bool readTerminalLine(std::string &line) {
#ifdef _WIN32
    if (terminalInput()) {
        std::wstring input;
        wchar_t buffer[256];
        DWORD length;
        do {
            if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), buffer, 256, &length, nullptr) || !length)
                return false;
            input.append(buffer, length);
        } while (input.back() != L'\n');
        while (!input.empty() && (input.back() == L'\n' || input.back() == L'\r'))
            input.pop_back();
        if (input == L"\x1a")
            return false;
        line = fs::path(input).u8string();
        return true;
    }
#endif
    return bool(std::getline(std::cin, line));
}
std::optional<int> openTerminal(const fs::path &program, const std::vector<std::string> &args) {
#ifdef _WIN32
    (void)program;
    (void)args;
    // The Windows console-subsystem executable gets a console from Explorer or Steam.
    return std::nullopt;
#else
    if (terminalInput() || isatty(STDOUT_FILENO) || isatty(STDERR_FILENO))
        return std::nullopt;
    std::vector<std::string> command{program.u8string(), "--no-terminal"};
    command.insert(command.end(), args.begin() + 1, args.end());
#ifdef __APPLE__
    if (!std::getenv("HOME"))
        return std::nullopt;
    auto quote = [](const std::string &value) {
        std::string result = "'";
        for (char c : value)
            result += c == '\'' ? "'\"'\"'" : std::string(1, c);
        return result + "'";
    };
    auto directory = fs::temp_directory_path() / ("lacalbox-terminal-" + randomToken(8));
    fs::create_directory(directory);
    fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace);
    auto script = directory / "LocalBox.command";
    auto status = directory / "status";
    auto started = directory / "started";
    std::string launch = "#!/bin/sh\nfinish() { result=$?; printf '%s\\n' \"$result\" > " +
                         quote(status.u8string()) + "; }\ntrap finish EXIT\ntrap 'exit 130' HUP INT TERM\n" +
                         "touch " + quote(started.u8string()) + "\n";
    for (const auto &arg : command)
        launch += quote(arg) + " ";
    launch += "\nexit $?\n";
    writeText(script, launch, true);
    fs::permissions(script, fs::perms::owner_exec, fs::perm_options::add);
    ChildProcess opener;
    opener.start({"/usr/bin/open", "-a", "Terminal", script.u8string()}, program.parent_path());
    while (opener.running())
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    if (opener.exitCode()) {
        fs::remove_all(directory);
        return std::nullopt;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!fs::exists(started) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!fs::exists(started)) {
        fs::remove_all(directory);
        return std::nullopt;
    }
    while (!fs::exists(status) || fs::file_size(status) == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    int result = std::stoi(readText(status));
    fs::remove_all(directory);
    return result;
#else
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
        return std::nullopt;
    for (auto terminal : std::vector<std::vector<std::string>>{{"gnome-terminal", "--wait", "--"},
              {"konsole", "--nofork", "-e"}, {"xfce4-terminal", "--disable-server", "-x"},
              {"xterm", "-e"}, {"x-terminal-emulator", "-e"}}) {
        terminal.insert(terminal.end(), command.begin(), command.end());
        ChildProcess window;
        try {
            window.start(terminal, program.parent_path());
        } catch (const std::exception &) {
            continue;
        }
        while (window.running())
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return window.exitCode();
    }
    return std::nullopt;
#endif
#endif
}
struct InstanceLock::Impl {
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
    ~Impl() {
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
#else
    int file = -1;
    ~Impl() {
        if (file >= 0) {
            flock(file, LOCK_UN);
            close(file);
        }
    }
#endif
};
InstanceLock::InstanceLock(const fs::path &path) : impl_(std::make_unique<Impl>()) {
#ifdef _WIN32
    impl_->file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (impl_->file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("LocalBox is already running in this folder, or the folder is not writable");
#else
    impl_->file = open(path.c_str(), O_CREAT | O_RDWR, 0600);
    if (impl_->file < 0 || flock(impl_->file, LOCK_EX | LOCK_NB) != 0)
        throw std::runtime_error("LocalBox is already running in this folder, or the folder is not writable");
    fcntl(impl_->file, F_SETFD, FD_CLOEXEC);
#endif
}
InstanceLock::~InstanceLock() = default;
} // namespace lbx
