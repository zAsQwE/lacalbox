#pragma once
#include "files.hpp"
#include <vector>
namespace lbx {
class GameConfigSession {
  public:
    GameConfigSession(const fs::path &gameDir, const fs::path &data);
    ~GameConfigSession();
    GameConfigSession(const GameConfigSession &) = delete;
    GameConfigSession &operator=(const GameConfigSession &) = delete;
    size_t apply(const std::string &serverUrl);

  private:
    void restore();
    fs::path gameDir_, backup_;
};
struct GameProtocols {
    bool blobcast = false;
    bool ecast = false;
};
GameProtocols gameProtocols(const fs::path &gameDir);
void removeServerOverrides(std::vector<std::string> &command);

#ifdef __linux__
class Pack3LaunchDirectory {
  public:
    Pack3LaunchDirectory() = default;
    ~Pack3LaunchDirectory();
    Pack3LaunchDirectory(const Pack3LaunchDirectory &) = delete;
    Pack3LaunchDirectory &operator=(const Pack3LaunchDirectory &) = delete;
    fs::path prepare(const fs::path &gameDir, const fs::path &data, std::vector<std::string> &command);

  private:
    fs::path directory_;
};
#endif
}
