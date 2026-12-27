#pragma once
#include "files.hpp"
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
namespace lbx {
fs::path executablePath(const std::string &argv0);
std::string systemCertificates();
bool terminalInput();
bool readTerminalLine(std::string &line);
std::optional<int> openTerminal(const fs::path &program, const std::vector<std::string> &args);
std::string windowsArgument(const std::string &value);
class ChildProcess {
  public:
    ChildProcess();
    ~ChildProcess();
    void start(const std::vector<std::string> &command, const fs::path &directory,
               const std::map<std::string, std::string> &environment = {});
    bool running();
    int exitCode() const;
    void terminate();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class InstanceLock {
  public:
    explicit InstanceLock(const fs::path &file);
    ~InstanceLock();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace lbx
