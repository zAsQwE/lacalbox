#include "static_client.hpp"
#include "files.hpp"
#include "third_party/json.hpp"
#include <algorithm>
#include <regex>

namespace lbx {
namespace {
// Some older Russian controllers force a navigation to their public portal.
// Adapt only the known loader and leave integrity-checked scripts intact.
bool adaptRussianLoader(const fs::path &root, const fs::path &script, Response &response) {
    const auto index = root / "index.html";
    if (!fs::is_regular_file(index) || fs::file_size(index) > 1024 * 1024 || fs::file_size(script) > 8 * 1024 * 1024)
        return false;
    const auto html = readText(index);
    static const std::regex loader(R"re(<script\b[^>]*\bsrc\s*=\s*(['"])/?script-0\.js\1[^>]*>)re",
                                   std::regex::icase);
    static const std::regex integrity(R"(\bintegrity\s*=)", std::regex::icase);
    auto tag = std::sregex_iterator(html.begin(), html.end(), loader);
    const auto end = std::sregex_iterator();
    if (tag == end)
        return false;
    for (; tag != end; ++tag)
        if (std::regex_search(tag->str(), integrity))
            return false;
    const auto source = readText(script);
    static const std::regex portal(R"re(function\s+checkjackboxru\s*\(\s*\)\s*\{\s*if\s*\(\s*window\.location\.hostname\s*!==?\s*(['"])jackbox\.ru\1\s*\)\s*\{\s*window\.location\.href\s*=\s*(['"])https://jackbox\.ru/\2\s*;?\s*\}\s*\})re");
    if (!std::regex_search(source, portal))
        return false;
    response.body = std::regex_replace(source, portal, "function checkjackboxru() {}");
    response.set("Cache-Control", "no-store");
    return true;
}
}
std::string contentType(const std::string &path) {
    auto ext = filePath(path).extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    static const std::map<std::string, std::string> types = {
        {".html", "text/html; charset=utf-8"},
        {".js", "application/javascript; charset=utf-8"},
        {".mjs", "application/javascript; charset=utf-8"},
        {".json", "application/json"},
        {".css", "text/css; charset=utf-8"},
        {".svg", "image/svg+xml"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".webp", "image/webp"},
        {".gif", "image/gif"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"},
        {".ttf", "font/ttf"},
        {".otf", "font/otf"},
        {".mp3", "audio/mpeg"},
        {".ogg", "audio/ogg"},
        {".wav", "audio/wav"},
        {".mp4", "video/mp4"},
        {".wasm", "application/wasm"},
        {".pem", "application/x-pem-file"}};
    auto it = types.find(ext);
    return it == types.end() ? "application/octet-stream" : it->second;
}
bool ClientFiles::installed() const {
    return !selected_.empty() && fs::is_regular_file(filePath(selected_) / "index.html") &&
           fs::is_directory(filePath(selected_) / "main");
}
bool ClientFiles::serve(const Request &request, Response &response) {
    if (request.method != "GET" && request.method != "HEAD")
        return false;
    if (request.path == "/localbox/endpoints.js") {
        // A runtime endpoint adapter. Downloaded JS and integrity attributes stay intact.
        // HTTPS/WSS requests remain HTTPS/WSS and use the local server's verified certificate.
        auto authority = request.host();
        auto host = authority.substr(0, authority.find(':'));
        auto secure = host + tls_.substr(tls_.find(':'));
        auto plain = host + http_.substr(http_.find(':'));
        response = Response::text(200,
                                  "(function(){'use strict';const secure=" + nlohmann::json(secure).dump() +
                                      ",plain=" + nlohmann::json(plain).dump() + R"JS(;
const hosts=new Set(['ecast.jackboxgames.com','ecast-prod-use2.jackboxgames.com','api.jackbox.tv','jackbox.tv','www.jackbox.tv','bundles.jackbox.tv','cdn.jackboxgames.com','blobcast.jackboxgames.com','blobcast.jackbox.tv','jackbox.ru','www.jackbox.ru','ecast.jackbox.ru','server.rujackbox.loamfy.com','jb-ecast.klucva.ru','jack.nevpn2.fenst4r.live','jack.fenst4r.live']);
function endpoint(value){try{const u=new URL(String(value),location.href);if(!hosts.has(u.hostname))return value;if(!['https:','wss:','http:','ws:'].includes(u.protocol))return value;u.host=['https:','wss:'].includes(u.protocol)?secure:plain;return u.href;}catch(e){return value;}}
const fetchOriginal=window.fetch;window.fetch=function(input,options){if(input instanceof Request){const mapped=endpoint(input.url);if(mapped!==input.url)input=new Request(mapped,input);}else input=endpoint(input);return fetchOriginal.call(this,input,options);};
const openOriginal=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(method,url,...rest){return openOriginal.call(this,method,endpoint(url),...rest);};
const OriginalSocket=window.WebSocket;window.WebSocket=class extends OriginalSocket{constructor(url,protocols){if(protocols===undefined)super(endpoint(url));else super(endpoint(url),protocols);}};
for(const [type,property] of [[HTMLScriptElement,'src'],[HTMLLinkElement,'href'],[HTMLImageElement,'src'],[HTMLMediaElement,'src']]){const descriptor=Object.getOwnPropertyDescriptor(type.prototype,property);if(descriptor&&descriptor.set)Object.defineProperty(type.prototype,property,{...descriptor,set(value){descriptor.set.call(this,endpoint(value));}});}
const setAttribute=Element.prototype.setAttribute;Element.prototype.setAttribute=function(name,value){return setAttribute.call(this,name,/^(src|href)$/i.test(name)?endpoint(value):value);};
})();
)JS",
                                  "application/javascript; charset=utf-8");
        response.set("Cache-Control", "no-store");
        return true;
    }
    auto decoded = urlDecode(request.path);
    if (decoded.empty() || decoded.front() != '/' || decoded.find('\\') != std::string::npos ||
        decoded.find('\0') != std::string::npos || decoded.find(':') != std::string::npos)
        return false;
    auto relative = filePath(decoded.substr(1));
    if (relative.empty())
        relative = "index.html";
    for (const auto &part : relative)
        if (part == ".." || (!part.empty() && part.u8string().front() == '.'))
            return false;
    std::vector<std::string> roots{selected_};
    roots.insert(roots.end(), fallbacks_.begin(), fallbacks_.end());
    for (const auto &root : roots) {
        if (root.empty())
            continue;
        std::error_code error;
        auto base = fs::canonical(filePath(root), error);
        if (error)
            continue;
        auto candidate = fs::weakly_canonical(base / relative, error);
        if (error || !fs::is_regular_file(candidate))
            continue;
        auto rel = fs::relative(candidate, base, error);
        if (error || rel.empty() || *rel.begin() == "..")
            continue;
        response.set("Content-Type", contentType(candidate.u8string()));
        if (relative == "index.html") {
            auto html = readText(candidate);
            auto end = html.find('>');
            auto head = html.find("<head");
            if (head != std::string::npos)
                end = html.find('>', head);
            const std::string adapter = "<script src=\"/localbox/endpoints.js\"></script>";
            if (end == std::string::npos)
                html = adapter + html;
            else
                html.insert(end + 1, adapter);
            response.body = html;
            response.set("Cache-Control", "no-store");
        } else if (relative != "script-0.js" || !adaptRussianLoader(base, candidate, response)) {
            response.file = candidate.u8string();
        }
        return true;
    }
    return false;
}
} // namespace lbx
