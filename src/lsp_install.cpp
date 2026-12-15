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

#include "lsp_install.hpp"
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include "job.hpp"
#include "lsp_config.hpp"
#include "lsp_db.hpp"
#include "lsp_recipe.hpp"
#include "options.hpp"
#include "strutil.hpp"

namespace fs = std::filesystem;

namespace {

std::string q(std::string_view s) { return strutil::sh_quote(s); }

std::string status_line(std::string_view chunk) {
    std::string cur, last;
    const auto flush = [&] {
        if(cur.find_first_not_of(' ') != std::string::npos) last = cur;
        cur.clear();
    };
    for(size_t i = 0; i < chunk.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(chunk[i]);
        if(c == 0x1b) {
            if(i + 1 < chunk.size() && chunk[i + 1] == '[')
                for(i += 2;
                    i < chunk.size() && (chunk[i] < 0x40 || chunk[i] > 0x7e);
                    ++i) {
                }
        } else if(c == '\n' || c == '\r') {
            flush();
        } else if(c == '\t') {
            cur += ' ';
        } else if(c >= 0x20 && c != 0x7f) {
            cur += static_cast<char>(c);
        }
    }
    flush();
    return last;
}

using strutil::last_line;

using strutil::have_exe;

fs::path pkg_dir(std::string_view name) {
    return fs::path(lsp_pkg_root()) / name;
}

std::optional<Json> read_receipt(std::string_view name) {
    std::ifstream in(pkg_dir(name) / ".winter.json", std::ios::binary);
    if(!in) return std::nullopt;
    const std::string txt{std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>()};
    return Json::parse(txt);
}

// a server name or a package name -> the package
std::string package_of(std::string_view what) {
    if(std::string p = lsp_db_package_of(what); !p.empty()) return p;
    return lsp_installed(what) ? std::string(what) : std::string();
}

// A winter-made link or wrapper for this package, i.e. safe to remove with it.
bool is_ours(const fs::path& link, const fs::path& dir) {
    std::error_code ec;
    if(fs::is_symlink(link, ec))
        return fs::read_symlink(link, ec).string().starts_with(dir.string());
    std::ifstream in(link, std::ios::binary);
    const std::string txt{std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>()};
    return txt.starts_with("#!/bin/sh\nexec ") &&
           txt.find(dir.string()) != std::string::npos;
}

bool link_bin(const BinLink& b, const fs::path& dir) {
    std::error_code ec;
    const fs::path bindir = lsp_bin_dir(), link = bindir / b.name;
    fs::create_directories(bindir, ec);
    fs::remove(link, ec);
    const fs::path target = fs::absolute(dir / b.path, ec);
    if(b.runner.empty()) {
        fs::create_symlink(target, link, ec);
        return !ec;
    }
    {
        std::ofstream o(link, std::ios::binary | std::ios::trunc);
        o << "#!/bin/sh\nexec " << b.runner << " " << q(target.string())
          << " \"$@\"\n";
        if(!o) return false;
    }
    fs::permissions(link,
                    fs::perms::owner_all | fs::perms::group_read |
                        fs::perms::group_exec | fs::perms::others_read |
                        fs::perms::others_exec,
                    ec);
    return !ec;
}

std::set<std::string> g_busy;
std::map<std::string, std::string> g_prog, g_fail, g_log;  // package -> ...

// Job output without escape sequences, the last 32 KB of it.
std::string clean_log(std::string_view s) {
    std::string o;
    for(size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if(c == 0x1b) {
            if(i + 1 < s.size() && s[i + 1] == '[')
                for(i += 2; i < s.size() && (s[i] < 0x40 || s[i] > 0x7e); ++i) {
                }
        } else if(c == '\r') {
            if(i + 1 >= s.size() || s[i + 1] != '\n') o += '\n';
        } else if(c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7f)) {
            o += static_cast<char>(c);
        }
    }
    constexpr size_t kMax = 32 * 1024;
    if(o.size() > kMax) o.erase(0, o.size() - kMax);
    return o;
}
std::function<void()> g_changed;
void changed() {
    if(g_changed) g_changed();
}

void run_install(const std::string& name,
                 LspProgress progress0,
                 LspDone done0) {
    if(g_busy.contains(name))
        return done0(false, std::format("{}: already installing", name));
    g_fail.erase(name);
    g_log.erase(name);
    const LspProgress progress = [name, progress0](std::string_view l) {
        g_prog[name] = std::string(l);
        changed();
        if(progress0) progress0(l);
    };
    const LspDone done = [name, done0](bool ok, std::string msg) {
        g_prog.erase(name);
        if(ok) g_fail.erase(name);
        else g_fail[name] = msg;
        if(!ok && !g_log.contains(name)) g_log[name] = msg;
        changed();
        if(done0) done0(ok, std::move(msg));
    };
    const Json& pkg = lsp_db_package(name);
    if(!pkg.is_object())
        return done(false, std::format("{}: no recipe (:lsp refresh)", name));
    InstallPlan plan = lsp_plan(pkg, lsp_platform());
    if(!plan.error.empty())
        return done(false, std::format("{}: {}", name, plan.error));
    for(const std::string& t : plan.tools)
        if(!have_exe(t))
            return done(false, std::format("{}: needs `{}` on PATH", name, t));

    const fs::path dir = pkg_dir(name),
                   old = fs::path(lsp_pkg_root()) / (name + ".old");
    std::error_code ec;
    fs::create_directories(lsp_pkg_root(), ec);
    fs::remove_all(old, ec);
    if(fs::exists(dir, ec)) fs::rename(dir, old, ec);
    fs::create_directories(dir, ec);
    if(ec) {
        if(fs::exists(old)) fs::rename(old, dir, ec);
        return done(false,
                    std::format("{}: can't create {}", name, dir.string()));
    }
    const std::string version(pkg["version"].as_str()),
        purl(pkg["purl"].as_str());
    g_busy.insert(name);
    if(progress) progress(std::format("{} {}: installing...", name, version));
    const JobId id = job_start(
        {.cmd = "cd " + q(dir.string()) + "\n" + plan.script,
         .on_data =
             [progress](std::string_view d) {
                 if(!progress) return;
                 const std::string l = status_line(d);
                 if(!l.empty()) progress(l);
             },
         .on_exit =
             [=](JobResult r) {
                 g_busy.erase(name);
                 g_log[name] = clean_log(r.out);
                 std::error_code e;
                 const auto rollback = [&](const std::string& why) {
                     fs::remove_all(dir, e);
                     if(fs::exists(old, e)) fs::rename(old, dir, e);
                     done(false, std::format("{}: {}", name, why));
                 };
                 if(r.code != 0) return rollback(status_line(r.out));
                 for(const BinLink& b : plan.bins)
                     if(!fs::exists(dir / b.path, e))
                         return rollback(std::format(
                             "installed, but {} is missing", b.path));
                 // the old install's links go before the new ones are made
                 if(std::ifstream pin(old / ".winter.json", std::ios::binary);
                    pin) {
                     const std::string t{std::istreambuf_iterator<char>(pin),
                                         std::istreambuf_iterator<char>()};
                     if(const auto pj = Json::parse(t))
                         for(const Json& b : (*pj)["bins"].items()) {
                             const fs::path l =
                                 fs::path(lsp_bin_dir()) / b.as_str();
                             if(is_ours(l, old)) fs::remove(l, e);
                         }
                 }
                 Json bins = Json::arr();
                 for(const BinLink& b : plan.bins) {
                     if(!link_bin(b, dir))
                         return rollback(std::format("can't link {}", b.name));
                     bins.push(b.name);
                 }
                 Json rec = Json::obj();
                 rec.set("name", name);
                 rec.set("version", version);
                 rec.set("purl", purl);
                 rec.set("installed",
                         static_cast<int64_t>(
                             std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now()
                                     .time_since_epoch())
                                 .count()));
                 rec.set("bins", std::move(bins));
                 std::ofstream(dir / ".winter.json",
                               std::ios::binary | std::ios::trunc)
                     << rec.dump();
                 fs::remove_all(old, e);
                 lsp_auto_enable();
                 done(true, std::format("{} {} installed", name, version));
             }});
    if(!id) {
        g_busy.erase(name);
        std::error_code e;
        fs::remove_all(dir, e);
        if(fs::exists(old, e)) fs::rename(old, dir, e);
        done(false, std::format("{}: can't start the installer", name));
    }
}

// Several installs, one after another: the next starts when the last finished.
struct UpdateRun : std::enable_shared_from_this<UpdateRun> {
    std::vector<std::string> todo;
    LspProgress progress;
    LspDone done;
    size_t i = 0;
    std::string summary;

    void next() {
        if(i == todo.size()) return done(true, "updated " + summary);
        run_install(todo[i],
                    progress,
                    [self = shared_from_this()](bool ok, std::string msg) {
                        if(!ok) return self->done(false, msg);
                        self->summary += (self->summary.empty() ? "" : ", ") +
                                         self->todo[self->i];
                        ++self->i;
                        self->next();
                    });
    }
};

bool outdated(const std::string& name) {
    const auto r = read_receipt(name);
    const Json& p = lsp_db_package(name);
    return r && p.is_object() &&
           (*r)["version"].as_str() != p["version"].as_str();
}

// What the picker's enable/disable keys decided, kept across runs:
// <data>/lsp/enabled.json = {"on": [server...], "off": [server...]}
struct Overrides {
    std::vector<std::string> on, off;
};

fs::path overrides_file() { return fs::path(lsp_db_dir()) / "enabled.json"; }

Overrides read_overrides() {
    Overrides o;
    std::ifstream in(overrides_file(), std::ios::binary);
    if(!in) return o;
    const std::string txt{std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>()};
    const auto j = Json::parse(txt);
    if(!j) return o;
    const auto load = [&](const char* key, std::vector<std::string>& out) {
        if((*j)[key].is_array())
            for(const Json& v : (*j)[key].items()) out.emplace_back(v.as_str());
    };
    load("on", o.on);
    load("off", o.off);
    return o;
}

void write_overrides(const Overrides& o) {
    Json on = Json::arr(), off = Json::arr();
    for(const std::string& n : o.on) on.push(n);
    for(const std::string& n : o.off) off.push(n);
    Json j = Json::obj();
    j.set("on", std::move(on));
    j.set("off", std::move(off));
    std::error_code ec;
    fs::create_directories(overrides_file().parent_path(), ec);
    std::ofstream(overrides_file(), std::ios::binary | std::ios::trunc)
        << j.dump();
}

void apply_overrides() {
    const Overrides o = read_overrides();
    Json yes = Json::obj(), no = Json::obj();
    yes.set("enabled", true);
    no.set("enabled", false);
    for(const std::string& n : o.on)
        if(!lsp_enabled(n)) lsp_configure(n, yes);
    for(const std::string& n : o.off)
        if(lsp_enabled(n)) lsp_configure(n, no);
}

}  // namespace

std::string lsp_pkg_root() { return lsp_db_dir() + "/packages"; }
std::string lsp_bin_dir() { return lsp_db_dir() + "/bin"; }

std::string lsp_resolve_exe(std::string_view cmd0) {
    if(cmd0.empty() || cmd0.find('/') != std::string_view::npos)
        return std::string(cmd0);
    const fs::path p = fs::path(lsp_bin_dir()) / cmd0;
    std::error_code ec;
    return fs::exists(p, ec) ? p.string() : std::string(cmd0);
}

bool lsp_exe_found(std::string_view cmd0) {
    const std::string c = lsp_resolve_exe(cmd0);
    if(c.find('/') != std::string::npos) return access(c.c_str(), X_OK) == 0;
    return have_exe(c);
}

bool lsp_installed(std::string_view package) {
    std::error_code ec;
    return fs::exists(pkg_dir(package) / ".winter.json", ec);
}

std::vector<std::string> lsp_installed_names() {
    std::vector<std::string> out;
    std::error_code ec;
    for(const auto& e : fs::directory_iterator(lsp_pkg_root(), ec))
        if(e.is_directory() && lsp_installed(e.path().filename().string()))
            out.push_back(e.path().filename().string());
    std::ranges::sort(out);
    return out;
}

void lsp_install(std::string_view what, LspProgress progress, LspDone done) {
    const std::string pkg = package_of(what);
    if(pkg.empty())
        return done(
            false,
            std::format("{}: not a known server or package (:lsp refresh)",
                        what));
    run_install(pkg, std::move(progress), std::move(done));
}

void lsp_update(std::string_view what, LspProgress progress, LspDone done) {
    std::vector<std::string> todo;
    if(what.empty()) {
        for(const std::string& n : lsp_installed_names())
            if(outdated(n)) todo.push_back(n);
    } else {
        const std::string pkg = package_of(what);
        if(pkg.empty() || !lsp_installed(pkg))
            return done(false, std::format("{}: not installed", what));
        if(outdated(pkg)) todo.push_back(pkg);
    }
    if(todo.empty()) return done(true, "everything is up to date");
    auto run = std::make_shared<UpdateRun>();
    run->todo = std::move(todo);
    run->progress = std::move(progress);
    run->done = std::move(done);
    run->next();
}

void lsp_auto_enable() {
    if(opts.lsp_auto_enable)
        for(const std::string& n : lsp_db_names()) {
            const std::string pkg = lsp_db_package_of(n);
            if(!pkg.empty() && lsp_installed(pkg)) lsp_register_auto(n);
        }
    apply_overrides();
}

std::string lsp_set_enabled(std::string_view server, bool on) {
    Overrides o = read_overrides();
    const std::string s(server);
    std::erase(o.on, s);
    std::erase(o.off, s);
    (on ? o.on : o.off).push_back(s);
    write_overrides(o);
    Json j = Json::obj();
    j.set("enabled", on);
    if(std::string e = lsp_configure(server, std::move(j)); !e.empty())
        return e;
    return std::format("{}: {}", server, on ? "enabled" : "disabled");
}

std::string lsp_install_log(std::string_view package) {
    const auto it = g_log.find(std::string(package));
    return it == g_log.end() ? std::string() : it->second;
}

std::string lsp_uninstall(std::string_view what) {
    const std::string pkg = package_of(what);
    if(pkg.empty() || !lsp_installed(pkg))
        return std::format("{}: not installed", what);
    if(g_busy.contains(pkg)) return std::format("{}: installing, wait", pkg);
    const fs::path dir = pkg_dir(pkg);
    std::error_code ec;
    if(const auto r = read_receipt(pkg))
        for(const Json& b : (*r)["bins"].items()) {
            const fs::path l = fs::path(lsp_bin_dir()) / b.as_str();
            if(is_ours(l, dir)) fs::remove(l, ec);
        }
    fs::remove_all(dir, ec);
    if(ec) return std::format("{}: can't remove {}", pkg, dir.string());
    for(const std::string& n : lsp_db_names())
        if(lsp_db_package_of(n) == pkg) lsp_unregister_auto(n);
    g_fail.erase(pkg);
    changed();
    return std::format("{} uninstalled", pkg);
}

std::string lsp_list_text() {
    const std::vector<std::string> names = lsp_installed_names();
    if(names.empty())
        return "no language servers installed by winter\n\n"
               ":lsp install <server>   e.g. :lsp install lua_ls\n";
    std::string o = std::format("installed ({}):\n", names.size());
    const std::vector<std::string> servers = lsp_db_names();
    for(const std::string& n : names) {
        const auto r = read_receipt(n);
        const std::string have((*r)["version"].as_str());
        std::string used;
        for(const std::string& s : servers)
            if(lsp_db_server(s)["package"].as_str() == n)
                used += (used.empty() ? "" : ", ") + s;
        o += std::format("  {:<32} {:<14}", n, have);
        if(outdated(n))
            o += std::format(" -> {} available",
                             lsp_db_package(n)["version"].as_str());
        if(!used.empty()) o += "  [" + used + "]";
        o += "\n";
    }
    o += "\n:lsp update   :lsp uninstall <name>   :lsp install <server>\n";
    return o;
}

void lsp_on_change(std::function<void()> fn) { g_changed = std::move(fn); }

std::vector<LspRow> lsp_rows() {
    static std::map<std::string, std::string> plan_err;
    const Platform pf = lsp_platform();
    std::vector<LspRow> out;
    for(const std::string& s : lsp_db_names()) {
        const Json& e = lsp_db_server(s);
        LspRow r;
        r.server = s;
        r.package = lsp_db_package_of(s);
        r.enabled = lsp_enabled(s);
        if(e["filetypes"].is_array())
            for(const Json& f : e["filetypes"].items())
                r.filetypes.emplace_back(f.as_str());
        const std::string cmd(e["cmd"][size_t{0}].as_str());
        const bool found = !cmd.empty() && lsp_exe_found(cmd);
        const std::string& pk = r.package;

        if(pk.empty()) {
            r.state = found ? PkgState::OnPath : PkgState::Unsupported;
            if(!found) r.note = "no install recipe";
        } else if(g_busy.contains(pk)) {
            r.state = PkgState::Installing;
            r.note = g_prog[pk];
        } else if(const auto rc = read_receipt(pk)) {
            r.have = std::string((*rc)["version"].as_str());
            r.latest = std::string(lsp_db_package(pk)["version"].as_str());
            r.state = (!r.latest.empty() && r.have != r.latest)
                          ? PkgState::Outdated
                          : PkgState::Installed;
        } else if(g_fail.contains(pk)) {
            r.state = PkgState::Failed;
            r.note = g_fail[pk];
        } else if(found) {
            r.state = PkgState::OnPath;
        } else {
            const Json& pj = lsp_db_package(pk);
            r.latest = std::string(pj["version"].as_str());
            const std::string key = pk + "@" + r.latest;
            auto it = plan_err.find(key);
            if(it == plan_err.end())
                it = plan_err.emplace(key, lsp_plan(pj, pf).error).first;
            r.state = it->second.empty() ? PkgState::Available
                                         : PkgState::Unsupported;
            r.note = it->second;
        }
        out.push_back(std::move(r));
    }
    const auto rank = [](PkgState s) {
        switch(s) {
            case PkgState::Installing: return 0;
            case PkgState::Outdated: return 1;
            case PkgState::Installed: return 2;
            case PkgState::Failed: return 3;
            case PkgState::OnPath: return 4;
            case PkgState::Available: return 5;
            case PkgState::Unsupported: return 6;
        }
        return 7;
    };
    std::ranges::stable_sort(
        out, {}, [&](const LspRow& r) { return rank(r.state); });
    return out;
}
