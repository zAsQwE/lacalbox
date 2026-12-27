#pragma once
#include "settings.hpp"
namespace lbx {
bool runSetup(Settings &settings, const fs::path &data, const fs::path &gameDir, const fs::path &executable,
              bool steam, bool serverOnly, int pack);
}
