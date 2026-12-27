#pragma once
#include <memory>
#include <string>
#include <vector>
namespace lbx {
struct QrImage {
    int size = 0;
    std::vector<bool> cells;
};
QrImage qrImage(const std::string &value);
std::string qrSvg(const std::string &value);
// The main thread pumps the native window; the server remains on its own I/O thread.
class QrOverlay {
  public:
    QrOverlay();
    ~QrOverlay();
    bool available() const;
    void update(const std::string &roomId, const std::string &code, const std::string &url,
                const std::string &corner, bool visible);
    void pump();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace lbx
