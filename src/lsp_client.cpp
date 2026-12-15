/*
 * Winter - A lightweight text editor
 * Copyright (C) 2026 Jessica Price
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "lsp_client.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>
#include "file.hpp"
#include "job.hpp"
#include "loop.hpp"
#include "lsp_reader.hpp"
#include "state.hpp"
#include "strutil.hpp"

using strutil::sh_quote;

namespace {
enum class State { Starting, Ready, Dead };

struct Client {
    LspId id = 0;
    LspSpec spec;
    JobId job = 0;
    State state = State::Starting;
    LspReader reader;
    int next_req = 1;
    std::unordered_map<int, LspReply> pending;
    std::vector<std::string> queued;
    Json caps;
    std::string encoding = "utf-16";
    std::string err_tail;
    std::string fail_reason;
    bool stopping = false;
    int log_fd = -1;
    std::string err_line;  // partial stderr line, for the log

    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() {
        if(log_fd >= 0) close(log_fd);
    }
};

std::vector<std::unique_ptr<Client>> g_clients;
LspId g_next_id = 0;
std::map<std::string, LspNotify, std::less<>> g_notify;
std::map<std::string, LspRequestFn, std::less<>> g_reqh;
std::map<std::string, LspAsyncRequestFn, std::less<>> g_areqh;
const Json kNone;

Client* get(LspId id) {
    for(auto& c : g_clients)
        if(c->id == id) return c.get();
    return nullptr;
}

std::string stamp() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t{};
    localtime_r(&ts.tv_sec, &t);
    char b[16];
    strftime(b, sizeof b, "%H:%M:%S", &t);
    return std::format("{}.{:03}", b, ts.tv_nsec / 1000000);
}

int open_log(std::string_view name) {
    const std::string sd = state_dir();
    if(sd.empty()) return -1;
    std::string safe(name);
    for(char& ch : safe)
        if(ch == '/') ch = '_';
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(sd + "/log", ec);
    const std::string path = sd + "/log/lsp-" + safe + ".log";
    struct stat st{};
    if(stat(path.c_str(), &st) == 0 && st.st_size > (4 << 20))
        fs::rename(path, path + ".1", ec);  // keep one old log
    return open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}

template <class... A>
void trace(Client& c, std::format_string<A...> fmt, A&&... a) {
    if(c.log_fd < 0) return;
    std::string line = stamp();
    line += ' ';
    line += std::format(fmt, std::forward<A>(a)...);
    line += '\n';
    write_all(c.log_fd, line);
}

void trace_msg(Client& c, std::string_view dir, const Json& m) {
    if(c.log_fd < 0) return;
    const bool has_id = m.has("id"), has_method = m.has("method");
    if(has_method && has_id)
        trace(c, "{} request {} #{}", dir, m["method"].as_str(),
              m["id"].as_int(-1));
    else if(has_method) trace(c, "{} notify {}", dir, m["method"].as_str());
    else if(m.has("error"))
        trace(c, "{} reply #{} ERROR {}: {}", dir, m["id"].as_int(-1),
              m["error"]["code"].as_int(0), m["error"]["message"].as_str());
    else trace(c, "{} reply #{}", dir, m["id"].as_int(-1));
}

void log_stderr(Client& c, std::string_view d) {
    c.err_line.append(d);
    for(size_t nl; (nl = c.err_line.find('\n')) != std::string::npos;) {
        trace(c, "[stderr] {}", std::string_view(c.err_line).substr(0, nl));
        c.err_line.erase(0, nl + 1);
    }
    if(c.err_line.size() > 16384) {
        trace(c, "[stderr] {}", c.err_line);
        c.err_line.clear();
    }
}

std::string frame(const Json& msg) {
    const std::string body = msg.dump();
    std::string out = std::format("Content-Length: {}\r\n\r\n", body.size());
    out += body;
    return out;
}

void send(Client& c, const Json& msg, bool force = false) {
    if(c.state == State::Dead) return;
    trace_msg(c, "->", msg);
    std::string f = frame(msg);
    if(c.state == State::Starting && !force) c.queued.push_back(std::move(f));
    else if(!job_write(c.job, f))
        trace(c, "write to server stdin failed (pipe closed?)");
}

Json make_msg(std::string_view method, Json params) {
    Json m;
    m.set("jsonrpc", "2.0");
    m.set("method", method);
    if(!params.is_null()) m.set("params", std::move(params));
    return m;
}

Json error_obj(int code, std::string_view msg) {
    return Json::obj({{"code", code}, {"message", msg}});
}

void reply(Client& c, const Json& id, Json result) {
    Json m;
    m.set("jsonrpc", "2.0");
    m.set("id", id);
    m.set("result", std::move(result));
    send(c, m, true);
}

void reply_error(Client& c, const Json& id, int code, std::string_view msg) {
    Json m;
    m.set("jsonrpc", "2.0");
    m.set("id", id);
    m.set("error", error_obj(code, msg));
    send(c, m, true);
}

void fail(Client& c, std::string reason) {
    trace(c, "killing server (SIGTERM) ourselves: {}", reason);
    if(c.fail_reason.empty()) c.fail_reason = std::move(reason);
    job_kill(c.job);
}

Json section(const Json& root, std::string_view path) {
    const Json* cur = &root;
    while(!path.empty()) {
        const size_t dot = path.find('.');
        cur = &(*cur)[path.substr(0, dot)];
        if(cur->is_null()) return Json();
        path = dot == std::string_view::npos ? std::string_view{}
                                             : path.substr(dot + 1);
    }
    return *cur;
}

void on_server_request(Client& c, const Json& m) {
    const std::string_view method = m["method"].as_str();
    const Json& id = m["id"];
    if(method == "workspace/configuration") {
        Json out = Json::arr();
        for(const Json& item : m["params"]["items"].items())
            out.push(section(c.spec.settings, item["section"].as_str()));
        reply(c, id, std::move(out));
    } else if(method == "client/registerCapability" ||
              method == "client/unregisterCapability" ||
              method == "window/workDoneProgress/create") {
        reply(c, id, Json());
    } else if(const auto it = g_areqh.find(method); it != g_areqh.end()) {
        const LspAsyncRequestFn fn = it->second;
        const LspId cid = c.id;
        const Json rid = id;
        fn(cid, m["params"], [cid, rid](Json result) {
            if(Client* cl = get(cid)) reply(*cl, rid, std::move(result));
        });
    } else if(const auto it = g_reqh.find(method); it != g_reqh.end()) {
        const LspRequestFn fn = it->second;
        reply(c, id, fn(c.id, m["params"]));
    } else {
        reply_error(c, id, -32601, "method not found");
    }
}

void dispatch(LspId id, const Json& m) {
    Client* c = get(id);
    if(!c) return;
    trace_msg(*c, "<-", m);
    const bool has_id = m.has("id"), has_method = m.has("method");
    if(has_method && has_id) {
        on_server_request(*c, m);
    } else if(has_method) {
        const auto it = g_notify.find(m["method"].as_str());
        if(it == g_notify.end()) return;
        const LspNotify fn = it->second;
        fn(id, m["params"]);
    } else if(has_id) {
        const auto it = c->pending.find(static_cast<int>(m["id"].as_int(-1)));
        if(it == c->pending.end()) return;
        LspReply cb = std::move(it->second);
        c->pending.erase(it);
        cb(m["result"], m["error"]);
    }
}

void on_data(LspId id, std::string_view d) {
    Client* c = get(id);
    if(!c) return;
    std::vector<std::string> bodies;
    const bool ok = c->reader.feed(d, bodies);
    for(const std::string& b : bodies)
        if(const auto m = Json::parse(b)) dispatch(id, *m);
        else trace(*c, "<- unparsable body ({} bytes)", b.size());
    if(!ok) fail(*c, "protocol error (bad Content-Length framing)");
}

void on_stderr(LspId id, std::string_view d) {
    Client* c = get(id);
    if(!c) return;
    log_stderr(*c, d);
    c->err_tail.append(d);
    constexpr size_t kKeep = 16384;
    if(c->err_tail.size() > kKeep)
        c->err_tail.erase(0, c->err_tail.size() - kKeep);
}

void on_job_exit(LspId id, JobResult r) {
    Client* c = get(id);
    if(!c) return;
    const State was = c->state;
    c->state = State::Dead;
    std::string reason = c->fail_reason;
    if(reason.empty()) {
        if(c->stopping) reason = "stopped";
        else if(r.code == 127)
            reason = std::format("command not found: {}",
                                 c->spec.cmd.empty() ? "" : c->spec.cmd[0]);
        else reason = std::format("exited with code {}", r.code);
    }
    if(!c->err_line.empty()) trace(*c, "[stderr] {}", c->err_line);
    // job.cpp reports death-by-signal as 128 + signal
    trace(*c, "EXIT code={}{} was={} stopping={} pending={} reason: {}",
          r.code,
          r.code > 128 ? std::format(" (signal {}: {})", r.code - 128,
                                     strsignal(r.code - 128))
                       : std::string{},
          was == State::Ready ? "ready" : "starting", c->stopping,
          c->pending.size(), reason);
    auto pending = std::move(c->pending);
    c->pending.clear();
    for(auto& [rid, cb] : pending)
        cb(kNone, error_obj(-32099, "server exited"));
    const auto done = c->spec.on_exit;
    for(auto it = g_clients.begin(); it != g_clients.end(); ++it)
        if((*it)->id == id) {
            g_clients.erase(it);
            break;
        }
    if(done) done(id, reason);
}

void send_initialize(Client& c) {
    const Json caps = Json::obj(
        {{"general",
          Json::obj({{"positionEncodings", Json::arr({"utf-8", "utf-16"})}})},
         {"textDocument",
          Json::obj(
              {{"synchronization", Json::obj({{"didSave", true}})},
               {"publishDiagnostics", Json::obj()},
               {"documentHighlight", Json::obj()},
               {"hover",
                Json::obj(
                    {{"contentFormat", Json::arr({"markdown", "plaintext"})}})},
               {"definition", Json::obj({{"linkSupport", true}})},
               {"declaration", Json::obj({{"linkSupport", true}})},
               {"typeDefinition", Json::obj({{"linkSupport", true}})},
               {"implementation", Json::obj({{"linkSupport", true}})},
               {"references", Json::obj()},
               {"rename", Json::obj({{"prepareSupport", true}})},
               {"codeAction",
                Json::obj(
                    {{"codeActionLiteralSupport",
                      Json::obj(
                          {{"codeActionKind",
                            Json::obj({{"valueSet",
                                        Json::arr({"",
                                                   "quickfix",
                                                   "refactor",
                                                   "refactor.extract",
                                                   "refactor.inline",
                                                   "refactor.rewrite",
                                                   "source",
                                                   "source.organizeImports",
                                                   "source.fixAll"})}})}})},
                     {"isPreferredSupport", true},
                     {"disabledSupport", true},
                     {"dataSupport", true},
                     {"resolveSupport",
                      Json::obj({{"properties", Json::arr({"edit"})}})}})},
               {"semanticTokens",
                Json::obj(
                    {{"requests",
                      Json::obj({{"full", Json::obj({{"delta", true}})}})},
                     {"tokenTypes",
                      Json::arr({"namespace",       "type",
                                 "class",           "enum",
                                 "interface",       "struct",
                                 "typeParameter",   "parameter",
                                 "variable",        "property",
                                 "enumMember",      "event",
                                 "function",        "method",
                                 "macro",           "keyword",
                                 "modifier",        "comment",
                                 "string",          "number",
                                 "regexp",          "operator",
                                 "decorator",       "typeAlias",
                                 "union",           "trait",
                                 "generic",         "builtinType",
                                 "selfKeyword",     "selfTypeKeyword",
                                 "lifetime",        "derive",
                                 "deriveHelper",    "builtinAttribute",
                                 "attribute",       "escapeSequence",
                                 "formatSpecifier", "boolean"})},
                     {"tokenModifiers",
                      Json::arr({"declaration",
                                 "definition",
                                 "readonly",
                                 "static",
                                 "deprecated",
                                 "abstract",
                                 "async",
                                 "modification",
                                 "documentation",
                                 "defaultLibrary"})},
                     {"formats", Json::arr({"relative"})},
                     // We never get overlapping or multiline tokens: say so,
                     // so servers split them instead of sending them raw.
                     {"overlappingTokenSupport", false},
                     {"multilineTokenSupport", false},
                     // -32802 (ServerCancelled) is retried, see lsp_sync.cpp
                     {"serverCancelSupport", true},
                     // unmapped types fall through to tree-sitter
                     {"augmentsSyntaxTokens", true}})},
               {"completion",
                Json::obj(
                    {{"completionItem",
                      Json::obj(
                          {{"snippetSupport", true},
                           {"insertReplaceSupport", false},
                           {"documentationFormat", Json::arr({"plaintext"})},
                           {"resolveSupport",
                            Json::obj(
                                {{"properties",
                                  Json::arr(
                                      {"documentation",
                                       "detail",
                                       "additionalTextEdits"})}})}})}})}})},
         {"workspace",
          Json::obj({{"configuration", true},
                     {"workspaceFolders", true},
                     {"applyEdit", true},
                     {"semanticTokens",
                      Json::obj({{"refreshSupport", true}})},
                     {"workspaceEdit",
                      Json::obj({{"documentChanges", true},
                                 {"resourceOperations",
                                  Json::arr({"create", "rename", "delete"})},
                                 {"failureHandling", "abort"}})}})},
         {"window",
          Json::obj({{"showMessage",
                      Json::obj({{"messageActionItem",
                                  Json::obj({{"additionalPropertiesSupport",
                                              false}})}})},
                     {"showDocument", Json::obj({{"support", true}})}})}});
    Json p;
    p.set("processId", static_cast<int64_t>(getpid()));
    p.set("clientInfo", Json::obj({{"name", "winter"}}));
    if(c.spec.root.empty()) {
        p.set("rootUri", Json());
    } else {
        const std::string uri = lsp_uri(c.spec.root);
        const size_t slash = c.spec.root.find_last_of('/');
        p.set("rootUri", uri);
        p.set("workspaceFolders",
              Json::arr({Json::obj(
                  {{"uri", uri}, {"name", c.spec.root.substr(slash + 1)}})}));
    }
    p.set("capabilities", caps);
    if(c.spec.init_options.is_object())
        p.set("initializationOptions", c.spec.init_options);
    const int rid = c.next_req++;
    const LspId id = c.id;
    c.pending[rid] = [id](const Json& result, const Json& error) {
        Client* c = get(id);
        if(!c) return;
        if(!error.is_null() || !result.is_object()) {
            fail(*c,
                 std::format("initialize failed: {}",
                             error["message"].as_str("bad reply")));
            return;
        }
        c->caps = result["capabilities"];
        c->encoding = std::string(c->caps["positionEncoding"].as_str("utf-16"));
        job_write(c->job, frame(make_msg("initialized", Json::obj())));
        c->state = State::Ready;
        trace(*c, "initialized, position encoding {}", c->encoding);
        for(const std::string& f : c->queued) job_write(c->job, f);
        c->queued.clear();
        if(const auto ready = c->spec.on_ready) ready(id);
    };
    Json m = make_msg("initialize", std::move(p));
    m.set("id", rid);
    send(c, m, true);
}

}  // namespace

LspId lsp_start(LspSpec spec) {
    if(spec.cmd.empty()) return 0;
    std::string cmd;
    if(!spec.root.empty()) cmd = "cd " + sh_quote(spec.root) + " && ";
    cmd += "exec";
    for(const std::string& a : spec.cmd) cmd += ' ' + sh_quote(a);

    auto c = std::make_unique<Client>();
    c->id = ++g_next_id;
    const LspId id = c->id;
    c->spec = std::move(spec);
    c->log_fd = open_log(c->spec.name);
    trace(*c, "---- start: {}", cmd);

    JobSpec js;
    js.cmd = std::move(cmd);
    js.pipe_stdin = true;
    js.keep_out = false;  // else the job buffers all server output forever
    js.split_err = true;
    js.on_data = [id](std::string_view d) { on_data(id, d); };
    js.on_err = [id](std::string_view d) { on_stderr(id, d); };
    js.on_exit = [id](JobResult r) { on_job_exit(id, std::move(r)); };
    c->job = job_start(std::move(js));
    if(c->job == 0) {
        trace(*c, "job_start failed");
        return 0;
    }
    g_clients.push_back(std::move(c));
    send_initialize(*g_clients.back());
    return id;
}

int lsp_request(LspId id, std::string_view method, Json params, LspReply cb) {
    Client* c = get(id);
    if(!c || c->state == State::Dead) {
        if(cb) cb(kNone, error_obj(-32099, "server not running"));
        return 0;
    }
    const int rid = c->next_req++;
    if(cb) c->pending[rid] = std::move(cb);
    Json m = make_msg(method, std::move(params));
    m.set("id", rid);
    send(*c, m);
    return rid;
}

void lsp_cancel(LspId id, int rid) {
    Client* c = get(id);
    if(!c || c->state == State::Dead || rid <= 0) return;
    // Only tell the server if we were still waiting: a reply that already
    // arrived has nothing left to cancel.
    if(c->pending.erase(rid) == 0) return;
    send(*c, make_msg("$/cancelRequest", Json::obj({{"id", rid}})));
}

void lsp_notify(LspId id, std::string_view method, Json params) {
    Client* c = get(id);
    if(c) send(*c, make_msg(method, std::move(params)));
}

void lsp_stop(LspId id) {
    Client* c = get(id);
    if(!c || c->state == State::Dead || c->stopping) return;
    c->stopping = true;
    trace(*c, "stop requested ({})",
          c->state == State::Ready ? "ready" : "starting");
    if(c->state == State::Ready)
        lsp_request(id, "shutdown", Json(), [id](const Json&, const Json&) {
            lsp_notify(id, "exit");
        });
    else job_kill(c->job);
    loop_after(2000, [id, job = c->job] {  // ids are never reused
        if(Client* cl = get(id)) trace(*cl, "no exit 2s after stop, SIGTERM");
        job_kill(job);
    });
}

void lsp_on(std::string_view method, LspNotify fn) {
    g_notify[std::string(method)] = std::move(fn);
}

void lsp_on_request(std::string_view method, LspRequestFn fn) {
    g_reqh[std::string(method)] = std::move(fn);
}

void lsp_on_request_async(std::string_view method, LspAsyncRequestFn fn) {
    g_areqh[std::string(method)] = std::move(fn);
}

bool lsp_ready(LspId id) {
    const Client* c = get(id);
    return c && c->state == State::Ready;
}
const Json& lsp_capabilities(LspId id) {
    const Client* c = get(id);
    return c ? c->caps : kNone;
}
std::string_view lsp_encoding(LspId id) {
    const Client* c = get(id);
    return c ? std::string_view(c->encoding) : "utf-16";
}
std::string_view lsp_stderr(LspId id) {
    const Client* c = get(id);
    return c ? std::string_view(c->err_tail) : std::string_view{};
}

std::string lsp_uri(std::string_view path) {
    std::string o = "file://";
    for(const unsigned char ch : path) {
        const bool keep = (ch >= 'a' && ch <= 'z') ||
                          (ch >= 'A' && ch <= 'Z') ||
                          (ch >= '0' && ch <= '9') || ch == '/' || ch == '-' ||
                          ch == '.' || ch == '_' || ch == '~';
        if(keep) o += static_cast<char>(ch);
        else o += std::format("%{:02X}", ch);
    }
    return o;
}

std::string lsp_path(std::string_view uri) {
    constexpr std::string_view pre = "file://";
    if(!uri.starts_with(pre)) return {};
    uri.remove_prefix(pre.size());
    std::string o;
    for(size_t i = 0; i < uri.size(); ++i) {
        unsigned v = 0;
        if(uri[i] == '%' && i + 2 < uri.size() &&
           std::from_chars(uri.data() + i + 1, uri.data() + i + 3, v, 16).ptr ==
               uri.data() + i + 3) {
            o += static_cast<char>(v);
            i += 2;
        } else {
            o += uri[i];
        }
    }
    return o;
}
