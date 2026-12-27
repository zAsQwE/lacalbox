#pragma once
#include "files.hpp"
#include "net.hpp"
namespace lbx {
Socket openLocalGameTls(const fs::path &program, std::string &error);
#ifdef __linux__
int bindLocalGameTlsHelper(const std::string &socketPath);
#endif
}
