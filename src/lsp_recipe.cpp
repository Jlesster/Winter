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

#include "lsp_recipe.hpp"
#include <sys/utsname.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <system_error>
#include "strutil.hpp"

namespace {

std::string q(std::string_view s) { return strutil::sh_quote(s); }

std::string trim(std::string_view s) { return std::string(strutil::trim(s)); }

std::string pct_decode(std::string_view s) {
    std::string o;
    for(size_t i = 0; i < s.size(); ++i) {
        if(s[i] == '%' && i + 2 < s.size() &&
           std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
           std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += static_cast<char>(
                std::stoi(std::string(s.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// pkg:type/namespace/name@version?k=v&k2=v2#subpath
struct Purl {
    std::string name;  // everything between "pkg:type/" and "@version", decoded
    std::string version;
    std::string subpath;
    std::map<std::string, std::string> qual;
};

Purl parse_purl(std::string_view id) {
    Purl p;
    if(id.starts_with("pkg:")) id.remove_prefix(4);
    id.remove_prefix(std::min(id.size(), id.find('/') + 1));  // the type
    if(const size_t h = id.find('#'); h != std::string_view::npos) {
        p.subpath = pct_decode(id.substr(h + 1));
        id = id.substr(0, h);
    }
    if(const size_t qm = id.find('?'); qm != std::string_view::npos) {
        std::string_view qs = id.substr(qm + 1);
        id = id.substr(0, qm);
        while(!qs.empty()) {
            const size_t amp = qs.find('&');
            const std::string_view kv = qs.substr(0, amp);
            const size_t eq = kv.find('=');
            p.qual[std::string(kv.substr(0, eq))] =
                eq == std::string_view::npos ? ""
                                             : pct_decode(kv.substr(eq + 1));
            qs = amp == std::string_view::npos ? std::string_view{}
                                               : qs.substr(amp + 1);
        }
    }
    if(const size_t at = id.rfind('@');
       at != std::string_view::npos && at > 0) {
        p.version = pct_decode(id.substr(at + 1));
        id = id.substr(0, at);
    }
    p.name = pct_decode(id);
    return p;
}

// ---- templates: {{version}}, {{ version | strip_prefix "v" }},
// {{source.asset.bin}}

struct Ctx {
    std::string version;
    const Json* asset = nullptr;
    std::string error;
};

std::string apply_filter(std::string v, std::string_view f) {
    const std::string t = trim(f);
    const size_t sp = t.find(' ');
    const std::string name = t.substr(0, sp);
    std::string arg;
    if(sp != std::string::npos) {
        arg = trim(std::string_view(t).substr(sp + 1));
        if(arg.size() >= 2 && arg.front() == '"' && arg.back() == '"')
            arg = arg.substr(1, arg.size() - 2);
    }
    if(name == "strip_prefix" && v.starts_with(arg)) v.erase(0, arg.size());
    else if(name == "strip_suffix" && v.ends_with(arg))
        v.resize(v.size() - arg.size());
    return v;
}

std::string var_value(const std::string& var, Ctx& c) {
    if(var == "version") return c.version;
    // the chosen entry of source.asset (github), source.download or
    // source.build (generic): all three are "the entry for this platform"
    std::string_view pre;
    for(const std::string_view k :
        {"source.asset.", "source.download.", "source.build."})
        if(var.starts_with(k)) pre = k;
    if(!pre.empty() && c.asset) {
        const Json* cur = c.asset;
        std::string rest = var.substr(pre.size());
        while(cur && !rest.empty()) {
            const size_t dot = rest.find('.');
            cur = &(*cur)[rest.substr(0, dot)];
            rest =
                dot == std::string::npos ? std::string() : rest.substr(dot + 1);
        }
        if(cur && cur->is_string()) {
            std::string s(cur->as_str());
            if(var == "source.asset.file")  // the file, not where it unpacks to
                s = s.substr(0, s.find(':'));
            return s;
        }
        c.error =
            "recipe refers to '" + var + "' which this platform's asset lacks";
        return {};
    }
    if(var.starts_with("source.build") || var.starts_with("source.download"))
        c.error = "needs a build step (not supported yet)";
    else c.error = "unknown recipe variable '" + var + "'";
    return {};
}

std::string render(std::string in, Ctx& c) {
    for(int round = 0; round < 3 && c.error.empty(); ++round) {
        std::string out;
        bool any = false;
        for(size_t i = 0; i < in.size();) {
            const size_t open = in.find("{{", i);
            if(open == std::string::npos) {
                out.append(in, i, std::string::npos);
                break;
            }
            const size_t close = in.find("}}", open);
            if(close == std::string::npos) {
                c.error = "unterminated {{ in recipe";
                return {};
            }
            out.append(in, i, open - i);
            std::string expr = in.substr(open + 2, close - open - 2);
            std::vector<std::string> parts;
            for(size_t s = 0; s <= expr.size();) {
                size_t bar = expr.find('|', s);
                if(bar == std::string::npos) bar = expr.size();
                parts.push_back(expr.substr(s, bar - s));
                s = bar + 1;
            }
            std::string v = var_value(trim(parts[0]), c);
            for(size_t k = 1; k < parts.size(); ++k)
                v = apply_filter(std::move(v), parts[k]);
            out += v;
            any = true;
            i = close + 2;
        }
        in = std::move(out);
        if(!any) break;
    }
    return in;
}

// ---- helpers

const Json* pick_asset(const Json& assets,
                       const std::vector<std::string>& targets) {
    std::vector<const Json*> list;
    if(assets.is_array())
        for(const Json& a : assets.items()) list.push_back(&a);
    else if(assets.is_object()) list.push_back(&assets);
    for(const std::string& t : targets)
        for(const Json* a : list) {
            const Json& tg = (*a)["target"];
            if(tg.is_string() && tg.as_str() == t) return a;
            if(tg.is_array())
                for(const Json& x : tg.items())
                    if(x.as_str() == t) return a;
        }
    for(const Json* a : list)  // one asset for every platform
        if(!(*a)["target"].is_string() && !(*a)["target"].is_array()) return a;
    return nullptr;
}

// "node:extension/server.js" -> runner "node", path "extension/server.js"
bool split_runner(std::string spec, std::string& runner, std::string& path) {
    static const std::map<std::string, std::string> kRunners = {
        {"exec",     ""         },
        {"node",     "node"     },
        {"java-jar", "java -jar"},
        {"dotnet",   "dotnet"   },
        {"ruby",     "ruby"     },
        {"php",      "php"      },
        {"python",   "python3"  },
    };
    const size_t c = spec.find(':');
    if(c != std::string::npos) {
        if(const auto it = kRunners.find(spec.substr(0, c));
           it != kRunners.end()) {
            runner = it->second;
            path = spec.substr(c + 1);
            return true;
        }
        if(spec.find('/') == std::string::npos || c < spec.find('/'))
            return false;
    }
    runner.clear();
    path = std::move(spec);
    return true;
}

bool ends_with_any(const std::string& s,
                   std::initializer_list<const char*> exts) {
    return std::ranges::any_of(exts,
                               [&](const char* e) { return s.ends_with(e); });
}

InstallPlan fail(std::string msg) {
    InstallPlan p;
    p.error = std::move(msg);
    return p;
}

// package-level "bin": every entry is "<kind>:<name>" for the package-manager
// backends, which all put the executable in a known place
std::vector<BinLink>
manager_bins(const Json& bin, std::string_view kind, std::string_view dir) {
    std::vector<BinLink> out;
    if(!bin.is_object()) return out;
    for(const auto& [name, v] : bin.members()) {
        const std::string s(v.as_str());
        const std::string prefix = std::string(kind) + ":";
        if(!s.starts_with(prefix)) continue;
        out.push_back({name, std::string(dir) + s.substr(prefix.size()), ""});
    }
    return out;
}

InstallPlan plan_npm(const Json& pkg, const Purl& p) {
    InstallPlan r;
    r.tools = {"npm"};
    r.script =
        "set -eu\nnpm install --prefix . --no-audit --no-fund --no-progress "
        "--loglevel=error " +
        q(p.name + "@" + p.version);
    const Json& extra = pkg["source"]["extra_packages"];
    if(extra.is_array())
        for(const Json& e : extra.items()) r.script += " " + q(e.as_str());
    r.script += "\n";
    r.bins = manager_bins(pkg["bin"], "npm", "node_modules/.bin/");
    return r;
}

InstallPlan plan_pypi(const Json& pkg, const Purl& p) {
    InstallPlan r;
    r.tools = {"python3"};
    std::string spec = p.name;
    if(const auto e = p.qual.find("extra");
       e != p.qual.end() && !e->second.empty())
        spec += "[" + e->second + "]";
    spec += "==" + p.version;
    r.script = "set -eu\npython3 -m venv venv\nvenv/bin/python -m pip install "
               "--disable-pip-version-check --quiet " +
               q(spec);
    const Json& extra = pkg["source"]["extra_packages"];
    if(extra.is_array())
        for(const Json& e : extra.items()) r.script += " " + q(e.as_str());
    r.script += "\n";
    r.bins = manager_bins(pkg["bin"], "pypi", "venv/bin/");
    return r;
}

InstallPlan plan_cargo(const Json& pkg, const Purl& p) {
    InstallPlan r;
    r.tools = {"cargo"};
    const auto has = [&](const char* k) {
        const auto it = p.qual.find(k);
        return it != p.qual.end() ? it->second : std::string();
    };
    r.script = "set -eu\ncargo install --root .";
    if(has("locked") != "false") r.script += " --locked";
    if(const std::string f = has("features"); !f.empty())
        r.script += " --features " + q(f);
    if(const std::string repo = has("repository_url"); !repo.empty())
        r.script += " --git " + q(repo) +
                    (has("rev") == "true" ? " --rev " : " --tag ") +
                    q(p.version) + " " + q(p.name);
    else r.script += " --version " + q(p.version) + " " + q(p.name);
    r.script += "\n";
    r.bins = manager_bins(pkg["bin"], "cargo", "bin/");
    return r;
}

InstallPlan plan_golang(const Json& pkg, const Purl& p) {
    InstallPlan r;
    r.tools = {"go"};
    std::string mod = p.name;
    if(!p.subpath.empty()) mod += "/" + p.subpath;
    r.script = "set -eu\nmkdir -p bin\nGOBIN=\"$PWD/bin\" go install " +
               q(mod + "@" + p.version) + "\n";
    r.bins = manager_bins(pkg["bin"], "golang", "bin/");
    return r;
}

// package-level "bin" for recipes that unpack/build into the package dir:
// every value is "<path>" or "<runner>:<path>", templates allowed
bool plan_bins(const Json& bin, Ctx& c, InstallPlan& r, std::string& err) {
    if(!bin.is_object() || !bin.size()) {
        err = "no executables to link (an editor-extension package)";
        return false;
    }
    for(const auto& [name, v] : bin.members()) {
        std::string runner, path;
        const std::string value = render(std::string(v.as_str()), c);
        if(!c.error.empty()) {
            err = c.error;
            return false;
        }
        if(!split_runner(value, runner, path)) {
            err =
                "bin '" + value + "' is a kind of executable not supported yet";
            return false;
        }
        r.bins.push_back({name, path, runner});
        if(runner.empty())
            r.script += "chmod +x " + q(path) + " 2>/dev/null || true\n";
    }
    return true;
}

void need_tool(InstallPlan& r, std::string_view t) {
    if(std::ranges::find(r.tools, t) == r.tools.end())
        r.tools.emplace_back(t);
}

// Script lines that download <url> into the package dir as <file> and unpack
// it (into <dest> when given). An archive is unpacked and removed; anything
// else (a bare binary, a jar, a phar...) is left in place and made executable.
void append_fetch(InstallPlan& r,
                  const std::string& file,
                  const std::string& url,
                  const std::string& dest) {
    need_tool(r, "curl");
    r.script +=
        "curl -fsSL --retry 2 -o " + q(file) + " " + q(url) + "\n";
    const std::string into = dest.empty() ? "." : dest;
    if(!dest.empty()) r.script += "mkdir -p " + q(dest) + "\n";
    if(ends_with_any(file, {".tar.gz", ".tgz"})) {
        need_tool(r, "tar");
        r.script += "tar -xzf " + q(file) + " -C " + q(into) + "\nrm -f " +
                    q(file) + "\n";
    } else if(file.ends_with(".tar.xz")) {
        need_tool(r, "tar");
        r.script += "tar -xJf " + q(file) + " -C " + q(into) + "\nrm -f " +
                    q(file) + "\n";
    } else if(file.ends_with(".tar.bz2")) {
        need_tool(r, "tar");
        r.script += "tar -xjf " + q(file) + " -C " + q(into) + "\nrm -f " +
                    q(file) + "\n";
    } else if(ends_with_any(file, {".zip", ".vsix"})) {
        need_tool(r, "unzip");
        r.script += "unzip -q -o " + q(file) + " -d " + q(into) + "\nrm -f " +
                    q(file) + "\n";
    } else if(file.ends_with(".gz")) {
        need_tool(r, "gzip");
        const std::string out = file.substr(0, file.size() - 3);
        r.script += "gzip -dc " + q(file) + " > " + q(out) + "\nrm -f " +
                    q(file) + "\nchmod +x " + q(out) + "\n";
    } else {
        r.script += "chmod +x " + q(file) + " || true\n";
    }
}

// pkg:github/<owner>/<repo>@<tag|branch|sha> + source.build.run: fetch that ref
// and run the recipe's build commands inside the checkout
InstallPlan plan_github_build(const Json& pkg, const Purl& p) {
    const Json& build = pkg["source"]["build"];
    if(!build["run"].is_string() || build["run"].as_str().empty())
        return fail("source.build has no 'run'");
    InstallPlan r;
    r.tools = {"git"};
    if(build["requires"].is_array())
        for(const Json& t : build["requires"].items())
            r.tools.push_back(std::string(t.as_str()));
    const std::string url = "https://github.com/" + p.name + ".git";
    // init+fetch (not clone) so a tag, a branch and a bare commit sha all work
    r.script = "set -eu\ngit init -q .\ngit remote add origin " + q(url) +
               "\ngit fetch -q --depth 1 origin " + q(p.version) +
               "\ngit checkout -q FETCH_HEAD\n" +
               std::string(build["run"].as_str()) + "\n";
    Ctx c;
    c.version = p.version;
    std::string err;
    if(!plan_bins(pkg["bin"], c, r, err)) return fail(err);
    return r;
}

InstallPlan
plan_github_asset(const Json& pkg, const Purl& p, const Platform& pf) {
    const Json& assets = pkg["source"]["asset"];
    const Json* asset = pick_asset(assets, lsp_targets(pf));
    if(!asset)
        return fail("no release asset for " + pf.os + "/" + pf.arch +
                    (pf.musl ? " (musl)" : ""));
    Ctx c;
    c.version = p.version;
    c.asset = asset;
    if(!(*asset)["file"].is_string())
        return fail("the recipe lists several files; not supported yet");
    const std::string spec = render(std::string((*asset)["file"].as_str()), c);
    if(!c.error.empty()) return fail(c.error);
    const std::string file = spec.substr(0, spec.find(':'));
    std::string dest;
    if(const size_t col = spec.find(':'); col != std::string::npos)
        dest = spec.substr(col + 1);
    if(file.empty() || file.find('/') != std::string::npos)
        return fail("odd asset file name");

    InstallPlan r;
    r.script = "set -eu\n";
    append_fetch(r,
                 file,
                 "https://github.com/" + p.name + "/releases/download/" +
                     p.version + "/" + file,
                 dest);

    std::string err;
    if(!plan_bins(pkg["bin"], c, r, err)) return fail(err);
    return r;
}

// pkg:generic/...@<version> + source.download: a list of entries, each with an
// optional "target" (string or list; none = every platform) and "files", a map
// of <local name>[:<unpack dir>] -> url. The entry's other keys ("bin",
// "config"...) are reachable from the recipe as {{source.download.<key>}}.
InstallPlan
plan_generic_download(const Json& pkg, const Purl& p, const Platform& pf) {
    const Json* entry = pick_asset(pkg["source"]["download"], lsp_targets(pf));
    if(!entry)
        return fail("no download for " + pf.os + "/" + pf.arch +
                    (pf.musl ? " (musl)" : ""));
    const Json& files = (*entry)["files"];
    if(!files.is_object() || !files.size())
        return fail("the recipe lists no files to download");
    Ctx c;
    c.version = p.version;
    c.asset = entry;
    InstallPlan r;
    r.script = "set -eu\n";
    for(const auto& [key, url] : files.members()) {
        const std::string spec(key);
        const std::string file = spec.substr(0, spec.find(':'));
        std::string dest;
        if(const size_t col = spec.find(':'); col != std::string::npos)
            dest = spec.substr(col + 1);
        if(file.empty() || file.find('/') != std::string::npos)
            return fail("odd download file name '" + spec + "'");
        const std::string u = render(std::string(url.as_str()), c);
        if(!c.error.empty()) return fail(c.error);
        append_fetch(r, file, u, dest);
    }
    std::string err;
    if(!plan_bins(pkg["bin"], c, r, err)) return fail(err);
    return r;
}

// pkg:generic/... + source.build: a list of entries like source.download's,
// each with "run", an "env" map and "bin" (reached as {{source.build.bin.x}}).
InstallPlan
plan_generic_build(const Json& pkg, const Purl& p, const Platform& pf) {
    const Json* entry = pick_asset(pkg["source"]["build"], lsp_targets(pf));
    if(!entry)
        return fail("no build for " + pf.os + "/" + pf.arch +
                    (pf.musl ? " (musl)" : ""));
    if(!(*entry)["run"].is_string() || (*entry)["run"].as_str().empty())
        return fail("source.build has no 'run'");
    Ctx c;
    c.version = p.version;
    c.asset = entry;
    InstallPlan r;
    r.script = "set -eu\n";
    const Json& env = (*entry)["env"];
    if(env.is_object())
        for(const auto& [k, v] : env.members()) {
            const std::string val = render(std::string(v.as_str()), c);
            if(!c.error.empty()) return fail(c.error);
            r.script += "export " + std::string(k) + "=" + q(val) + "\n";
        }
    const std::string run = std::string((*entry)["run"].as_str());
    r.script += run + "\n";
    const Json& req = (*entry)["requires"];
    if(req.is_array())
        for(const Json& t : req.items()) need_tool(r, t.as_str());
    else  // no list: the program the command starts with
        need_tool(r, run.substr(0, run.find_first_of(" \t\n")));
    std::string err;
    if(!plan_bins(pkg["bin"], c, r, err)) return fail(err);
    return r;
}

}  // namespace

Platform lsp_platform() {
    Platform pf;
    utsname u{};
    if(uname(&u) != 0) return pf;
    const std::string sys = u.sysname, m = u.machine;
    pf.os = sys == "Darwin" ? "darwin" : "linux";
    if(m == "x86_64" || m == "amd64") pf.arch = "x64";
    else if(m == "aarch64" || m == "arm64") pf.arch = "arm64";
    else if(m == "i386" || m == "i686") pf.arch = "x86";
    else if(m.starts_with("armv7")) pf.arch = "armv7";
    else pf.arch = m;
    if(pf.os == "linux") {
        std::error_code ec;
        for(const char* dir : {"/lib", "/usr/lib"})
            for(const auto& e : std::filesystem::directory_iterator(dir, ec))
                if(e.path().filename().string().starts_with("ld-musl-"))
                    pf.musl = true;
    }
    return pf;
}

std::vector<std::string> lsp_targets(const Platform& pf) {
    std::vector<std::string> t;
    if(pf.os == "darwin") return {"darwin_" + pf.arch, "darwin", "unix"};
    std::vector<std::string> archs = {pf.arch};
    if(pf.arch == "armv7") archs = {"armv7", "armv7l", "arm"};
    for(const std::string& a : archs) {
        t.push_back("linux_" + a + (pf.musl ? "_musl" : "_gnu"));
        t.push_back("linux_" + a);
    }
    t.push_back("linux");
    t.push_back("unix");
    return t;
}

InstallPlan lsp_plan(const Json& pkg, const Platform& pf) {
    const std::string type(pkg["type"].as_str());
    const Purl p = parse_purl(pkg["purl"].as_str());
    if(p.version.empty()) return fail("recipe has no version");
    if(type == "npm") return plan_npm(pkg, p);
    if(type == "pypi") return plan_pypi(pkg, p);
    if(type == "cargo") return plan_cargo(pkg, p);
    if(type == "golang") return plan_golang(pkg, p);
    if(type == "github") {
        if(pkg["source"]["build"].is_object()) return plan_github_build(pkg, p);
        if(pkg["source"]["asset"].is_null())
            return fail("needs a build step (not supported yet)");
        return plan_github_asset(pkg, p, pf);
    }
    if(type == "generic") {
        const Json& src = pkg["source"];
        if(src["download"].is_array() || src["download"].is_object())
            return plan_generic_download(pkg, p, pf);
        if(src["build"].is_array() || src["build"].is_object())
            return plan_generic_build(pkg, p, pf);
        return fail("generic package with no download or build");
    }
    return fail(type + " packages are not supported yet");
}
