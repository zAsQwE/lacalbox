// Socket.IO 0.9 / Blobcast adapter over the same room and entity engine.
#include "engine.hpp"
#include "files.hpp"
#include <algorithm>
#include <cctype>
namespace lbx {
namespace {
std::string value(const json &object, const char *key) {
    return object.is_object() && object.contains(key) && object[key].is_string()
               ? object[key].get<std::string>()
               : "";
}
bool identifier(const std::string &input) {
    if (input.empty() || input.size() > 128)
        return false;
    for (unsigned char c : input)
        if (c < 32 || c == 127)
            return false;
    return true;
}
bool fileIdentifier(const std::string &input) {
    return !input.empty() && input.size() < 128 &&
           std::all_of(
               input.begin(), input.end(),
               [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; });
}
} // namespace
void Engine::sendBlob(const ClientPtr &client, const json &payload) {
    if (client && client->send && !payload.empty())
        client->send("5:::" + json{{"name", "msg"}, {"args", json::array({payload})}}.dump(
                                  -1, ' ', false, json::error_handler_t::replace));
}
void Engine::blobcastConnect(const ClientPtr &client) {
    client->server = "blobcast";
    client->send("1::");
}
void Engine::translateBlob(const ClientPtr &c, Room *r, const json &message) {
    if (!r)
        return;
    auto op = value(message, "opcode");
    auto body = message.value("result", json::object());
    json output = {{"type", "Event"}, {"roomId", r->code}};
    if (op == "client/connected") {
        if (value(body, "role") != "player")
            return;
        output["event"] = body.value("reconnect", false) ? "CustomerRejoinedRoom" : "CustomerJoinedRoom";
        output["customerUserId"] = body.value("userId", json(nullptr));
        output["customerName"] = body.value("name", "");
        output["options"] = {
            {"roomcode", ""}, {"name", body.value("name", "")}, {"email", ""}, {"phone", ""}};
    } else if (op == "client/disconnected" || op == "client/kicked") {
        if (value(body, "role") != "player")
            return;
        output["event"] = "CustomerLeftRoom";
        output["customerUserId"] = userIdOf(*r, body.value("id", 0));
    } else if (op == "client/send") {
        output["event"] = "CustomerMessage";
        output["userId"] = userIdOf(*r, body.value("from", 0));
        output["message"] = body.value("body", json(nullptr));
    } else if (op == "client/welcome") {
        if (c->isHost)
            return;
        output = {
            {"type", "Result"},
            {"action", "JoinRoom"},
            {"success", true},
            {"initial", !body.value("reconnect", false)},
            {"roomId", r->code},
            {"joinType", "player"},
            {"userId", c->userId},
            {"options", {{"roomcode", ""}, {"name", body.value("name", "")}, {"email", ""}, {"phone", ""}}}};
    } else if (op == "room/exit")
        output["event"] = "RoomDestroyed";
    else if (op == "object") {
        auto key = value(body, "key");
        if (key.rfind("bc:", 0) != 0)
            return;
        output["event"] = key == "bc:room" ? "RoomBlobChanged" : "CustomerBlobChanged";
        output["blob"] = body.value("val", json(nullptr));
    } else
        return;
    sendBlob(c, output);
}
void Engine::blobcastMessage(const ClientPtr &c, const std::string &text) {
    if (text.rfind("0::", 0) == 0) {
        disconnect(c);
        if (c->close)
            c->close();
        return;
    }
    if (text.rfind("5:::", 0) != 0)
        return;
    auto packet = json::parse(text.substr(4), nullptr, false);
    if (!packet.is_object()) {
        c->send("-1::");
        return;
    }
    auto args = packet.value("args", json::array());
    if (!args.is_array())
        args = json::array({args});
    for (const auto &message : args) {
        if (!message.is_object())
            continue;
        try {
            if (!blobcastAction(c, message))
                c->send("-1::");
        } catch (const std::exception &) {
            c->send("-1::");
        }
    }
}
bool Engine::blobcastAction(const ClientPtr &c, const json &message) {
    auto action = value(message, "action");
    if (action == "CreateRoom") {
        auto user = value(message, "userId"), app = value(message, "appId");
        if (c->isHost || c->isPlayer || !identifier(user) || !identifier(app))
            return false;
        for (auto &[code, existing] : rooms_)
            if (existing->blobcast && existing->hostUserId == user && existing->appId == app &&
                existing->host && !existing->host->connected) {
                connect(*existing, c, user, "", "host");
                sendBlob(c, {{"type", "Result"}, {"action", action}, {"success", true}, {"roomId", code}});
                return true;
            }
        json params = message.value("options", json::object());
        if (!params.is_object())
            return false;
        params["appId"] = app;
        params["userId"] = user;
        auto created = createRoom(params, serverUrl);
        if (!created.value("ok", false))
            return false;
        auto code = created["body"]["code"].get<std::string>();
        Room *r = room(code);
        r->blobcast = true;
        setEntity(*r, "object", "bc:room", json::array({"r *"}), {{"val", json::object()}});
        connect(*r, c, user, "", "host");
        sendBlob(c, {{"type", "Result"}, {"action", action}, {"success", true}, {"roomId", code}});
        return true;
    }
    if (action == "JoinRoom") {
        if (c->isHost || c->isPlayer)
            return false;
        auto r = room(value(message, "roomId"));
        auto user = value(message, "userId"), name = value(message, "name");
        if (!r || !r->host || !r->host->connected || !identifier(user) || name.empty() || name.size() > 64 ||
            message.value("joinType", std::string("player")) != "player")
            return false;
        auto known = findByUserId(*r, user);
        if (known && known->role != "player")
            return false;
        if (std::find(r->banned.begin(), r->banned.end(), user) != r->banned.end() ||
            (!r->password.empty() && value(message, "password") != r->password) ||
            ((!known) && (r->locked || isFull(*r))))
            return false;
        connect(*r, c, user, name, "player");
        for (const auto &key : {std::string("bc:room"), "bc:customer:" + user})
            if (r->entities.count(key))
                sendTo(*r, c->profileId, {{"opcode", "object"}, {"result", getBody(*r, key)}});
        return true;
    }
    auto r = room(c->roomCode);
    if (!r)
        return false;
    auto self = findByUserId(*r, c->userId);
    if (!self || self->client != c)
        return false;
    auto result = [&](json fields = json::object()) {
        fields["type"] = "Result";
        fields["action"] = action;
        fields["success"] = true;
        fields["roomId"] = r->code;
        sendBlob(c, fields);
    };
    if (action == "SendMessageToRoomOwner") {
        if (!c->isPlayer || !r->host || !r->host->connected)
            return false;
        sendToHost(*r,
                   {{"opcode", "client/send"},
                    {"result", {{"from", c->profileId}, {"body", message.value("message", json(nullptr))}}}});
        return true;
    }
    if (!c->isHost)
        return false;
    if (action == "SetRoomBlob" || action == "SetCustomerBlob") {
        std::string key = "bc:room";
        json acl = json::array({"r *"});
        if (action == "SetCustomerBlob") {
            auto target = findByUserId(*r, value(message, "customerUserId"));
            if (!target || target->role != "player")
                return false;
            key = "bc:customer:" + target->userId;
            acl = json::array({"r id:" + std::to_string(target->profileId)});
        }
        auto blob = message.value("blob", json(nullptr));
        setEntity(*r, "object", key, acl, {{"val", blob}});
        if (key == "bc:room" && blob.is_object()) {
            auto state = value(blob, "state");
            if (blob.value("gameFinished", false) || state == "Lobby" || state == "lobby" ||
                state == "PostGame")
                r->gameStarted = false;
        }
        notify(*r, key, false, 0);
        result();
        return true;
    }
    if (action == "LockRoom") {
        r->locked = true;
        r->gameStarted = true;
        result();
        return true;
    }
    if (action == "StartSession" || action == "GetSessionStatus" || action == "StopSession") {
        auto module = value(message, "module"), name = value(message, "name");
        json response = json::object();
        auto options = message.value("options", json::object());
        if (action == "StartSession") {
            if (module == "audience") {
                r->audienceEnabled = true;
                if (!r->entities.count("audience"))
                    createEntity(*r, "audience/pn-counter", "audience", json::array({"r *"}),
                                 {{"count", r->audienceCount}});
            } else if (module == "vote") {
                auto values = options.value("choices", json::array());
                json choices = json::object();
                if (values.is_array())
                    for (const auto &choice : values) {
                        auto key = choice.is_string() ? choice.get<std::string>() : choice.dump();
                        choices[key] = 0;
                    }
                else if (values.is_object())
                    choices = values;
                createEntity(*r, "audience/count-group", name, json::array({"rw role:audience"}),
                             {{"choices", choices}});
            } else if (module == "comment")
                createEntity(*r, "audience/text-ring", name, json::array({"rw role:audience"}),
                             {{"elements", json::array()}, {"limit", options.value("maxComments", 1000)}});
        }
        if (module == "audience")
            response = {{"count", r->audienceCount}};
        else if (action != "StartSession") {
            auto entity = getBody(*r, name);
            if (module == "vote" && entity.is_object())
                response = entity.value("choices", json::object());
            else if (module == "comment")
                response = {{"comments",
                             entity.is_object() ? entity.value("elements", json::array()) : json::array()}};
        }
        if (action == "StopSession" && module != "audience")
            r->entities.erase(name);
        result({{"module", module}, {"name", name}, {"response", response}});
        return true;
    }
    return true; // Unknown legacy messages are ignored without disconnecting the game.
}
bool Engine::blobcastHttp(const Request &request, Response &response) {
    const auto &path = request.path;
    auto authority = request.host().empty() ? serverUrl : request.host();
    auto answer = [&](int code, const json &body) {
        response = Response::json(code, body.dump(-1, ' ', false, json::error_handler_t::replace));
        return true;
    };
    if (path == "/crossdomain.xml") {
        response = Response::text(
            200,
            "<cross-domain-policy><allow-access-from domain=\"*\" to-ports=\"*\" /></cross-domain-policy>",
            "application/xml");
        return true;
    }
    if (path == "/socket.io/1" || path == "/socket.io/1/") {
        response = Response::text(200, makeToken() + ":60:60:websocket,flashsocket");
        return true;
    }
    if (path == "/room" && request.method == "GET")
        return answer(200, {{"create", true},
                            {"server", blobcastDiscoveryHost.empty() ? authority : blobcastDiscoveryHost}});
    if (path.rfind("/room/", 0) == 0 && request.method == "GET") {
        auto r = room(path.substr(6));
        if (!r || !r->host || !r->host->connected)
            return answer(404, {{"success", false}, {"error", "Invalid Room Code"}});
        auto user = request.params.find("userId");
        bool known = user != request.params.end() && findByUserId(*r, user->second);
        auto join =
            (r->locked || isFull(*r)) && !known ? (r->audienceEnabled ? "audience" : "full") : "player";
        return answer(200, {{"roomid", r->code},
                            {"server", authority},
                            {"apptag", r->appTag},
                            {"appid", r->appId},
                            {"numAudience", r->audienceCount},
                            {"audienceEnabled", r->audienceEnabled},
                            {"joinAs", join},
                            {"requiresPassword", !r->password.empty()}});
    }
    if (path == "/accessToken" && request.method == "POST") {
        auto body = json::parse(request.body, nullptr, false);
        if (!body.is_object())
            return answer(400, {{"success", false}, {"error", "Invalid JSON"}});
        auto r = room(value(body, "roomId"));
        if (!r || r->hostUserId != value(body, "userId") || r->appId != value(body, "appId"))
            return answer(403, {{"success", false}, {"error", "Invalid room owner"}});
        return answer(200, {{"success", true}, {"accessToken", r->token}});
    }
    if (path == "/artifact" && request.method == "POST") {
        auto body = json::parse(request.body, nullptr, false);
        if (!body.is_object() || !body.contains("blob") || !identifier(value(body, "categoryId")))
            return answer(400, {{"success", false}, {"error", "Invalid artifact"}});
        auto category = value(body, "categoryId"), id = createArtifact(category, body["blob"]);
        return answer(200, {{"success", true},
                            {"artifactId", id},
                            {"categoryId", category},
                            {"rootId", "jbg-blobcast-artifacts"}});
    }
    if (path.rfind("/artifact/", 0) == 0 && request.method == "GET") {
        auto part = path.substr(10);
        auto slash = part.find('/');
        if (slash == std::string::npos)
            return answer(404, {{"success", false}});
        auto category = part.substr(0, slash), id = part.substr(slash + 1);
        if (!fileIdentifier(category) || !fileIdentifier(id))
            return answer(404, {{"success", false}});
        auto file = filePath(storageDir) / "artifacts" / (category + "_" + id + ".json");
        if (!fs::is_regular_file(file))
            return answer(404, {{"success", false}});
        return answer(200, json::parse(readText(file)));
    }
    if (path == "/storage/content" && request.method == "POST") {
        auto body = json::parse(request.body, nullptr, false);
        if (!body.is_object() || !identifier(value(body, "appId")) ||
            !identifier(value(body, "categoryId")) || !identifier(value(body, "userId")))
            return answer(400, {{"success", false}, {"error", "Invalid content"}});
        auto id = makeCode() + makeCode();
        id.resize(7);
        auto result = body;
        result["contentId"] = id;
        result["success"] = true;
        result["downloads"] = 0;
        result["createdTime"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
        writeText(filePath(storageDir) / "content" / (id + ".json"), result.dump());
        return answer(200, result);
    }
    if (path.rfind("/storage/content/", 0) == 0 && request.method == "GET") {
        auto id = path.substr(17);
        if (id.size() != 7 || !std::all_of(id.begin(), id.end(), [](char c) { return c >= 'A' && c <= 'Z'; }))
            return answer(404, {{"success", false}});
        auto file = filePath(storageDir) / "content" / (id + ".json");
        if (!fs::is_regular_file(file))
            return answer(404, {{"success", false}});
        return answer(200, json::parse(readText(file)));
    }
    return false;
}
} // namespace lbx
