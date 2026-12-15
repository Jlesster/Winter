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

#include "lsp_db.hpp"
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include "job.hpp"
#include "parser.hpp"
#include "strutil.hpp"

using strutil::read_file;
using strutil::sh_quote;

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kLspDbUrl =
    "https://github.com/Jlesster/Winter-LSPDB";
constexpr int kDbVersion = 1;

std::string db_path() { return lsp_db_dir() + "/lspdb.json"; }

// ---- the database, as loaded ------------------------------------------------

Json g_db;
bool g_loaded = false;

const Json& db() {
    if(!g_loaded) {
        g_loaded = true;
        g_db = Json();
        const std::string txt = read_file(db_path());
        if(!txt.empty())
            if(auto j = Json::parse(txt);
               j && (*j)["version"].as_int() == kDbVersion)
                g_db = std::move(*j);
    }
    return g_db;
}

}  // namespace

// ---- public
// ------------------------------------------------------------------------

std::string lsp_db_dir() { return parser_data_dir() + "/lsp"; }

const Json& lsp_db_server(std::string_view name) {
    return db()["servers"][name];
}

std::vector<std::string> lsp_db_names() {
    std::vector<std::string> out;
    const Json& s = db()["servers"];
    if(s.is_object())
        for(const auto& [k, v] : s.members()) out.push_back(k);
    std::ranges::sort(out);
    return out;
}

const Json& lsp_db_package(std::string_view name) {
    return db()["packages"][name];
}

std::string lsp_db_package_of(std::string_view name) {
    const Json& s = lsp_db_server(name);
    if(s["package"].is_string()) return std::string(s["package"].as_str());
    return lsp_db_package(name).is_object() ? std::string(name) : std::string();
}

std::vector<std::string> lsp_db_servers_for(std::string_view lang) {
    std::vector<std::string> out;
    const Json& s = db()["servers"];
    if(s.is_object())
        for(const auto& [k, v] : s.members())
            for(const Json& f : v["filetypes"].items())
                if(f.as_str() == lang) {
                    out.push_back(k);
                    break;
                }
    std::ranges::sort(out);
    return out;
}

std::vector<std::string> lsp_db_package_names() {
    std::vector<std::string> out;
    const Json& p = db()["packages"];
    if(p.is_object())
        for(const auto& [k, v] : p.members()) out.push_back(k);
    std::ranges::sort(out);
    return out;
}

namespace {
bool g_refreshing = false;

// Check the downloaded lspdb.json.new before it replaces the working one: a
// bad or newer-schema commit must not blank the server list.
void finish_install(const std::function<void(bool, std::string)>& finish) {
    const std::string path = db_path();
    std::error_code ec;
    const auto j = Json::parse(read_file(path + ".new"));
    if(!j) {
        fs::remove(path + ".new", ec);
        finish(false,
               "lspdb.json is not valid JSON: check the Winter-LSPDB repo");
        return;
    }
    if((*j)["version"].as_int() != kDbVersion) {
        fs::remove(path + ".new", ec);
        finish(false,
               std::format("lspdb.json is schema version {}, winter reads {}: "
                           "update winter",
                           (*j)["version"].as_int(),
                           kDbVersion));
        return;
    }
    fs::rename(path + ".new", path, ec);
    if(ec) {
        finish(false, "can't replace " + path + ": " + ec.message());
        return;
    }
    g_loaded = false;  // read the new file on next use
    std::string rev = read_file(path.substr(0, path.size() - 5) + ".rev");
    while(!rev.empty() && std::isspace(static_cast<unsigned char>(rev.back())))
        rev.pop_back();
    finish(true,
           std::format("{} servers, {} packages{}",
                       (*j)["servers"].size(),
                       (*j)["packages"].size(),
                       rev.empty() ? "" : " (" + rev + ")"));
}

using strutil::last_line;
}  // namespace

void lsp_db_refresh(std::function<void(bool, std::string)> done) {
    if(g_refreshing) {
        if(done) done(false, "already running");
        return;
    }
    g_refreshing = true;
    const auto finish = [done = std::move(done)](bool ok, std::string msg) {
        g_refreshing = false;
        if(done) done(ok, std::move(msg));
    };
    std::string script = "set -eu\n";
    script += "export GIT_TERMINAL_PROMPT=0 GIT_HTTP_LOW_SPEED_LIMIT=1000 "
              "GIT_HTTP_LOW_SPEED_TIME=20\n";
    script += "D=" + sh_quote(lsp_db_dir()) + "\n";
    script += "URL=" + sh_quote(kLspDbUrl) + "\n";
    script += R"(mkdir -p "$D"
dir="$D/src/Winter-LSPDB"
if [ -d "$dir/.git" ] && git -C "$dir" fetch -q --depth 1 origin HEAD &&
   git -C "$dir" reset -q --hard FETCH_HEAD; then
  :
else
  rm -rf "$dir"
  mkdir -p "$D/src"
  git clone -q --depth 1 "$URL" "$dir"
fi
git -C "$dir" rev-parse --short HEAD > "$D/lspdb.rev"
cp "$dir/lspdb.json" "$D/lspdb.json.new"
)";
    const JobId id =
        job_start({.cmd = std::move(script), .on_exit = [finish](JobResult r) {
                       if(r.code != 0) {
                           finish(false, "git: " + last_line(r.out));
                           return;
                       }
                       finish_install(finish);
                   }});
    if(!id) finish(false, "can't start git");
}

void lsp_db_autorefresh() {
    std::error_code ec;
    const auto t = fs::last_write_time(db_path(), ec);
    if(!ec && fs::file_time_type::clock::now() - t < std::chrono::hours(24 * 7))
        return;
    lsp_db_refresh({});
}

namespace {
bool on_path(const std::string& cmd) {
    if(cmd.find('/') != std::string::npos)
        return access(cmd.c_str(), X_OK) == 0;
    if(access((lsp_db_dir() + "/bin/" + cmd).c_str(), X_OK) == 0)
        return true;  // installed by winter
    const char* p = std::getenv("PATH");
    std::istringstream in(p ? p : "");
    for(std::string dir; std::getline(in, dir, ':');)
        if(!dir.empty() && access((dir + "/" + cmd).c_str(), X_OK) == 0)
            return true;
    return false;
}

std::string join(const Json& arr, std::string_view sep) {
    std::string o;
    for(const Json& x : arr.items())
        o += (o.empty() ? "" : std::string(sep)) + std::string(x.as_str());
    return o;
}
}  // namespace

std::string lsp_db_describe(std::string_view name) {
    const Json& s = lsp_db_server(name);
    if(!s.is_object())
        return std::format("{}: not in the server database (:lsp refresh)\n",
                           name);
    std::string o = std::format("{}\n", name);
    const std::string cmd0(s["cmd"][0].as_str());
    o += std::format("  cmd:         {}  [{}]\n",
                     join(s["cmd"], " "),
                     on_path(cmd0) ? "found" : "not on PATH");
    o += std::format("  filetypes:   {}\n", join(s["filetypes"], ", "));
    std::string roots;
    for(const Json& g : s["root_markers"].items())
        roots += (roots.empty() ? "" : " > ") + join(g, " | ");
    o += std::format("  root:        {}{}\n",
                     roots.empty() ? "(cwd)" : roots,
                     s["root_dir_fn"].as_bool()
                         ? "  (from a root_dir function: approximate)"
                         : "");
    if(s["workspace_required"].as_bool())
        o += "  workspace_required: starts only where a root marker is found\n";
    if(s["package"].is_string()) {
        const Json& p = db()["packages"][s["package"].as_str()];
        o += std::format("  package:     {} {} ({})\n",
                         s["package"].as_str(),
                         p["version"].as_str(),
                         p["type"].as_str());
    } else {
        o += "  package:     none known: install it yourself\n";
    }
    return o;
}
