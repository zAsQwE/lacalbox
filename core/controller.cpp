#include "controller.hpp"
#include "static_client.hpp"
#include <regex>

namespace lbx {
namespace {
using json = nlohmann::json;
constexpr auto prefix = "/localbox/controller";
constexpr auto assetPrefix = "/localbox/assets/";

std::string value(const json &obj, const char *key) {
    if (!obj.is_object())
        return {};
    auto found = obj.find(key);
    return found != obj.end() && found->is_string() ? found->get<std::string>() : std::string{};
}

bool safePath(const std::string &path) {
    if (path.empty() || path.front() == '/' || path.find_first_of("\\:?#") != std::string::npos ||
        path.find('\0') != std::string::npos)
        return false;
    for (const auto &part : filePath(path))
        if (part.empty() || part.u8string().front() == '.')
            return false;
    return true;
}

std::string literal(const std::string &body, const char *key) {
    std::regex field(std::string(R"((?:^|[\s,{])["']?)") + key + R"re(["']?\s*:\s*("(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'))re");
    std::smatch match;
    if (!std::regex_search(body, match, field))
        return {};
    const auto raw = match[1].str();
    auto parsed = json::parse(raw, nullptr, false);
    return parsed.is_string() ? parsed.get<std::string>() : raw.substr(1, raw.size() - 2);
}

json list(const std::string &body, const char *key) {
    std::regex array(std::string("\\b") + key + R"(["']?\s*:\s*\[([^\]]*)\])");
    static const std::regex item(R"re(["']([^"']+)["'])re");
    std::smatch match;
    auto result = json::array();
    if (std::regex_search(body, match, array)) {
        const auto text = match[1].str();
        for (auto i = std::sregex_iterator(text.begin(), text.end(), item); i != std::sregex_iterator(); ++i)
            result.push_back((*i)[1].str());
    }
    return result;
}

bool readable(const fs::path &path, uint64_t limit) {
    std::error_code error;
    return fs::is_regular_file(path, error) && !error && fs::file_size(path, error) <= limit && !error;
}
}

fs::path Controller::resolve(const std::string &path, bool russian) const {
    if (root_.empty() || !safePath(path))
        return {};
    static const std::regex flat(R"(^(main/(?:pp\d+|ppad))-([^/]+)(/.*)$)");
    static const std::regex nested(R"(^(main/(?:pp\d+|ppad))/([^/]+)(/.*)$)");
    auto alternate = std::regex_replace(path, flat, "$1/$2$3");
    if (alternate == path)
        alternate = std::regex_replace(path, nested, "$1-$2$3");
    for (const auto &candidate : {russian ? value(assets_, path.c_str()) : std::string{},
                                 russian ? value(assets_, alternate.c_str()) : std::string{}, path, alternate}) {
        if (!safePath(candidate))
            continue;
        auto file = root_;
        bool linked = false;
        for (const auto &part : filePath(candidate)) {
            file /= part;
            if (fs::is_symlink(file)) {
                linked = true;
                break;
            }
        }
        if (!linked && fs::is_regular_file(file))
            return file;
    }
    return {};
}

void Controller::addVariant(const std::string &tag, const std::string &branch, const std::string &language,
                            const json &entry) {
    const auto base = value(entry, "base"), file = value(entry, "file");
    if (!safePath(base) || !safePath(file) || !entry.contains("css") || !entry["css"].is_array())
        return;
    const auto url = std::string(assetPrefix) + language + "/" + base + "/";
    bool available = !resolve(base + "/" + file, language == "ru").empty();
    auto css = json::array();
    for (const auto &style : entry["css"]) {
        if (!style.is_string() || !safePath(style.get_ref<const std::string &>()))
            return;
        const auto name = style.get<std::string>();
        available = available && !resolve(base + "/" + name, language == "ru").empty();
        css.push_back(url + name);
    }
    auto &list = variants_[tag];
    const auto id = language + ":" + branch;
    for (const auto &variant : list)
        if (variant["id"] == id)
            return;
    list.push_back({{"id", id}, {"label", language == "en" ? "Оригинал · English" :
                                                   branch == "main" ? "Основной перевод · Русский" : branch},
                    {"language", language}, {"name", value(entry, "name")}, {"available", available},
                    {"version", value(entry, "version")}, {"script", url + file}, {"css", css}});
}

void Controller::load(const fs::path &root, const std::string &language) {
    language_ = language;
    variants_.clear();
    logos_.clear();
    root_ = root;
    assets_ = games_ = json::object();
    if (!enabled() || !fs::is_directory(root_))
        return;
    const auto manifest = root_ / ".localbox-ru.json";
    if (readable(manifest, 16 * 1024 * 1024) && !fs::is_symlink(manifest)) {
        const auto metadata = json::parse(readText(manifest), nullptr, false);
        if (metadata.is_object()) {
            assets_ = metadata.value("files", json::object());
            const auto catalog = metadata.value("catalog", json::object());
            if (catalog.is_object()) {
                for (const auto &game : catalog.value("games", json::array()))
                    if (const auto tag = value(game, "tag"); !tag.empty())
                        games_[tag] = {{"name", value(game, "name")}, {"features", game.value("features", json::array())}};
                for (const auto &branch : catalog.value("branches", json::array())) {
                    const auto name = value(branch, "name");
                    if (name.empty())
                        continue;
                    const auto entries = branch.value("bundles", json::object());
                    if (entries.is_object())
                        for (const auto &[tag, entry] : entries.items())
                            addVariant(tag, name, "ru", entry);
                }
            }
        }
    }
    static const std::regex registryEntry(R"re((?:^|[,{}])\s*(?:"([^"\n]{1,100})"|'([^'\n]{1,100})'|([\w$-]{1,100}))\s*:\s*\{([^{}]{1,1600})\})re");
    static const std::regex gameEntry(R"(\{[^{}]{1,1400}\})");
    for (const auto &entry : fs::directory_iterator(root_)) {
        const auto name = entry.path().filename().u8string();
        if (entry.is_symlink() || entry.path().extension() != ".js" || name == "app.js" || name == "play.js" ||
            !readable(entry.path(), 8 * 1024 * 1024))
            continue;
        const auto bytes = readText(entry.path());
        for (auto i = std::sregex_iterator(bytes.begin(), bytes.end(), registryEntry); i != std::sregex_iterator(); ++i) {
            const auto text = (*i)[4].str();
            if (text.find("base") == std::string::npos || text.find("file") == std::string::npos)
                continue;
            const auto base = literal(text, "base"), file = literal(text, "file");
            if (base.rfind("main/", 0) != 0 || file.empty())
                continue;
            const auto tag = (*i)[1].matched ? (*i)[1].str() : (*i)[2].matched ? (*i)[2].str() : (*i)[3].str();
            addVariant(tag, "main", "en", {{"base", base}, {"file", file}, {"css", list(text, "css")},
                                            {"version", literal(text, "version")}});
        }
        for (auto i = std::sregex_iterator(bytes.begin(), bytes.end(), gameEntry); i != std::sregex_iterator(); ++i) {
            const auto text = i->str();
            if (text.find("directory") == std::string::npos || text.find("tag") == std::string::npos)
                continue;
            const auto tag = literal(text, "tag"), title = literal(text, "name");
            if (!tag.empty() && !title.empty()) {
                games_[tag]["english"] = title;
                games_[tag]["features"] = list(text, "features");
            }
        }
    }
    const auto connect = bundle("@connect", "en:main");
    static const std::regex tv(R"re(\.logo(?:\[[^\]]+\])?\s*\{[^}]*?background-image:\s*url\((["'])data:image/svg\+xml,([\s\S]*?)\1\))re");
    static const std::regex games(R"re(\.bottom-logo[^{]*\{[^}]*?background-image:\s*url\(["']?/([^)'"\s]+))re");
    for (const auto &css : connect.value("css", json::array())) {
        const auto source = resolve(css.get<std::string>().substr(std::string(assetPrefix).size() + 3));
        if (source.empty())
            continue;
        const auto text = readText(source);
        std::smatch match;
        if (std::regex_search(text, match, tv))
            logos_["tv"] = urlDecode(match[2].str());
        if (std::regex_search(text, match, games)) {
            const auto logo = resolve(match[1].str());
            if (!logo.empty() && logo.extension() == ".svg")
                logos_["games"] = readText(logo);
        }
    }
}

json Controller::variants(const std::string &tag) const {
    auto found = variants_.find(tag);
    return found == variants_.end() ? json::array() : found->second;
}

json Controller::game(const std::string &tag) const {
    return games_.value(tag, json::object());
}

json Controller::bundle(const std::string &tag, const std::string &id) const {
    const auto found = variants_.find(tag);
    if (found != variants_.end())
        for (const auto &entry : found->second)
            if (entry["id"] == id && entry["available"] == true)
                return entry;
    return json::object();
}

bool Controller::serve(const Request &request, Response &response) const {
    if (!enabled() || (request.method != "GET" && request.method != "HEAD"))
        return false;
    const auto &path = request.path;
    std::string name;
    bool gameAsset = false;
    bool russian = false;
    if (path == "/" || path == "/index.html" || path == prefix || path == std::string(prefix) + "/")
        name = "index.html";
    else if (path.rfind(std::string(prefix) + "/", 0) == 0) {
        name = path.substr(std::string(prefix).size() + 1);
        if (name == "language.js")
            response = Response::text(200, "window.__LOCALBOX_CONTROLLER_CONFIG__=" +
                          json{{"language", language_}}.dump() + ";", contentType("language.js"));
        else if (name == "play")
            name = "play.html";
        else if (name == "branding/tv.svg" || name == "branding/games.svg") {
            const auto logo = logos_.find(name.substr(9, name.size() - 13));
            if (logo != logos_.end())
                response = Response::text(200, logo->second, "image/svg+xml");
        } else if (name != "app.js" && name != "style.css" && name != "play.js")
            name.clear();
    } else if (path.rfind(assetPrefix, 0) == 0) {
        const auto offset = std::string(assetPrefix).size();
        const auto locale = path.substr(offset, 3);
        if (locale == "ru/" || locale == "en/") {
            russian = locale == "ru/";
            gameAsset = true;
            name = urlDecode(path.substr(offset + 3));
        }
    } else if (path == "/favicon.ico" || path == "/manifest.webmanifest")
        name = path.substr(1);
    else
        return false;
    if (response.body.empty()) {
        const auto file = resolve(name, russian);
        if (file.empty()) {
            response = Response::text(404, "Not found");
            return true;
        }
        response.set("Content-Type", contentType(file.u8string()));
        const auto ext = file.extension();
        if (name == "play.html") {
            response.body = readText(file);
            response.set("Content-Security-Policy", "media-src 'self' blob: data:");
            const auto end = response.body.find("<script");
            if (end != std::string::npos)
                response.body.insert(end, "<script src=\"/localbox/endpoints.js\"></script>\n");
        } else if (gameAsset && (ext == ".js" || ext == ".mjs" || ext == ".css") && readable(file, 16 * 1024 * 1024)) {
            static const std::regex absoluteAsset(R"re((["'`(])/(main|mods|the_box|assets|images|general|true_translation|box|test|tdot)/)re");
            const auto assetRoot = std::string(assetPrefix) + (russian ? "ru/" : "en/");
            response.body = std::regex_replace(readText(file), absoluteAsset, "$1" + assetRoot + "$2/");
        } else
            response.file = file.u8string();
    }
    response.set("X-Content-Type-Options", "nosniff");
    response.set("Cache-Control", "no-store");
    return true;
}
} // namespace lbx
