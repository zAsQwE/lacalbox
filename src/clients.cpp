#include "clients.hpp"
#include "platform.hpp"
#include "tls.hpp"
#include <chrono>
#include <thread>
#include <algorithm>
#include <cctype>
#include <miniz.h>
#include <set>
#include <stdexcept>
namespace lbx {
namespace {
constexpr uint64_t maxUnpacked = 6ULL * 1024 * 1024 * 1024;
struct Zip {
    FILE *file = nullptr;
    mz_zip_archive zip{};
    explicit Zip(const fs::path &path) {
        file = openFile(path.u8string().c_str(), "rb");
        if (!file)
            throw std::runtime_error("Cannot open ZIP");
        zip.m_pIO_opaque = file;
        zip.m_pRead = [](void *context, mz_uint64 offset, void *out, size_t count) -> size_t {
            auto input = static_cast<FILE *>(context);
#ifdef _WIN32
            if (_fseeki64(input, static_cast<__int64>(offset), SEEK_SET) != 0)
                return 0;
#else
            if (fseeko(input, static_cast<off_t>(offset), SEEK_SET) != 0)
                return 0;
#endif
            return std::fread(out, 1, count, input);
        };
        if (!mz_zip_reader_init(&zip, fs::file_size(path), 0)) {
            std::fclose(file);
            file = nullptr;
            throw std::runtime_error("Повреждённый или неподдерживаемый ZIP");
        }
    }
    ~Zip() {
        mz_zip_reader_end(&zip);
        if (file)
            std::fclose(file);
    }
    std::string name(mz_uint index) {
        auto size = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
        if (!size || size > 4096)
            throw std::runtime_error("Invalid archive filename");
        std::vector<char> bytes(size);
        mz_zip_reader_get_filename(&zip, index, bytes.data(), size);
        return std::string(bytes.data(), size - 1);
    }
};
struct Stage {
    fs::path path;
    explicit Stage(const fs::path &data)
        : path(data / (".client-stage-" + randomToken(6))) {
        fs::create_directories(path);
    }
    ~Stage() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};
void checkSpace(const fs::path &data, uint64_t bytes) {
    if (bytes > maxUnpacked || fs::space(data).available < bytes + 128 * 1024 * 1024)
        throw std::runtime_error("Недостаточно места или распакованный клиент больше 6 ГБ");
}
void commit(const fs::path &stage, const fs::path &target) {
    auto backup = target;
    backup += ".previous";
    if (fs::exists(backup))
        throw std::runtime_error("Previous interrupted client replacement found: " + backup.u8string());
    bool had = fs::exists(target);
    if (had)
        fs::rename(target, backup);
    try {
        fs::rename(stage, target);
    } catch (...) {
        if (had)
            fs::rename(backup, target);
        throw;
    }
    std::error_code error;
    if (had)
        fs::remove_all(backup, error);
}
void unpack(const fs::path &source, const fs::path &data, DownloadState &state) {
    Zip zip(source);
    auto count = mz_zip_reader_get_num_files(&zip.zip);
    if (count > 300000)
        throw std::runtime_error("Too many ZIP entries");
    std::set<std::string> names, folded;
    std::vector<std::string> paths;
    uint64_t bytes = 0;
    for (mz_uint i = 0; i < count; i++) {
        auto name = zip.name(i);
        if (!safeArchivePath(name))
            throw std::runtime_error("Небезопасный путь в ZIP: " + name);
        auto fold = name;
        std::transform(fold.begin(), fold.end(), fold.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        if (!folded.insert(fold).second)
            throw std::runtime_error("Duplicate archive path");
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip.zip, i, &stat))
            throw std::runtime_error("Invalid archive directory");
        auto kind = (stat.m_external_attr >> 16) & 0170000;
        if (stat.m_is_encrypted || (kind != 0 && kind != 0100000 && kind != 0040000))
            throw std::runtime_error("Links and encrypted ZIP entries are not supported");
        if (stat.m_uncomp_size > maxUnpacked - bytes)
            throw std::runtime_error("Client archive exceeds limit");
        bytes += stat.m_uncomp_size;
        names.insert(name);
        paths.push_back(name);
    }
    std::vector<std::string> roots;
    for (const auto &name : names)
        if (name == "index.html" || (name.size() > 11 && name.substr(name.size() - 11) == "/index.html")) {
            auto root = name.substr(0, name.size() - 10);
            if (names.count(root + "app.js") && names.count(root + "play.js") &&
                names.count(root + "play.html") && names.count(root + "style.css") &&
                std::any_of(names.begin(), names.end(),
                            [&](const auto &entry) { return entry.rfind(root + "main/", 0) == 0; }))
                roots.push_back(root);
        }
    if (roots.empty())
        throw std::runtime_error("В ZIP не найден localbox-controller");
    std::sort(roots.begin(), roots.end(), [&](const auto &a, const auto &b) {
        auto prefer = [&](const auto &root) {
            auto path = filePath(root);
            if (path.filename().empty())
                path = path.parent_path();
            return path.filename().u8string() == "client" ? 0 : 1;
        };
        return std::make_pair(prefer(a), a.size()) < std::make_pair(prefer(b), b.size());
    });
    const auto root = roots.front();
    checkSpace(data, bytes);
    Stage stage(data);
    for (mz_uint i = 0; i < count; i++) {
        if (state.cancel)
            throw std::runtime_error("Import cancelled");
        auto name = paths[i];
        if (name.rfind(root, 0) != 0)
            continue;
        auto relative = name.substr(root.size());
        if (relative.empty())
            continue;
        if (relative.rfind(".git/", 0) == 0 || relative.find("/.git/") != std::string::npos ||
            relative.rfind("node_modules/", 0) == 0)
            continue;
        auto target = stage.path / filePath(relative);
        if (mz_zip_reader_is_file_a_directory(&zip.zip, i)) {
            fs::create_directories(target);
            continue;
        }
        fs::create_directories(target.parent_path());
        if (fs::exists(target))
            throw std::runtime_error("Duplicate extracted file");
        FILE *output = openFile(target.u8string().c_str(), "wb");
        if (!output)
            throw std::runtime_error("Cannot create extracted client file");
        auto write = [](void *context, mz_uint64, const void *bytes, size_t size) -> size_t {
            return std::fwrite(bytes, 1, size, static_cast<FILE *>(context));
        };
        bool ok = mz_zip_reader_extract_to_callback(&zip.zip, i, write, output, 0) != 0;
        ok = std::fclose(output) == 0 && ok;
        if (!ok)
            throw std::runtime_error("Cannot extract client ZIP entry");
        if (i % 200 == 0)
            state.set("Распаковываю клиент…", i, count);
    }
    if (!clientReady(stage.path))
        throw std::runtime_error("Client archive is incomplete");
    commit(stage.path, data / "client");
}
} // namespace
bool safeArchivePath(const std::string &value) {
    if (value.empty() || value.front() == '/' || value.find_first_of("\\:") != std::string::npos ||
        value.find('\0') != std::string::npos)
        return false;
    size_t start = 0;
    while (start < value.size()) {
        auto end = value.find('/', start);
        auto part = value.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == "." || part == ".." || part.back() == ' ' || part.back() == '.')
            return false;
        for (unsigned char c : part)
            if (c < 32 || c == 127)
                return false;
        auto base = part.substr(0, part.find('.'));
        std::transform(base.begin(), base.end(), base.begin(),
                       [](unsigned char c) { return char(std::toupper(c)); });
        if (base == "CON" || base == "NUL" || base == "PRN" || base == "AUX" ||
            (base.size() == 4 && (base.rfind("COM", 0) == 0 || base.rfind("LPT", 0) == 0) && base[3] >= '1' &&
             base[3] <= '9'))
            return false;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return true;
}
bool clientReady(const fs::path &path) {
    const auto index = path / "index.html";
    return fs::is_regular_file(index) && fs::file_size(index) <= 1024 * 1024 &&
           readText(index).find("/localbox/controller/app.js") != std::string::npos &&
           fs::is_directory(path / "main") && fs::is_regular_file(path / "app.js") &&
           fs::is_regular_file(path / "style.css") && fs::is_regular_file(path / "play.html") &&
           fs::is_regular_file(path / "play.js");
}
void importClient(const fs::path &source, const fs::path &data, DownloadState &state) {
    fs::create_directories(data);
    if (fs::is_regular_file(source)) {
        unpack(source, data, state);
        return;
    }
    auto root = source;
    if (!clientReady(root))
        root /= "client";
    if (!clientReady(root))
        throw std::runtime_error("В выбранной папке нет localbox-controller");
    root = fs::canonical(root);
    const auto target = data / "client";
    if (fs::exists(target) && fs::equivalent(root, target))
        return;
    auto relative = fs::relative(data, root);
    if (relative.empty() || *relative.begin() != "..")
        throw std::runtime_error("Choose the client folder itself, not a parent of the LocalBox data folder");
    uint64_t bytes = 0;
    size_t count = 0;
    auto inspect = [&](const fs::path &destination, bool copy) {
        for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator();
             ++it) {
            if (state.cancel)
                throw std::runtime_error("Import cancelled");
            if (it->is_symlink())
                throw std::runtime_error(
                    "Client folder contains a symbolic link; copy regular client files instead");
            auto rel = fs::relative(it->path(), root);
            if (it->is_directory() &&
                (it->path().filename() == ".git" || it->path().filename() == "node_modules")) {
                it.disable_recursion_pending();
                continue;
            }
            if (!safeArchivePath(rel.generic_u8string()))
                throw std::runtime_error("Unsupported portable client path: " + rel.u8string());
            if (it->is_directory()) {
                if (copy)
                    fs::create_directories(destination / rel);
                continue;
            }
            if (!it->is_regular_file())
                throw std::runtime_error("Unsupported client file");
            if (!copy) {
                auto size = it->file_size();
                if (size > maxUnpacked - bytes || ++count > 300000)
                    throw std::runtime_error("Client folder exceeds limit");
                bytes += size;
            } else {
                fs::create_directories((destination / rel).parent_path());
                fs::copy_file(it->path(), destination / rel);
            }
        }
    };
    inspect({}, false);
    checkSpace(data, bytes);
    Stage stage(data);
    state.set("Копирую клиент…");
    inspect(stage.path, true);
    if (!clientReady(stage.path))
        throw std::runtime_error("Client folder is incomplete");
    commit(stage.path, target);
}
void downloadClient(const fs::path &data, DownloadState &state) {
    fs::create_directories(data);
    Stage staging(data);
    const auto checkout = staging.path / "checkout";
    auto runGit = [&](const std::vector<std::string> &arguments, const fs::path &cwd) {
        std::vector<std::string> command{"git", "-c", "http.sslVerify=true"};
        command.insert(command.end(), arguments.begin(), arguments.end());
        ChildProcess process;
        try {
            process.start(command, cwd, {{"GIT_LFS_SKIP_SMUDGE", "1"}, {"GIT_SSL_NO_VERIFY", "false"}});
        } catch (const std::exception &) {
            throw std::runtime_error("Для скачивания localbox-controller нужен Git в PATH");
        }
        while (process.running()) {
            if (state.cancel)
                throw std::runtime_error("Загрузка контроллера отменена");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (process.exitCode() != 0)
            throw std::runtime_error("Git не смог загрузить localbox-controller. Проверьте доступ к репозиторию");
    };
    state.set("Скачиваю localbox-controller…");
    runGit({"clone", "--depth=1", "--filter=blob:none", "--no-checkout", "--no-tags", "--no-recurse-submodules", "--",
            "https://github.com/zAsQwE/localbox-controller.git", checkout.u8string()}, staging.path);
    // Materialize the controller's web files without downloading audio or video blobs.
    std::string patterns = "!*\n*/\n";
    for (const char *extension : {"html", "js", "mjs", "css", "json", "svg", "png", "webp", "jpg", "jpeg",
                                  "gif", "ico", "ttf", "otf", "eot", "woff", "woff2", "webmanifest", "wasm"})
        patterns += std::string("*.") + extension + "\n";
    writeText(checkout / ".git/info/sparse-checkout", patterns, true);
    runGit({"-c", "core.sparseCheckout=true", "-c", "core.sparseCheckoutCone=false", "checkout", "--detach", "HEAD"}, checkout);
    importClient(checkout, data, state);
}
} // namespace lbx
