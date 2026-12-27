"use strict";
// Test-only hosts/controllers; no installed Jackbox game or game directory is modified.
const { test, after } = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs"), path = require("node:path"), os = require("node:os");
const http = require("node:http"), https = require("node:https"), net = require("node:net");
const { spawn } = require("node:child_process");
const WS = require("ws");
const binary = process.env.LOCALBOX_CPP_BINARY || path.resolve(__dirname, "../build-linux/lacalbox");
const root = fs.mkdtempSync(path.join(os.tmpdir(), "lacalbox тест "));
const processes = new Set(), sockets = new Set();
after(async () => {
    for (const ws of sockets) ws.terminate();
    for (const p of processes) { p.child.kill("SIGTERM"); await p.exited; }
    fs.rmSync(root, { recursive: true, force: true });
});
const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
async function freePort() {
    const server = net.createServer(); await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const port = server.address().port; await new Promise((r) => server.close(r));
    return [38202, 38203].includes(port) ? freePort() : port;
}
function clientFixture(folder) {
    fs.mkdirSync(path.join(folder, "main"), { recursive: true });
    const source = 'window.fixture={url:"https://ecast.jackboxgames.com/api",socket:"wss://ecast.jackboxgames.com"};';
    fs.writeFileSync(path.join(folder, "main/game.js"), source);
    fs.writeFileSync(path.join(folder, "index.html"), '<html><head><script src="/localbox/controller/app.js"></script></head><body>Fixture</body></html>');
    fs.writeFileSync(path.join(folder, "play.html"), '<html><head><script src="/localbox/controller/play.js"></script></head></html>');
    for (const name of ["app.js", "play.js", "style.css"]) fs.writeFileSync(path.join(folder, name), "/* fixture */");
    fs.writeFileSync(path.join(folder, "registry.js"), 'const bundles={test:{base:"main",file:"game.js",css:[]},fibbage2:{base:"main/pp2-fibbage2",file:"game.js",css:[]}}; const games=[{tag:"test",name:"Fixture Game",directory:"test"}];');
    fs.writeFileSync(path.join(folder, ".localbox-ru.json"), JSON.stringify({ catalog: { games: [{ tag: "test", name: "Игра" }], branches: [{ name: "main", bundles: { test: { base: "main", file: "game.js", css: [] } } }] } }));
    return { source };
}
async function folder(name, configured = true) {
    const dir = path.join(root, name); fs.mkdirSync(dir, { recursive: true });
    const executable = path.join(dir, process.platform === "win32" ? "lacalbox.exe" : "lacalbox");
    fs.copyFileSync(binary, executable); fs.chmodSync(executable, 0o755);
    const data = path.join(dir, "localbox"); fs.mkdirSync(data);
    const fixture = clientFixture(path.join(data, "client"));
    const config = { version: 1, configured, client: "client", qr: false, host: "127.0.0.1", http_port: await freePort(), tls_port: await freePort(), autostart: true };
    if (configured) fs.writeFileSync(path.join(data, "settings.json"), JSON.stringify(config));
    return { dir, executable, data, config, fixture };
}
function start(context, args = ["--server", "--no-terminal"], input) {
    const child = spawn(context.executable, args, { cwd: root, stdio: [input === undefined ? "ignore" : "pipe", "pipe", "pipe"] });
    if (input !== undefined) child.stdin.end(input);
    const p = { child, output: "", done: false };
    child.stdout.on("data", (d) => p.output += d); child.stderr.on("data", (d) => p.output += d);
    p.exited = new Promise((resolve) => child.once("exit", (code, signal) => { p.done = true; processes.delete(p); resolve({ code, signal }); }));
    processes.add(p); return p;
}
async function waitFor(p, text) {
    for (let i = 0; i < 500; i++) { if (p.output.includes(text)) return; if (p.done) break; await pause(30); }
    throw Error("Missing " + text + "\n" + p.output);
}
async function stop(p) { p.child.kill("SIGTERM"); assert.equal((await p.exited).code, 0, p.output); }
function request(url, options = {}, body) {
    return new Promise((resolve, reject) => {
        const headers = { ...options.headers }; if (body !== undefined) { headers["content-type"] = "application/json"; headers["content-length"] = Buffer.byteLength(JSON.stringify(body)); }
        const transport = url.startsWith("https:") ? https : http;
        const r = transport.request(url, { ...options, headers }, (response) => {
            let text = ""; response.on("data", (d) => text += d); response.on("end", () => resolve({ status: response.statusCode, text, json: () => JSON.parse(text), headers: response.headers }));
        });
        r.on("error", reject); if (body !== undefined) r.write(JSON.stringify(body)); r.end();
    });
}
function socket(url, ca) {
    const ws = new WS(url, { ca }); sockets.add(ws); ws.on("close", () => sockets.delete(ws));
    let inbox = [], waiters = [], seq = 0;
    ws.on("message", (bytes) => {
        const raw = bytes.toString(); let message;
        try { message = raw.startsWith("5:::") ? JSON.parse(raw.slice(4)).args[0] : JSON.parse(raw); } catch { message = raw; }
        const match = waiters.findIndex((w) => w.match(message));
        if (match >= 0) { const w = waiters.splice(match, 1)[0]; clearTimeout(w.timer); w.resolve(message); } else inbox.push(message);
    });
    ws.on("error", () => {});
    const next = (match) => {
        if (typeof match === "string") { const name = match; match = (m) => m && (m.opcode === name || m.action === name || m.event === name || m === name); }
        const index = inbox.findIndex(match); if (index >= 0) return Promise.resolve(inbox.splice(index, 1)[0]);
        return new Promise((resolve, reject) => { const w = { match, resolve }; w.timer = setTimeout(() => { waiters = waiters.filter((v) => v !== w); reject(Error("Message timeout; inbox=" + JSON.stringify(inbox))); }, 5000); waiters.push(w); });
    };
    return { ws, next, op(opcode, params = {}) { const n = ++seq; ws.send(JSON.stringify({ opcode, params, seq: n })); return next((m) => m.re === n); }, blob(action, fields = {}) { ws.send("5:::" + JSON.stringify({ name: "msg", args: [{ action, ...fields }] })); return next(action); } };
}

test("Ecast works over verified TLS, isolates private entities, and hides QR after start", { timeout: 30000 }, async () => {
    const c = await folder("protocol"); const p = start(c); await waitFor(p, "READY ");
    const ca = fs.readFileSync(path.join(c.data, "certs/ca.pem")); const base = `https://127.0.0.1:${c.config.tls_port}`;
    await assert.rejects(request(base));
    await assert.rejects(request(base, { ca, servername: "wrong.invalid" }));
    assert.equal((await request(base.replace("https:","http:") + "/room")).json().create,true);
    const created = (await request(base + "/api/v2/rooms", { ca, method: "POST" }, { userId: "host", appTag: "test" })).json().body;
    const host = socket(base.replace("https", "wss") + `/api/v2/rooms/${created.code}/play?role=host&user-id=host&host-token=${created.token}`, ca);
    await host.next("client/welcome");
    const player = socket(base.replace("https", "wss") + `/api/v2/rooms/${created.code}/play?role=player&user-id=player&name=Игрок`, ca);
    await player.next("client/welcome");
    assert.equal((await host.op("object/create", { key: "public", val: "hello", acl: ["r *"] })).opcode, "ok");
    assert.equal((await player.next("object")).result.val, "hello");
    await host.op("object/create", { key: "secret", val: "private", acl: [] });
    assert.equal((await player.op("object/get", { key: "secret" })).opcode, "error");
    const state = (await request(base + "/localbox/status", { ca })).json(); assert.equal(state.rooms[0].qrVisible, true);
    await host.op("game/started"); assert.equal((await request(base + "/localbox/qr.svg", { ca })).status, 404);
    await host.op("game/ended"); assert.match((await request(base + "/localbox/qr.svg", { ca })).text, /<svg/);
    assert.match((await request(base, { ca })).text, /localbox\/controller\/app\.js/);
    const play = (await request(base + "/localbox/controller/play", { ca })).text;
    assert.ok(play.indexOf("/localbox/endpoints.js") < play.indexOf("/localbox/controller/play.js"));
    const roomUrl = base + "/localbox/controller/rooms/" + created.code;
    assert.equal((await request(roomUrl, { ca })).json().name, "Игра");
    const bundle = (await request(base + `/localbox/controller/bundle?code=${created.code}&variant=ru%3Amain`, { ca })).json();
    assert.equal(bundle.game.appTag, "test");
    assert.equal((await request(base + bundle.script, { ca })).text, c.fixture.source);
    assert.equal((await request(base + "/localbox/ca-key.pem", { ca })).status, 404);
    await stop(p); host.ws.terminate(); player.ws.terminate();
    const savedCa = fs.readFileSync(path.join(c.data, "certs/ca.pem"));
    const moved = path.join(root, "перенесённая папка"); fs.renameSync(c.dir, moved); c.dir = moved; c.data = path.join(moved, "localbox"); c.executable = path.join(moved, path.basename(c.executable));
    const again = start(c); await waitFor(again, "READY "); assert.deepEqual(fs.readFileSync(path.join(c.data, "certs/ca.pem")), savedCa); await stop(again);
});

test("Detects Blobcast from game configs and bridges legacy hosts to Ecast controllers", { timeout: 30000 }, async () => {
    const c = await folder("Renamed Blobcast game folder");
    c.config.tls_port = 38202;
    fs.writeFileSync(path.join(c.data, "settings.json"), JSON.stringify(c.config));
    const localGame = path.join(c.dir, "games", "Fibbage2");
    fs.mkdirSync(localGame, { recursive: true });
    fs.writeFileSync(path.join(localGame, "jbg.config.jet"), '{"serverUrl":"blobcast.jackboxgames.com"}');
    const stub = path.join(c.dir, "game.cjs");
    fs.writeFileSync(stub, `setInterval(() => { if (require('node:fs').existsSync('stop')) process.exit(0); }, 100);`);
    const p = start(c, ["--no-terminal", "--steam", process.execPath, stub]);
    await waitFor(p, "Game started");
    const ca = fs.readFileSync(path.join(c.data, "certs/ca.pem")); const base = `https://127.0.0.1:${c.config.tls_port}`;
    const discovery = (await request(base + "/room", { ca })).json();
    assert.deepEqual(discovery, { create: true, server: "127.0.0.1" });
    const legacy = `http://${discovery.server}:38202`;
    const legacyHandshake = (await request(legacy + "/socket.io/1/", { method: "POST" })).text;
    assert.match(legacyHandshake, /^[a-f0-9]+:60:60:websocket,flashsocket$/);
    const legacyHost = socket(legacy.replace("http", "ws") + "/socket.io/1/flashsocket/" + legacyHandshake.split(":")[0]);
    await legacyHost.next("1::");
    legacyHost.ws.close();
    const hostBase = `https://${discovery.server}:38203`;
    await assert.rejects(request(hostBase + "/socket.io/1"));
    const handshake = (await request(hostBase + "/socket.io/1", { ca })).text;
    assert.match(handshake, /^[a-f0-9]+:60:60:websocket,flashsocket$/);
    const hostSocket = hostBase.replace("https", "wss") + "/socket.io/1/websocket/";
    const host = socket(hostSocket + handshake.split(":")[0], ca); await host.next("1::");
    const created = await host.blob("CreateRoom", { appId: "fibbage-test", userId: "blob-host" }); const code = created.roomId;
    const player = socket(base.replace("https", "wss") + `/api/v2/rooms/${code}/play?role=player&user-id=modern&name=Tim`, ca);
    const welcome = await player.next("client/welcome"); assert.ok(welcome.result.entities["bc:customer:modern"]);
    assert.equal((await host.next("CustomerJoinedRoom")).customerUserId, "modern");
    await host.blob("SetRoomBlob", { blob: { state: "EnterLie", question: "Question ____?" } });
    assert.equal((await player.next((m) => m.opcode === "object" && m.result.key === "bc:room")).result.val.question, "Question ____?");
    await host.blob("SetCustomerBlob", { customerUserId: "modern", blob: { state: "ChooseLie", choices: ["A", "B"] } });
    assert.deepEqual((await player.next((m) => m.opcode === "object" && m.result.key === "bc:customer:modern")).result.val.choices, ["A", "B"]);
    await player.op("client/send", { to: 1, body: { action: "choose", choice: 1 } });
    const message = await host.next("CustomerMessage"); assert.equal(message.userId, "modern"); assert.equal(message.message.choice, 1);
    host.ws.close(); await new Promise((r) => host.ws.once("close", r));
    const resumed = socket(hostSocket + "reconnect", ca); await resumed.next("1::");
    assert.equal((await resumed.blob("CreateRoom", { appId: "fibbage-test", userId: "blob-host" })).roomId, code);
    const ecast = (await request(base + "/api/v2/rooms", { ca, method: "POST" }, {
        userId: "ecast-host", appTag: "ecast-fixture",
    })).json().body;
    const ecastHost = socket(base.replace("https", "wss") +
        `/api/v2/rooms/${ecast.code}/play?role=host&user-id=ecast-host&host-token=${ecast.token}`, ca);
    await ecastHost.next("client/welcome");
    fs.writeFileSync(path.join(c.dir, "stop"), "");
    assert.equal((await p.exited).code, 0, p.output);
    resumed.ws.terminate(); player.ws.terminate(); ecastHost.ws.terminate();
});

test("Linux Pack 3 opens TriviaDeath from its menu path without writing to the installed game", { skip: process.platform !== "linux", timeout: 30000 }, async () => {
    const c = await folder(path.join("case-sensitive", "The Jackbox Party Pack 3"));
    const game = path.join(c.dir, "games", "triviadeath");
    const configSource = '{"serverUrl":"blobcast.jackboxgames.com"}\n';
    fs.mkdirSync(game, { recursive: true });
    fs.writeFileSync(path.join(game, "triviadeath.swf"), "movie fixture");
    fs.writeFileSync(path.join(game, "jbg.config.jet"), configSource);
    fs.writeFileSync(path.join(c.dir, "jbg.config.jet"), configSource);
    const result = path.join(c.data, "result.json");
    fs.writeFileSync(path.join(c.dir, "TJPP3_OpenGL"), `#!/usr/bin/env node
const fs = require('node:fs');
const root = JSON.parse(fs.readFileSync('jbg.config.jet', 'utf8'));
const movie = fs.readFileSync('games/TriviaDeath/triviadeath.swf', 'utf8');
const config = JSON.parse(fs.readFileSync('games/TriviaDeath/jbg.config.jet', 'utf8'));
const installed = fs.readFileSync(process.argv[3], 'utf8');
fs.writeFileSync(process.argv[2], JSON.stringify({cwd: process.cwd(), root, movie, config, installed}));
`, { mode: 0o755 });
    fs.writeFileSync(path.join(c.data, "settings.json"), JSON.stringify({
        ...c.config, game: "TJPP3_OpenGL", game_args: [result, path.join(game, "jbg.config.jet")],
    }));
    const p = start(c, ["--no-terminal"]);
    assert.equal((await p.exited).code, 0, p.output);
    const ran = JSON.parse(fs.readFileSync(result));
    const expected = { serverUrl: `127.0.0.1:${c.config.tls_port}` };
    assert.deepEqual(ran.root, expected);
    assert.deepEqual(ran.config, expected);
    assert.equal(ran.movie, "movie fixture");
    assert.equal(ran.installed, configSource);
    assert.equal(fs.readFileSync(path.join(c.dir, "jbg.config.jet"), "utf8"), configSource);
    assert.ok(!fs.existsSync(path.join(c.dir, "games", "TriviaDeath")));
    assert.equal(path.dirname(ran.cwd), c.data);
    assert.ok(!fs.existsSync(ran.cwd));
});

test("single controller preserves the saved language and streams host departures", { timeout: 30000 }, async () => {
    const c = await folder("unified controller");
    clientFixture(path.join(c.data, "client-ru"));
    fs.writeFileSync(path.join(c.data, "client-ru", "index.html"), "previous controller");
    const p = start(c); await waitFor(p, "READY ");
    const base = `http://127.0.0.1:${c.config.http_port}`;
    assert.match((await request(base + "/localbox/controller/language.js")).text, /"language":"en"/);
    assert.match((await request(base)).text, /Fixture/);
    assert.equal((await request(base + "/localbox/assets/ru/%2e%2e/settings.json")).status, 404);
    const created = (await request(base + "/api/v2/rooms", { method: "POST" }, { userId: "host", appTag: "test" })).json().body;
    const host = socket(base.replace("http", "ws") + `/api/v2/rooms/${created.code}/play?role=host&user-id=host&host-token=${created.token}`);
    await host.next("client/welcome");
    await new Promise((resolve, reject) => {
        let observed = "";
        const events = http.get(base + `/localbox/controller/rooms/${created.code}/events`, (response) => {
            response.on("data", bytes => {
                observed += bytes;
                if (observed.includes('"hostConnected":true')) host.ws.close();
                if (observed.includes('"hostConnected":false')) { events.destroy(); resolve(); }
            });
        });
        events.on("error", reject);
        events.setTimeout(5000, () => events.destroy(Error("Host presence stream timed out")));
    });
    await stop(p);
});

function setupArgs(c) {
    return ["--setup", "--server", "--no-terminal", "--host", "127.0.0.1", "--port", String(c.config.http_port), "--tls-port", String(c.config.tls_port)];
}
function savedSettings(c) {
    return JSON.parse(fs.readFileSync(path.join(c.data, "settings.json")));
}

test("console setup imports and saves a client, without a web setup route", { timeout: 30000 }, async () => {
    const c = await folder("setup", false);
    const source = path.join(root, "готовый клиент"); clientFixture(source);
    // English, import, QR off, automatic network settings, start.
    const p = start(c, setupArgs(c), `2\n2\n${source}\n2\n2\n1\n`);
    await waitFor(p, "READY ");
    const base = `http://127.0.0.1:${c.config.http_port}`;
    assert.equal((await request(base + "/localbox/setup/")).status, 404);
    assert.doesNotMatch(p.output, /SETUP_URL=|офлайн-озвучку|Подготовить FFmpeg/);
    const saved = savedSettings(c);
    assert.equal(saved.configured, true);
    assert.equal(saved.qr, false);
    assert.equal(saved.speech, false);
    assert.ok(fs.existsSync(path.join(source, "index.html")));
    await stop(p);
});

test("pack 5 offers speech but skips Pack 10 components", { timeout: 30000 }, async () => {
    const c = await folder("The Jackbox Party Pack 5", false);
    const p = start(c, setupArgs(c), "2\n1\n2\n2\n2\n1\n");
    await waitFor(p, "READY ");
    assert.match(p.output, /Включить офлайн-озвучку/);
    assert.doesNotMatch(p.output, /Подготовить FFmpeg/);
    assert.equal(savedSettings(c).prepared_pack, 5);
    assert.equal(savedSettings(c).speech, false);
    assert.equal(fs.existsSync(path.join(c.data, "tools")), false);
    await stop(p);
});

test("pack 5 uses the selected local speech executable", { skip: process.platform !== "linux", timeout: 30000 }, async () => {
    const c = await folder("speech engine", false);
    // Recognize a renamed Pack 5 by its game assets.
    fs.mkdirSync(path.join(c.dir, "games", "RapBattle"), { recursive: true });
    const tools = path.join(c.data, "tools"); fs.mkdirSync(tools);
    const executable = path.join(tools, "espeak-ng");
    const fixture = "offline-engine-test-result".repeat(4);
    fs.writeFileSync(executable, `#!/bin/sh\nwhile [ "$1" != '-w' ]; do shift; done\nprintf '%s' '${fixture}' > "$2"\n`, { mode: 0o755 });
    const p = start(c, setupArgs(c), "2\n1\n2\n2\n1\n1\n");
    await waitFor(p, "READY ");
    assert.equal(savedSettings(c).speech, true);
    const result = await request(`http://127.0.0.1:${c.config.http_port}/tts/generate`, { method: "POST" }, { text: "Speech fixture" });
    assert.equal(result.status, 200);
    assert.equal((await request(result.json().url)).text, fixture);
    await stop(p);
});

test("pack 10 imports only local Dodo assets and reuses portable FFmpeg", { timeout: 30000 }, async () => {
    const c = await folder("The Jackbox Party Pack 10", false);
    const instruments = path.join(c.dir, "games", "NopusOpus", "instruments", "fixture");
    fs.mkdirSync(instruments, { recursive: true });
    fs.writeFileSync(path.join(instruments, "sample.ogg"), "fixture bytes");
    fs.writeFileSync(path.join(instruments, "sample.txt"), "not an audio resource");
    const tools = path.join(c.data, "tools"); fs.mkdirSync(tools);
    fs.writeFileSync(path.join(tools, process.platform === "win32" ? "ffmpeg.exe" : "ffmpeg"), "existing fixture");
    const p = start(c, setupArgs(c), "2\n1\n2\n2\n2\n1\n\n1\n");
    await waitFor(p, "READY ");
    const saved = savedSettings(c);
    assert.equal(saved.prepared_pack, 10);
    assert.equal(saved.dodo, true);
    assert.doesNotMatch(p.output, /Загружаю FFmpeg/);
    const base = `http://127.0.0.1:${c.config.http_port}/nopus-opus/instruments/fixture/`;
    assert.equal((await request(base + "sample.ogg")).text, "fixture bytes");
    assert.equal((await request(base + "sample.txt")).status, 404);
    assert.equal(fs.readFileSync(path.join(instruments, "sample.ogg"), "utf8"), "fixture bytes");
    await stop(p);
});

test("Steam command keeps argv and environment; game exit closes the server", { timeout: 30000 }, async () => {
    const c = await folder("steam wrapper"); const out = path.join(c.dir, "argv.json"); const stub = path.join(c.dir, "game.cjs");
    fs.writeFileSync(stub, `require('node:fs').writeFileSync(process.argv[2],JSON.stringify({argv:process.argv.slice(3),ca:process.env.SSL_CERT_FILE,cwd:process.cwd()}));setTimeout(()=>process.exit(7),400);`);
    const values = ["space value", 'quote"value', "$(must not execute)"];
    const p = start(c, ["--no-browser", "--steam", process.execPath, stub, out, ...values]); await waitFor(p, "Game started");
    assert.equal((await p.exited).code, 7, p.output);
    const recorded = JSON.parse(fs.readFileSync(out)); assert.deepEqual(recorded.argv.slice(0, 3), values); assert.equal(recorded.cwd, c.dir);
    assert.equal(recorded.ca, path.join(c.data, "certs/localbox-ca-bundle.pem")); assert.ok(recorded.argv.includes("serverUrl=127.0.0.1:" + c.config.tls_port));
    await assert.rejects(request(`http://127.0.0.1:${c.config.http_port}/localbox/status`));
});


test("native Launcher.sh receives the CA bundle as one argument despite a spaced game path", { skip: process.platform !== "linux", timeout: 30000 }, async () => {
    const c = await folder("Jackbox folder with spaces");
    const launcher = path.join(c.dir, "Launcher.sh");
    const stub = path.join(c.dir, "stub.cjs");
    const result = path.join(c.dir, "argv.json");
    fs.writeFileSync(launcher, '#!/bin/sh\nnode=$1; script=$2; result=$3; shift 3\nexec "$node" "$script" "$result" $@\n', { mode: 0o755 });
    fs.writeFileSync(stub, `require('node:fs').writeFileSync(process.argv[2], JSON.stringify({ args: process.argv.slice(3), ca: process.env.SSL_CERT_FILE, readable: require('node:fs').existsSync(process.argv[4]) }));`);
    const p = start(c, ["--no-terminal", "--steam", launcher, process.execPath, stub, result]);
    assert.equal((await p.exited).code, 0, p.output);
    const call = JSON.parse(fs.readFileSync(result));
    assert.deepEqual(call.args.slice(0, 2), ["-cafile", "localbox/certs/localbox-ca-bundle.pem"]);
    assert.equal(call.ca, path.join(c.data, "certs/localbox-ca-bundle.pem"));
    assert.equal(call.readable, true);
});

test("launch patches root and game serverUrl, uses verified TLS, and restores the original configs", { timeout: 30000 }, async () => {
    const c = await folder("Pack config local session");
    const rootConfig = path.join(c.dir, "jbg.config.jet");
    const gameConfig = path.join(c.dir, "games", "Quiplash3", "jbg.config.jet");
    const unrelated = path.join(c.dir, "localbox", "client", "jbg.config.jet");
    const rootSource = '{\r\n  "embedded": {"serverUrl": "elsewhere.invalid"},\r\n  "serverUrl": "fixture.invalid",\r\n  "flag": "keep"\r\n}\r\n';
    const gameSource = '{"gameName":"quiplash3"}\n';
    fs.mkdirSync(path.dirname(gameConfig), { recursive: true });
    // Simulate a previous interrupted launch. The next session must restore its
    // original before creating a new backup.
    const interrupted = rootSource.replace("fixture.invalid", "127.0.0.1:41234");
    fs.writeFileSync(rootConfig, interrupted, { mode: 0o750 });
    fs.writeFileSync(path.join(c.data, "jbg-config-session.json"), JSON.stringify([{ path: "jbg.config.jet", original: rootSource, patched: interrupted }]));
    fs.writeFileSync(gameConfig, gameSource);
    fs.writeFileSync(unrelated, gameSource);
    const stub = path.join(c.dir, "config host.cjs");
    const result = path.join(c.dir, "result.json");
    fs.writeFileSync(stub, `const fs=require('node:fs');const https=require('node:https');
const root=fs.readFileSync('jbg.config.jet','utf8'), game=fs.readFileSync('games/Quiplash3/jbg.config.jet','utf8');
const body=JSON.stringify({userId:'config-fixture-host',appTag:'quiplash3'});
const r=https.request('https://'+JSON.parse(game).serverUrl+'/api/v2/rooms',{ca:fs.readFileSync(process.env.SSL_CERT_FILE),method:'POST',headers:{'content-type':'application/json','content-length':Buffer.byteLength(body)}},res=>{let text='';res.on('data',d=>text+=d);res.on('end',()=>{fs.writeFileSync(process.argv[2],JSON.stringify({root,game,args:process.argv.slice(3),room:JSON.parse(text).body?.code}));});});r.end(body);`);
    const p = start(c, ["--no-terminal", "--steam", process.execPath, stub, result, "-jbg.config", "serverUrl=obsolete.invalid", "locale=ru", "-cafile", "old-ca.pem"]);
    assert.equal((await p.exited).code, 0, p.output);
    const used = JSON.parse(fs.readFileSync(result));
    const authority = `127.0.0.1:${c.config.tls_port}`;
    assert.equal(used.root, rootSource.replace("fixture.invalid", authority));
    assert.deepEqual(JSON.parse(used.game), { gameName: "quiplash3", serverUrl: authority });
    assert.ok(used.room);
    assert.ok(used.args.includes("locale=ru"));
    assert.equal(used.args.filter(arg => arg.startsWith("serverUrl=")).length, 1);
    assert.ok(!used.args.includes("old-ca.pem"));
    assert.equal(fs.readFileSync(rootConfig, "utf8"), rootSource);
    assert.equal(fs.readFileSync(gameConfig, "utf8"), gameSource);
    assert.equal(fs.readFileSync(unrelated, "utf8"), gameSource);
    if (process.platform !== 'win32') assert.equal(fs.statSync(rootConfig).mode & 0o777, 0o750);
    assert.equal(fs.existsSync(path.join(c.data, "jbg-config-session.json")), false);
});

test("starting from a Steam game folder passes its installed AppID and verified local CA", { skip: process.platform === "win32", timeout: 30000 }, async () => {
    const c = await folder(path.join("Start from folder", "steamapps", "common", "Jackbox fixture"));
    const appId = "1211630";
    fs.writeFileSync(path.join(c.dir, "..", "..", `appmanifest_${appId}.acf`), `"AppState"\n{\n "appid" "${appId}"\n "installdir" "Jackbox fixture"\n}\n`);
    const game = path.join(c.dir, "fixture-game");
    fs.writeFileSync(game, `#!/usr/bin/env node
const fs = require('node:fs');
const https = require('node:https');
const args = process.argv.slice(2);
const ca = args[args.indexOf('-cafile') + 1];
const address = args.find(arg => arg.startsWith('serverUrl=')).slice(10);
https.get('https://' + address + '/localbox/status', {ca: fs.readFileSync(ca)}, res => {
  res.resume();
  res.on('end', () => fs.writeFileSync('direct-result.json', JSON.stringify({status: res.statusCode, appId: process.env.SteamAppId, gameId: process.env.SteamGameId, ca, bundle: process.env.SSL_CERT_FILE})));
}).on('error', error => {console.error(error);process.exitCode = 1;});
`, {mode: 0o755});
    const config = {...c.config, game: path.basename(game)};
    fs.writeFileSync(path.join(c.data, "settings.json"), JSON.stringify(config));
    const p = start(c, ["--no-terminal"]);
    assert.equal((await p.exited).code, 0, p.output);
    const result = JSON.parse(fs.readFileSync(path.join(c.dir, "direct-result.json")));
    const bundle = path.join(c.data, "certs", "localbox-ca-bundle.pem");
    assert.deepEqual(result, {status: 200, appId, gameId: appId, ca: bundle, bundle});
});
