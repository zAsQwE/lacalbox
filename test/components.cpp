#include "clients.hpp"
#include "overlay.hpp"
#include "platform.hpp"
#include "settings.hpp"
#include "tls.hpp"
#include <iostream>
#include <miniz.h>
#include <stdexcept>
using namespace lbx;
void require(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}
void zipFile(const fs::path &path, const std::vector<std::pair<std::string, std::string>> &files) {
    mz_zip_archive zip{};
    require(mz_zip_writer_init_heap(&zip, 0, 0) != 0, "ZIP writer init");
    for (const auto &item : files)
        require(mz_zip_writer_add_mem(&zip, item.first.c_str(), item.second.data(), item.second.size(),
                                      MZ_DEFAULT_COMPRESSION) != 0,
                "ZIP entry");
    void *bytes = nullptr;
    size_t size = 0;
    require(mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size) != 0, "ZIP finalization");
    writeText(path, std::string(static_cast<char *>(bytes), size));
    mz_free(bytes);
    mz_zip_writer_end(&zip);
}
int main() {
    const auto root = fs::temp_directory_path() / filePath("localboxcpp-test-" + randomToken(6));
    fs::create_directories(root);
    try {
        if (std::getenv("LOCALBOX_TEST_DOWNLOAD_METADATA")) {
            DownloadState transfer;
            DownloadPlan plan{"https://codeload.github.com/nayuki/QR-Code-generator/zip/refs/tags/v1.8.0",
                              "v1.8.0", "", 0};
            auto digest = downloadFile(plan, root / "network-fixture.zip", systemCertificates(), transfer);
            require(digest.size() == 64 && fs::file_size(root / "network-fixture.zip") > 1000,
                    "verified HTTPS archive transfer");
            std::cout << "Verified HTTPS archive download passed\n";
        }
        Settings defaults;
        require(defaults.qr && defaults.autoStart, "local startup defaults");
        defaults.game = "The Game.exe";
        defaults.gameArgs = {"a b", "\"quote\""};
        defaults.save(root);
        auto saved = Settings::load(root);
        require(saved.toJson() == defaults.toJson(), "settings roundtrip");
        auto moved = root / "moved";
        fs::create_directories(moved);
        fs::copy_file(root / "settings.json", moved / "settings.json");
        require(Settings::load(moved).game == "The Game.exe", "portable relative game path");
        for (const auto &path :
             {"../bad", "/bad", "C:/bad", "x/../bad", "x\\bad", "NUL.txt", "x/CON", "a/./b"})
            require(!safeArchivePath(path), std::string("unsafe ZIP path accepted: ") + path);
        require(safeArchivePath("client-ru/main/Русский файл.js"), "unicode archive path");
        auto source = root / "source";
        fs::create_directories(source / "main");
        writeText(source / "index.html", "<script src=\"/localbox/controller/app.js\"></script>");
        writeText(source / "main/game.js", "const value=1;");
        for (const auto *name : {"app.js", "play.js", "play.html", "style.css"})
            writeText(source / name, "fixture");
        DownloadState state;
        auto data = root / "data";
        importClient(source, data, state);
        require(clientReady(data / "client"), "client folder copied");
        require(readText(source / "index.html") == "<script src=\"/localbox/controller/app.js\"></script>", "source client preserved");
        auto before = readText(data / "client/index.html");
        try {
            importClient(root / "missing", data, state);
            require(false, "missing source accepted");
        } catch (const std::runtime_error &) {
        }
        require(readText(data / "client/index.html") == before, "failed import preserves client");
        auto archive = root / "client.zip";
        zipFile(archive, {{"wrapper/client/index.html", "<script src=\"/localbox/controller/app.js\"></script>"},
                          {"wrapper/client/main/game.js", "window.test=1"},
                          {"wrapper/client/app.js", "fixture"}, {"wrapper/client/play.js", "fixture"},
                          {"wrapper/client/play.html", "fixture"}, {"wrapper/client/style.css", "fixture"}});
        importClient(archive, data, state);
        require(readText(data / "client/main/game.js") == "window.test=1", "wrapped ZIP import");
        zipFile(archive,
                {{"../outside", "bad"}, {"client/index.html", "bad"}, {"client/main/game.js", "bad"}});
        bool rejected = false;
        try {
            importClient(archive, data, state);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected && !fs::exists(root / "outside") &&
                    readText(data / "client/main/game.js") == "window.test=1",
                "unsafe ZIP rejected before replacing client");
        require(windowsArgument("a b") == "\"a b\"", "Windows space argument");
        require(windowsArgument("") == "\"\"", "Windows empty argument");
        require(windowsArgument("a\"b") == "\"a\\\"b\"", "Windows quote argument");
        std::string error;
        auto certs = root / "certs";
        require(ensureCertificateAuthority((certs / "ca.pem").u8string(), (certs / "ca-key.pem").u8string(),
                                           error),
                error);
        auto ca = readText(certs / "ca.pem");
        require(ensureCertificateAuthority((certs / "ca.pem").u8string(), (certs / "ca-key.pem").u8string(),
                                           error),
                error);
        require(readText(certs / "ca.pem") == ca, "CA must persist");
        std::string certificate, key;
        require(ensureServerCertificate((certs / "ca.pem").u8string(), (certs / "ca-key.pem").u8string(),
                                        certs.u8string(), "127.0.0.1:8443", certificate, key, error),
                error);
        require(qrImage("https://192.168.1.2:8443/?code=ABCD").size > 20, "QR generation");
        require(qrSvg("https://192.168.1.2/").find("<svg") != std::string::npos, "SVG generation");
        fs::remove_all(root);
        std::cout << "Settings, portable paths, client import, argument quoting, persistent CA, leaf "
                     "certificate and QR passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
        fs::remove_all(root);
        return 1;
    }
}
