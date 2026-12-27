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

#include "filetype.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include "parser.hpp"
#include "strutil.hpp"

namespace {

using Pair = std::pair<std::string_view, std::string_view>;

using strutil::lower;

// Results are handed out as views; the pool never frees.
std::string_view intern(std::string s) {
    static std::set<std::string, std::less<>> pool;
    return *pool.insert(std::move(s)).first;
}

// ---- curated rules (always win over synced data) ---------------------------



// Languages with no row in parsers.inc (compiled in, or no grammar of their
// own). Same fields as a row: language, extensions, file patterns.
struct Owns {
    std::string_view lang, exts, files;
};
constexpr Owns kUnlisted[] = {
    {"lua", ".lua", ""},
    {"c", ".c .h", ""},
    {"cpp", ".cpp .cc .cxx .hpp .hh", ""},
    {"java", ".java", ""},
    {"rust", ".rs", ""},
    {"jsonl", ".jsonl .ndjson", ""},
};

// Interpreter basename (version suffix stripped) -> language.
constexpr Pair kInterps[] = {
    {"sh",      "bash"      },
    {"bash",    "bash"      },
    {"dash",    "bash"      },
    {"ash",     "bash"      },
    {"ksh",     "bash"      },
    {"mksh",    "bash"      },
    {"zsh",     "zsh"       },
    {"fish",    "fish"      },
    {"python",  "python"    },
    {"node",    "javascript"},
    {"nodejs",  "javascript"},
    {"bun",     "javascript"},
    {"deno",    "typescript"},
    {"ruby",    "ruby"      },
    {"perl",    "perl"      },
    {"lua",     "lua"       },
    {"luajit",  "lua"       },
    {"awk",     "awk"       },
    {"gawk",    "awk"       },
    {"mawk",    "awk"       },
    {"nawk",    "awk"       },
    {"php",     "php"       },
    {"rscript", "r"         },
    {"tclsh",   "tcl"       },
    {"nu",      "nu"        },
};

// Always rewritten (names people type, linguist aliases).
constexpr Pair kAlias[] = {
    {"sh",              "bash"      },
    {"shell",           "bash"      },
    {"shellscript",     "bash"      },
    {"shell-script",    "bash"      },
    {"jsonc",           "json"      },
    {"jsonlines",       "jsonl"     },
    {"ndjson",          "jsonl"     },
    {"js",              "javascript"},
    {"javascriptreact", "javascript"},
    {"ts",              "typescript"},
    {"typescriptreact", "tsx"       },
    {"py",              "python"    },
    {"c++",             "cpp"       },
    {"cs",              "c_sharp"   },
    {"c#",              "c_sharp"   },
    {"yml",             "yaml"      },
    {"rs",              "rust"      },
    {"md",              "markdown"  },
    {"rb",              "ruby"      },
    {"golang",          "go"        },
    {"tex",             "latex"     },
    {"vimscript",       "vim"       },
    {"viml",            "vim"       },
    {"htm",             "html"      },
    {"patch",           "diff"      },
};

// Used only when the first language has no usable parser.
constexpr Pair kFallback[] = {
    {"zsh",   "bash" },
    {"ksh",   "bash" },
    {"json5", "json" },
    {"jsonl", "jsonl"},
    // config grammars are close enough to stand in for one another
    {"toml",       "ini"       },
    {"ini",        "properties"},
    {"git_config", "ini"       },
    {"desktop",    "ini"       },
};

constexpr Pair kSubExts[] = {
    {".jsonl",  "jsonl"},
    {".ndjson", "jsonl"},
};
constexpr Pair kSubNames[] = {
    {"ndjson",    "jsonl"},
    {"jsonlines", "jsonl"},
};

std::string alias_of(std::string s) {
    s = lower(s);
    for(const auto& [a, b] : kAlias)
        if(s == a) return std::string(b);
    return s;
}

// ---- content heuristics (linguist heuristics.yml, via filetypes.tsv) --------
// One rule = a language plus clauses that must all hold. A clause is a list of
// regexes: "must" wants some line to match any of them, otherwise no line may.
struct Clause {
    bool must = true;
    std::vector<std::string> alts;
};
struct HRule {
    std::string
        lang;  // our grammar name, or "-" for one we have no grammar for
    std::vector<Clause> clauses;
};

// Linguist's patterns are Ruby (Onigmo) regexes, std::regex speaks ECMAScript.
// Translate what has an equivalent, leave the rest to fail at compile time (the
// rule is then skipped, never guessed): (?i) and (?i:...) become the icase
// flag, (?<name>...) a plain group, \A \z \Z \h their closest counterparts.
std::string ecma(std::string_view p, bool& icase) {
    std::string o;
    bool cls = false;
    for(size_t i = 0; i < p.size(); ++i) {
        const char c = p[i];
        if(c == '\\' && i + 1 < p.size()) {
            const char n = p[++i];
            if(n == 'A') o += '^';
            else if(n == 'z' || n == 'Z') o += '$';
            else if(n == 'h') o += cls ? "0-9a-fA-F" : "[0-9a-fA-F]";
            else o += {'\\', n};
            continue;
        }
        if(cls) {
            if(c == ']') cls = false;
            o += c;
            continue;
        }
        if(c == '[') {
            cls = true;
            o += c;
            if(i + 1 < p.size() && p[i + 1] == '^') o += p[++i];
            if(i + 1 < p.size() && p[i + 1] == ']') o += p[++i];
            continue;
        }
        if(c == '(' && i + 1 < p.size() && p[i + 1] == '?') {
            size_t j = i + 2;
            while(
                j < p.size() &&
                (std::isalpha(static_cast<unsigned char>(p[j])) || p[j] == '-'))
                ++j;
            if(j > i + 2 && j < p.size() && (p[j] == ')' || p[j] == ':')) {
                const std::string_view fl = p.substr(i + 2, j - i - 2);
                if(fl.substr(0, fl.find('-')).find('i') !=
                   std::string_view::npos)
                    icase = true;
                if(p[j] == ':') o += "(?:";
                i = j;  // (?i) vanishes, (?i:  becomes (?:
                continue;
            }
            if(p.substr(i, 3) == "(?>") {
                o += "(?:";
                i += 2;
                continue;
            }
            if(i + 2 < p.size() && p[i + 2] == '<' && i + 3 < p.size() &&
               p[i + 3] != '=' && p[i + 3] != '!') {
                const size_t e = p.find('>', i);
                if(e == std::string_view::npos) return {};
                o += '(';
                i = e;
                continue;
            }
        }
        o += c;
        // possessive quantifiers (a++, a*+, a?+): greedy is close enough
        if((c == '+' || c == '*' || c == '?') && i + 1 < p.size() &&
           p[i + 1] == '+' &&
           !(c == '?' && !o.empty() && o.size() >= 2 && o[o.size() - 2] == '('))
            ++i;
    }
    return o;
}

// nullptr when the pattern doesn't compile.
const std::regex* compiled(const std::string& pat) {
    static std::unordered_map<std::string, std::unique_ptr<std::regex>> cache;
    if(const auto it = cache.find(pat); it != cache.end())
        return it->second.get();
    std::unique_ptr<std::regex> re;
    try {
        bool icase = false;
        const std::string e = ecma(pat, icase);
        if(!e.empty())
            re = std::make_unique<std::regex>(e,
                                              icase ? std::regex::ECMAScript |
                                                          std::regex::icase
                                                    : std::regex::ECMAScript);
    } catch(const std::regex_error&) {
    }
    return cache.emplace(pat, std::move(re)).first->second.get();
}

// 1: some line matches, 0: none does, -1: the pattern can't be used here.
// Line by line (so ^ and $ mean what they mean in Ruby, and a long head can't
// run libstdc++'s recursive matcher off the stack).
int any_line(const std::vector<std::string_view>& lines,
             const std::string& pat) {
    const std::regex* re = compiled(pat);
    if(!re) return -1;
    try {
        for(const std::string_view l : lines)
            if(std::regex_search(l.data(), l.data() + l.size(), *re)) return 1;
    } catch(const std::regex_error&) {
        return -1;
    }
    return 0;
}

// The language of the first rule that holds; "" when none does; nullopt when a
// regex that mattered can't be evaluated (then nothing is decided).
std::optional<std::string>
run_group(const std::vector<HRule>& g,
          const std::vector<std::string_view>& lines) {
    for(const HRule& r : g) {
        bool ok = true;
        for(const Clause& c : r.clauses) {
            bool hit = false;
            for(const std::string& pat : c.alts) {
                const int m = any_line(lines, pat);
                if(m < 0) return std::nullopt;
                if(m > 0) {
                    hit = true;
                    break;
                }
            }
            if(hit != c.must) {
                ok = false;
                break;
            }
        }
        if(ok) return r.lang;
    }
    return std::string();
}

// ---- tables -----------------------------------------------------------------
using Map = std::unordered_map<std::string, std::string>;
struct Tables {
    Map names, exts, interps;     // declared by the grammars
    // file patterns with a '*' (whole name) or a '/' (end of the path)
    std::vector<std::pair<std::string, std::string>> globs, tails;
    Map gnames, gexts, ginterps;  // synced from linguist
    std::unordered_map<std::string, std::vector<std::string>>
        hext;  // ext -> groups
    std::unordered_map<std::string, std::vector<HRule>>
        hgroups;  // group -> rules
};
Tables g_t;
bool g_t_ok = false;
std::vector<std::string> g_langs;

std::string tsv_path() { return parser_data_dir() + "/filetypes.tsv"; }

void put(Map& m, std::string_view k, std::string_view v) {
    if(!k.empty() && !v.empty()) m.emplace(lower(k), std::string(v));
}

// "lang<TAB>+re<US>re<TAB>-re" -> a rule of group `gid`
void add_hrule(std::string_view gid, std::string_view v) {
    HRule r;
    size_t pos = v.find('\t');
    r.lang = std::string(v.substr(0, pos));
    while(pos != std::string_view::npos) {
        const size_t e = v.find('\t', pos + 1);
        const std::string_view c =
            v.substr(pos + 1, e == std::string_view::npos ? e : e - pos - 1);
        pos = e;
        if(c.empty() || (c[0] != '+' && c[0] != '-')) continue;
        Clause cl;
        cl.must = c[0] == '+';
        for(size_t s = 1; s <= c.size();) {
            size_t u = c.find('\x1f', s);
            if(u == std::string_view::npos) u = c.size();
            if(u > s) cl.alts.emplace_back(c.substr(s, u - s));
            s = u + 1;
        }
        r.clauses.push_back(std::move(cl));
    }
    g_t.hgroups[std::string(gid)].push_back(std::move(r));
}

// Extensions that say "a config of the directory's kind", not a language.
bool generic_ext(std::string_view e) {
    for(std::string_view g : {"",
                              ".conf",
                              ".local",
                              ".inc",
                              ".bak",
                              ".orig",
                              ".old",
                              ".dist",
                              ".example",
                              ".sample",
                              ".tmpl"})
        if(e == g) return true;
    return false;
}

bool glob1(std::string_view pat, std::string_view s) {
    if(pat == "*") return true;
    if(pat.starts_with('*')) return s.ends_with(pat.substr(1));
    if(pat.ends_with('*')) return s.starts_with(pat.substr(0, pat.size() - 1));
    return pat == s;
}

void load() {
    g_t = {};
    g_t_ok = true;
    g_langs.clear();
    for(const auto& [k, v] : kInterps) put(g_t.interps, k, v);
    const auto own = [](std::string_view lang,
                        std::string_view exts,
                        std::string_view files) {
        std::istringstream e{std::string(exts)}, f{std::string(files)};
        for(std::string x; e >> x;)
            if(!generic_ext(x)) put(g_t.exts, x, lang);
        for(std::string x; f >> x;)
            if(x.find('/') != std::string::npos)
                g_t.tails.emplace_back(lower(x), std::string(lang));
            else if(x.find('*') != std::string::npos)
                g_t.globs.emplace_back(lower(x), std::string(lang));
            else put(g_t.names, x, lang);
    };
    for(const Owns& o : kUnlisted) own(o.lang, o.exts, o.files);
    for(const ParserInfo& p : parser_table()) {
        g_langs.push_back(lower(p.name));
        own(p.name, p.exts, p.files);
    }
    std::ranges::sort(g_langs);
    std::ifstream in(tsv_path());
    for(std::string line; std::getline(in, line);) {
        const size_t a = line.find('\t');
        const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
        if(b == std::string::npos || a != 1) continue;
        const std::string_view key =
            std::string_view(line).substr(a + 1, b - a - 1);
        const std::string_view lang = std::string_view(line).substr(b + 1);
        switch(line[0]) {
            case 'e': put(g_t.gexts, key, lang); break;
            case 'n': put(g_t.gnames, key, lang); break;
            case 'i': put(g_t.ginterps, key, lang); break;
            case 'x': g_t.hext[std::string(key)].emplace_back(lang); break;
            case 'r': add_hrule(key, lang); break;
            default: break;
        }
    }
}

const std::string* find(const Map& m, const std::string& k) {
    const auto it = m.find(k);
    return it == m.end() ? nullptr : &it->second;
}

// First line of the form "#!/path/to/prog" or "#!/usr/bin/env [-S] [VAR=x]
// prog".
std::string shebang_interp(std::string_view l) {
    if(!l.starts_with("#!")) return {};
    l.remove_prefix(2);
    std::vector<std::string_view> tok;
    for(size_t i = 0; i < l.size();) {
        while(i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r'))
            ++i;
        const size_t s = i;
        while(i < l.size() && l[i] != ' ' && l[i] != '\t' && l[i] != '\r') ++i;
        if(i > s) tok.push_back(l.substr(s, i - s));
    }
    const auto base = [](std::string_view t) {
        return t.substr(
            t.rfind('/') == std::string_view::npos ? 0 : t.rfind('/') + 1);
    };
    size_t i = 0;
    if(tok.empty()) return {};
    std::string_view prog = base(tok[i++]);
    if(prog == "env") {
        while(i < tok.size() && (tok[i].starts_with('-') ||
                                 tok[i].find('=') != std::string_view::npos))
            ++i;
        if(i >= tok.size()) return {};
        prog = base(tok[i]);
    }
    std::string p = lower(prog);
    size_t n = p.size();  // python3.11 -> python, lua5.4 -> lua, ksh93 -> ksh
    while(n > 1 && (std::isdigit(static_cast<unsigned char>(p[n - 1])) ||
                    p[n - 1] == '.'))
        --n;
    p.resize(n);
    return p;
}

// ---- directory, wrapper and content rules -----------------------------------
// The nearest directory in this list decides the language of a file the
// extension can't place (~/.config/zsh/aliases, tmux/keys.conf,
// fish/functions/x).
struct DirRule {
    std::string_view dir, lang;
};
constexpr DirRule kDirs[] = {
    {"zsh",             "zsh"     },
    {".zsh",            "zsh"     },
    {"zshrc.d",         "zsh"     },
    {"bash",            "bash"    },
    {".bash",           "bash"    },
    {"bashrc.d",        "bash"    },
    {"bash-completion", "bash"    },
    {"profile.d",       "bash"    },
    {"fish",            "fish"    },
    {"tmux",            "tmux"    },
    {".tmux",           "tmux"    },
    {"hypr",            "hyprlang"},
    {"hyprland",        "hyprlang"},
    {"kitty",           "kitty"   },
};

// Grammars whose name as a file stem (kitty.conf, nginx.conf) really does name
// the format. make.conf or python.conf do not.
bool stem_names_format(std::string_view n) {
    for(std::string_view g : {"nginx", "kitty", "tmux", "hyprlang", "caddy"})
        if(n == g) return true;
    return false;
}

bool shellish(std::string_view l) {
    return l == "bash" || l == "zsh" || l == "fish";
}

// A whole-name match against grammar file-types is noise for names this
// common: half the grammars declare "config" or "rc".
bool too_generic(std::string_view n) {
    for(std::string_view g : {"config",
                              "conf",
                              "cfg",
                              "rc",
                              "settings",
                              "options",
                              "default",
                              "defaults",
                              "local",
                              "env"})
        if(n == g) return true;
    return false;
}

std::string_view fallback_for(std::string_view l) {
    for(const auto& [a, b] : kFallback)
        if(l == a) return b;
    return {};
}

struct TailRule {
    std::string_view tail, lang;
};

std::string_view by_tail(std::string_view path, std::string* hit = nullptr) {
    std::error_code ec;
    const std::filesystem::path p =
        std::filesystem::absolute(std::filesystem::path(path), ec)
            .lexically_normal();
    if(ec) return {};
    std::vector<std::string> comp;
    for(const auto& c : p)
        if(const std::string s = lower(c.string()); !s.empty() && s != "/")
            comp.push_back(s);
    for(const auto& [tail, lang] : g_t.tails) {
        std::vector<std::string_view> pat;
        const std::string_view t = tail;
        for(size_t i = 0; i <= t.size();) {
            size_t e = t.find('/', i);
            if(e == std::string_view::npos) e = t.size();
            pat.push_back(t.substr(i, e - i));
            i = e + 1;
        }
        if(pat.size() > comp.size()) continue;
        const size_t off = comp.size() - pat.size();
        bool ok = true;
        for(size_t i = 0; ok && i < pat.size(); ++i)
            ok = glob1(pat[i], comp[off + i]);
        if(ok) {
            if(hit) *hit = tail;
            return intern(lang);
        }
    }
    return {};
}

std::string infer_lang(std::string w) {
    if(!w.empty() && w.front() == '.') w.erase(0, 1);
    if(w.ends_with(".d")) w.resize(w.size() - 2);
    w = lower(w);
    if(w.size() < 3) return {};
    const auto lo = std::ranges::lower_bound(g_langs, w);
    if(lo == g_langs.end() || !lo->starts_with(w)) return {};
    if(*lo == w) return w;
    const auto nx = std::next(lo);
    return nx == g_langs.end() || !nx->starts_with(w) ? *lo : std::string();
}

// Absolute so a bare "aliases" opened from ~/.config/zsh still sees the
// directory; nothing here touches the disk except the cwd lookup.
std::string_view by_dir(std::string_view path,
                        std::string* hit = nullptr,
                        bool* inferred = nullptr) {
    std::error_code ec;
    const std::filesystem::path p =
        std::filesystem::absolute(std::filesystem::path(path), ec);
    if(ec) return {};
    const std::string name = p.filename().string();
    // README, LICENSE, COPYING: all-caps names are prose, not scripts
    if(name.empty() || std::ranges::none_of(name, [](unsigned char c) {
           return std::islower(c);
       }))
        return {};
    if(!generic_ext(lower(p.extension().string()))) return {};
    int depth = 0;
    for(auto d = p.parent_path(); d.has_relative_path();
        d = d.parent_path(), ++depth) {
        const std::string c = lower(d.filename().string());
        for(const DirRule& r : kDirs)
            if(c == r.dir) {
                if(hit) *hit = "'" + c + "'";
                return r.lang;
            }
        // An inferred name only counts for an application's own config
        // directory (~/.ssh, ~/.config/hypr, /etc/nginx), never for a project
        // folder: doc/ is not a Dockerfile, term/ is not Terraform.
        if(depth < 3 &&
           (c.starts_with('.') ||
            std::ranges::count(
                std::array<std::string_view, 3>{".config", "etc", "xdg"},
                lower(d.parent_path().filename().string())) > 0))
            if(const std::string l = infer_lang(c); !l.empty()) {
                if(inferred) *inferred = true;
                if(hit) *hit = "'" + c + "' (inferred from the grammar names)";
                return intern(l);
            }
    }
    return {};
}

// ".conf" of "statusbar.conf"; empty for "zshrc" and for dotfiles (".zshrc").
std::string ext_of(const std::string& lb) {
    const size_t d = lb.rfind('.');
    return d == std::string::npos || d == 0 ? std::string() : lb.substr(d);
}

// /nix/store/<32 char hash>-tmux.conf -> tmux.conf
std::string_view unstore(std::string_view b) {
    if(b.size() > 33 && b[32] == '-' &&
       std::ranges::all_of(b.substr(0, 32),
                           [](unsigned char c) { return std::isalnum(c); }))
        return b.substr(33);
    return b;
}

// foo.zsh.bak -> foo.zsh, tmux.conf.local -> tmux.conf, .zshrc~ -> .zshrc
std::string_view unwrap(std::string_view b) {
    for(std::string_view s : {".local",
                              ".bak",
                              ".orig",
                              ".old",
                              ".dist",
                              ".example",
                              ".sample",
                              ".tmpl",
                              "~"})
        if(b.size() > s.size() && b.ends_with(s))
            return b.substr(0, b.size() - s.size());
    return b;
}

// The file name as written, without a store hash, without a backup/override
// suffix; lower-cased and de-duplicated.
std::vector<std::string> variants(std::string_view base) {
    std::vector<std::string> v;
    const auto add = [&](std::string_view s) {
        std::string l = lower(s);
        if(!l.empty() && std::ranges::find(v, l) == v.end())
            v.push_back(std::move(l));
    };
    const std::string_view u = unstore(base);
    add(base);
    add(u);
    add(unwrap(u));
    return v;
}

// The name rules for one spelling of the file name, in two passes around the
// directory rules.
//   strict: exact names, prefixes, extensions we ship, and (for a specific
//           extension) the file-types installed grammars declare
//   loose:  what is left: for a generic or missing extension the grammars'
//           own file-types ("conf", "config", "rc" are claimed by half the
//           grammars out there), then the synced linguist extensions
// A generic extension (.conf, .local, ...) says "a config file", not which
// one, so it has to meet the directory and the content before the guesses.
std::string by_base(const std::string& lb, bool loose, std::string* why) {
    const bool generic = generic_ext(ext_of(lb));
    const auto got = [&](std::string l, const char* w) {
        if(why) *why = w;
        return l;
    };
    if(loose) {
        if(generic) {
            // kitty.conf, nginx.conf: the stem is a grammar's name. Not a
            // prefix of one: "todo" is not todotxt.
            const std::string stem = lb.substr(0, lb.find('.', 1));
            if(stem_names_format(stem) &&
               std::ranges::binary_search(g_langs, stem))
                return got(stem, "file name is a grammar name");
        }
        if(generic && !too_generic(lb))
            if(const auto l = parser_lang_for_file(lb); !l.empty())
                return got(std::string(l), "grammar file-types");
        for(size_t d = lb.find('.', 1); d != std::string::npos;
            d = lb.find('.', d + 1))
        {
            // ".conf" and friends never name a language, whoever claims them
            const std::string e = lb.substr(d);
            if(generic_ext(e)) continue;
            if(const auto* l = find(g_t.gexts, e))
                return got(*l, "linguist extension");
        }
        return {};
    }
    if(const auto* l = find(g_t.names, lb)) return got(*l, "file name");
    if(const auto* l = find(g_t.gnames, lb))
        return got(*l, "linguist file name");
    for(const auto& [pat, lang] : g_t.globs)
        if(glob1(pat, lb)) return got(lang, "file name pattern");
    // longest extension first: foo.d.ts tries ".d.ts" then ".ts"
    for(size_t d = lb.find('.', 1); d != std::string::npos;
        d = lb.find('.', d + 1))
        if(const auto* l = find(g_t.exts, lb.substr(d)))
            return got(*l, "extension");
    if(!generic)
        if(const auto l = parser_lang_for_file(lb); !l.empty())
            return got(std::string(l), "grammar file-types");
    return {};
}

struct PathHit {
    std::string lang;
    std::string why;
    bool dir = false;    // decided by the directory only
    bool loose = false;  // a guess for a generic extension
    // weak hits can be overruled by what the file says about itself
    bool weak() const { return dir || loose; }
};

PathHit by_path(std::string_view path) {
    const std::string_view base = path.substr(
        path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
    if(base.empty()) return {};
    const std::vector<std::string> vs = variants(base);
    std::string why;
    for(const std::string& v : vs)
        if(std::string l = by_base(v, false, &why); !l.empty())
            return {std::move(l), why, false, false};
    std::string tn;
    if(const auto l = by_tail(path, &tn); !l.empty())
        return {std::string(l), "path '" + tn + "'", false, false};
    std::string dn;
    bool guessed = false;
    if(const auto l = by_dir(path, &dn, &guessed); !l.empty())
        return {std::string(l), "directory " + dn, true, guessed};
    for(const std::string& v : vs)
        if(std::string l = by_base(v, true, &why); !l.empty())
            return {std::move(l), why, false, generic_ext(ext_of(v))};
    return {};
}

// Dotfile managers link into the store (or a dotfiles repo): when the link's
// own spelling says nothing, the target's name and directory may.
PathHit by_path_follow(std::string_view path) {
    std::string cur(path);
    for(int hop = 0;; ++hop) {
        PathHit h = by_path(cur);
        if(!h.lang.empty() && hop > 0) h.why += " of the symlink target";
        if(!h.lang.empty() || hop >= 4) return h;
        std::error_code ec;
        const std::filesystem::path p(cur);
        if(!std::filesystem::is_symlink(p, ec)) return {};
        std::filesystem::path t = std::filesystem::read_symlink(p, ec);
        if(ec) return {};
        if(t.is_relative()) t = p.parent_path() / t;
        cur = t.lexically_normal().string();
    }
}

// "#!/usr/bin/env zsh", "#!/nix/store/<hash>-bash-5.2/bin/bash", and
// "#! nix-shell -i python3 -p ..." (the -i interpreter is the language).
std::string by_shebang(std::string_view head) {
    const auto lookup = [](const std::string& in) -> std::string {
        if(const auto* l = find(g_t.interps, in)) return *l;
        if(const auto* l = find(g_t.ginterps, in)) return *l;
        return {};
    };
    const std::string in = shebang_interp(head.substr(0, head.find('\n')));
    if(in.empty()) return {};
    if(in != "nix-shell") return lookup(in);
    for(size_t pos = 0; pos < head.size();) {
        size_t e = head.find('\n', pos);
        if(e == std::string_view::npos) e = head.size();
        const std::string_view line = head.substr(pos, e - pos);
        pos = e + 1;
        const size_t i = line.find(" -i ");
        if(!line.starts_with("#!") || i == std::string_view::npos) continue;
        std::string_view rest = line.substr(i + 4);
        while(rest.starts_with(' ')) rest.remove_prefix(1);
        rest = rest.substr(0, rest.find(' '));
        return lookup(shebang_interp("#!/usr/bin/env " + std::string(rest)));
    }
    return {};
}

// "# vim: set ft=zsh :" in the first lines. Only languages we know, so a
// stray "ft=conf" can't switch highlighting off.
std::string by_modeline(std::string_view head) {
    int seen = 0;
    for(size_t pos = 0; pos < head.size() && seen < 5; ++seen) {
        size_t e = head.find('\n', pos);
        if(e == std::string_view::npos) e = head.size();
        const std::string_view line = head.substr(pos, e - pos);
        pos = e + 1;
        if(line.find("vim:") == std::string_view::npos &&
           line.find("vi:") == std::string_view::npos &&
           line.find("ex:") == std::string_view::npos)
            continue;
        for(std::string_view key : {"filetype=", "ft="}) {
            const size_t k = line.find(key);
            if(k == std::string_view::npos ||
               (k > 0 && std::isalnum(static_cast<unsigned char>(line[k - 1]))))
                continue;
            const size_t s = k + key.size();
            size_t t = s;
            while(t < line.size() &&
                  (std::isalnum(static_cast<unsigned char>(line[t])) ||
                   line[t] == '_' || line[t] == '-' || line[t] == '+'))
                ++t;
            if(t == s) continue;
            std::string l = alias_of(std::string(line.substr(s, t - s)));
            if(parser_known(l) || parser_builtin(l)) return l;
        }
    }
    return {};
}

// Constructs only one language has; weakest signal, used when nothing better
// placed the file.
std::string by_sniff(std::string_view head, std::string_view ext) {
    const std::string h = "\n" + std::string(head);
    const auto any = [&](std::initializer_list<std::string_view> ks) {
        for(std::string_view k : ks)
            if(h.find(k) != std::string::npos) return true;
        return false;
    };
    if(any({"\n#compdef",
            "\n#autoload",
            "\nsetopt ",
            "\nunsetopt ",
            "\nzstyle ",
            "\nbindkey ",
            "\nzmodload ",
            "\nemulate "}))
        return "zsh";
    if(ext == ".conf" && any({"\nset -g ",
                              "\nset -ga ",
                              "\nset-option ",
                              "\nbind-key ",
                              "\nsource-file ",
                              "\nset-window-option ",
                              "\nsetw "}))
        return "tmux";
    if((ext.empty() || ext == ".conf") && any({"\nexec-once",
                                               "\nwindowrule",
                                               "\nbindm",
                                               "\n$mainMod"}))
        return "hyprlang";
    if((ext.empty() || ext == ".conf") && any({"\nHost ", "\nMatch "}) &&
       any({"HostName ", "IdentityFile ", "ProxyJump ", "ForwardAgent "}))
        return "ssh_config";
    if(any({"\nshopt "})) return "bash";
    return {};
}

// What linguist's heuristics.yml say about the start of a file whose extension
// several languages claim (.h C/C++/ObjC, .m, .pl, .ts, ...). Empty when the
// extension isn't ambiguous, no rule matched, or the first one that did names a
// language we can't highlight.
std::string
by_heuristic(std::string_view path, std::string_view head, std::string* why) {
    if(g_t.hext.empty() || head.empty()) return {};
    const std::string_view base = path.substr(
        path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
    std::vector<std::string_view> lines;
    for(size_t pos = 0; pos < head.size() && lines.size() < 150;) {
        size_t e = head.find('\n', pos);
        if(e == std::string_view::npos) e = head.size();
        std::string_view l = head.substr(pos, e - pos);
        if(l.ends_with('\r')) l.remove_suffix(1);
        lines.push_back(l);
        pos = e + 1;
    }
    for(const std::string& v : variants(base))
        for(size_t d = v.find('.', 1); d != std::string::npos;
            d = v.find('.', d + 1)) {
            const auto it = g_t.hext.find(v.substr(d));
            if(it == g_t.hext.end()) continue;
            for(const std::string& gid : it->second) {
                const auto g = g_t.hgroups.find(gid);
                if(g == g_t.hgroups.end()) continue;
                const std::optional<std::string> r =
                    run_group(g->second, lines);
                if(!r || *r == "-") return {};
                if(r->empty()) continue;
                if(why) *why = "content heuristic for " + v.substr(d);
                return *r;
            }
        }
    return {};
}

// First syntax error in the tree, as a byte offset; UINT32_MAX when it parsed
// cleanly (a MISSING node counts).
uint32_t first_error(TSNode n) {
    if(!ts_node_has_error(n)) return UINT32_MAX;
    if(ts_node_is_error(n) || ts_node_is_missing(n))
        return ts_node_start_byte(n);
    for(uint32_t i = 0, c = ts_node_child_count(n); i < c; ++i) {
        const TSNode k = ts_node_child(n, i);
        if(ts_node_has_error(k)) return first_error(k);
    }
    return ts_node_start_byte(n);
}

bool ident_key(std::string_view k) {
    return !k.empty() && std::ranges::all_of(k, [](unsigned char c) {
        return std::isalnum(c) || std::strchr("_.-\"' ", c);
    });
}

std::string_view strip(std::string_view s) { return strutil::trim(s); }

// Would TOML accept this right-hand side? (string, number, bool, date, or the
// opening of an array / inline table)
bool toml_value(std::string_view v) {
    v = strip(v);
    if(v.empty()) return false;
    const char c = v.front();
    if(c == '"' || c == '\'') {
        const size_t e = v.find(c, v.starts_with("\"\"\"") ? 3 : 1);
        if(e == std::string_view::npos) return false;
        const std::string_view rest = strip(v.substr(e + 1));
        return rest.empty() || rest[0] == '#' || rest[0] == '"';
    }
    if(c == '[' || c == '{') return true;
    v = strip(v.substr(0, v.find('#')));
    if(v == "true" || v == "false") return true;
    const size_t s = v.starts_with('+') || v.starts_with('-') ? 1 : 0;
    return s < v.size() && std::isdigit(static_cast<unsigned char>(v[s])) &&
           std::ranges::all_of(v.substr(s), [](unsigned char x) {
               return std::isxdigit(x) || std::strchr("_.:+-xoTZ", x);
           });
}

// Which config format does the start of this file look like? Pure text shape,
// so it works with no grammar installed and never depends on which grammars
// happen to be. {} when it isn't clearly one of them.
std::string by_shape(std::string_view path, std::string_view head) {
    const std::string_view base = path.substr(
        path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
    if(base.empty() || !generic_ext(ext_of(lower(base)))) return {};
    if(std::ranges::none_of(base,
                            [](unsigned char c) { return std::islower(c); }))
        return {};  // README, LICENSE: prose

    size_t content = 0, section = 0, array_table = 0, odd_section = 0,
           sub_section = 0, eq = 0, eq_toml = 0, colon = 0, item = 0, open = 0,
           semi = 0, hypr = 0, nginx = 0, bare = 0, semi_comment = 0;
    char first = 0;
    int depth = 0;  // inside a multi-line TOML / JSON array
    for(size_t pos = 0; pos < head.size();) {
        size_t e = head.find('\n', pos);
        if(e == std::string_view::npos) {
            // a head cut off mid-line says nothing
            if(head.size() >= ft::kHeadBytes) break;
            e = head.size();
        }
        const std::string_view l = strip(head.substr(pos, e - pos));
        pos = e + 1;
        if(l.empty() || l[0] == '#' || l.starts_with("//")) continue;
        if(l[0] == ';') {
            ++semi_comment;
            continue;
        }
        if(!first) first = l[0];
        if(depth > 0) {
            if(l[0] == ']') --depth;
            continue;
        }
        if(l == "---") continue;
        ++content;

        const std::string_view word = l.substr(0, l.find_first_of(" \t={("));
        for(std::string_view k :
            {"exec-once", "windowrule", "windowrulev2", "layerrule", "bindm",
             "bindel", "bindl", "$mainMod"})
            if(word == k) ++hypr;
        if((word == "monitor" || word == "bind" || word == "env") &&
           l.find('=') != std::string_view::npos &&
           l.find(',') != std::string_view::npos)
            ++hypr;
        if(l.ends_with('{'))
            for(std::string_view k :
                {"general", "decoration", "animations", "dwindle", "gestures",
                 "listener", "background", "input-field"})
                if(word == k) ++hypr;
        for(std::string_view k :
            {"server", "location", "upstream", "worker_processes", "events",
             "http", "listen", "server_name", "proxy_pass"})
            if(word == k && (l.ends_with('{') || l.ends_with(';'))) ++nginx;

        if(l.front() == '[' && l.back() == ']') {
            ++section;
            if(l.starts_with("[[")) ++array_table;
            else {
                const std::string_view n = strip(l.substr(1, l.size() - 2));
                const size_t sp = n.find(' ');
                if(sp != std::string_view::npos) {
                    if(n.ends_with('"')) ++sub_section;
                    else ++odd_section;  // [Desktop Entry]
                }
            }
        } else if(l.ends_with('{')) {
            ++open;
        } else if(l == "}" || l == "};") {
            --content;
        } else if(l.ends_with(';')) {
            ++semi;
        } else if(l.starts_with("- ")) {
            ++item;
        } else if(const size_t k = l.find_first_of("=:");
                  k != std::string_view::npos && k > 0 &&
                  ident_key(strip(l.substr(0, k)))) {
            const std::string_view v = strip(l.substr(k + 1));
            if(l[k] == '=') {
                ++eq;
                if(toml_value(v)) ++eq_toml;
                if(v == "[" || (v.starts_with('[') && !v.ends_with(']')))
                    ++depth;
            } else if(v.empty() || l[k + 1] == ' ' || l[k + 1] == '\t') {
                ++colon;
            }
        } else if(ident_key(l) && l.find(' ') == std::string_view::npos) {
            ++bare;  // pacman.conf "Color"
        }
    }
    if(!content) return {};

    if(first == '{' ||
       (first == '[' && !section && eq == 0))
        return "json";
    if(hypr >= 1 && !section && colon <= hypr) return "hyprlang";
    if(nginx >= 1 && open >= 1 && semi >= 1) return "nginx";
    // blocks and statements belong to some other language: leave to the probe
    if(open + semi > eq + colon) return {};

    const size_t shaped = section + eq + colon + item;
    const size_t fit = shaped + (section ? bare : 0);
    if(shaped < 2 || fit * 10 < content * 7) return {};

    if(array_table) return "toml";
    if(colon > eq && !section) return "yaml";
    if(!eq && !section) return {};  // bullets alone are a todo list
    if(sub_section && eq_toml < eq) return "git_config";
    // every value valid TOML and nothing only INI allows
    if(eq && eq_toml == eq && !odd_section && !sub_section && !bare &&
       !semi_comment)
        return "toml";
    return eq || section ? "ini" : "";
}

// Last resort for an unclaimed file with no or a generic extension: if the
// head looks like a config (mostly "key = value", "key: value", [sections] or
// blocks), parse it with the installed config-style grammars and take the
// first, strictest first, that accepts it without errors. A head cut off at
// kHeadBytes may legitimately fail at its very end.
std::string by_probe(std::string_view path, std::string_view head) {
    if(head.size() < 24) return {};
    const std::string_view base = path.substr(
        path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
    if(base.empty() || !generic_ext(ext_of(lower(base)))) return {};
    if(std::ranges::none_of(base,
                            [](unsigned char c) { return std::islower(c); }))
        return {};  // README, LICENSE: prose
    size_t content = 0, shaped = 0, eq = 0, colon = 0, brace = 0, section = 0,
           item = 0;
    for(size_t pos = 0; pos < head.size();) {
        size_t e = head.find('\n', pos);
        if(e == std::string_view::npos) e = head.size();
        std::string_view l = head.substr(pos, e - pos);
        pos = e + 1;
        while(!l.empty() && std::isspace(static_cast<unsigned char>(l.front())))
            l.remove_prefix(1);
        while(!l.empty() && std::isspace(static_cast<unsigned char>(l.back())))
            l.remove_suffix(1);
        if(l.empty() || l[0] == '#' || l[0] == ';' || l.starts_with("//"))
            continue;
        ++content;
        if(l.front() == '[' && l.back() == ']') {
            ++shaped, ++section;
        } else if(l.back() == '{' || l == "}" || l == "};") {
            ++shaped, ++brace;
        } else if(l.back() == ';') {
            ++shaped;  // nginx / c-like statements
        } else if(l.starts_with("- ")) {
            ++shaped, ++item;  // yaml / bullet lists
        } else if(const size_t k = l.find_first_of("=:");
                  k != std::string_view::npos && k > 0 &&
                  std::ranges::all_of(l.substr(0, k), [](unsigned char c) {
                      return std::isalnum(c) || std::strchr("_.-$@/ \t\"", c);
                  })) {
            ++shaped;
            ++(l[k] == '=' ? eq : colon);
        }
    }
    const char first =
        head[head.find_first_not_of(" \t\r\n") == std::string_view::npos
                 ? 0
                 : head.find_first_not_of(" \t\r\n")];
    std::vector<std::string_view> cand;
    if(first == '{' || first == '[') cand.push_back("json");
    // bullets alone are a todo list, not yaml: need real key/section/block
    // lines
    if(shaped >= 3 && shaped * 10 >= content * 7 &&
       eq + colon + section + brace >= 2) {
        if(brace) cand.insert(cand.end(), {"nginx", "hcl", "kdl"});
        if(colon > eq) cand.push_back("yaml");
        for(std::string_view c : {"toml", "ini", "git_config", "properties"})
            cand.push_back(c);
        if(colon <= eq) cand.push_back("yaml");
    }
    static TSParser* parser = ts_parser_new();
    const bool cut = head.size() >= ft::kHeadBytes;
    for(const std::string_view c : cand) {
        if(!parser_installed(c)) continue;
        const TSLanguage* lang = parser_load(c);
        if(!lang || !ts_parser_set_language(parser, lang)) continue;
        TSTree* t = ts_parser_parse_string(
            parser, nullptr, head.data(), static_cast<uint32_t>(head.size()));
        if(!t) continue;
        const uint32_t err = first_error(ts_tree_root_node(t));
        ts_tree_delete(t);
        if(err == UINT32_MAX || (cut && err + 1024 >= head.size()))
            return std::string(c);
    }
    return {};
}

// The language the file is, alias-resolved but not fallback-resolved. `why`
// names the rule that decided it (for :ft).
std::string wanted(std::string_view path,
                   std::string_view head,
                   std::string* why = nullptr) {
    if(!g_t_ok) load();
    const auto done = [&](std::string l, std::string w) {
        if(why) *why = std::move(w);
        return alias_of(std::move(l));
    };
    if(std::string m = by_modeline(head); !m.empty())
        return done(std::move(m), "modeline");
    PathHit r = by_path_follow(path);
    if(const std::string s = by_shebang(head); !s.empty()) {
        // a shebang is stronger than a directory, a guess for a generic
        // extension, or a sibling shell's extension
        if(r.lang.empty() || r.weak() || (shellish(r.lang) && shellish(s)))
            return done(s, "shebang");
    } else if(r.lang.empty() || r.weak()) {
        const std::string ext =
            lower(std::filesystem::path(path).extension().string());
        const std::string n = by_sniff(head, ext);
        // the directory only gives way to a language of the same family
        if(!n.empty() &&
           (r.lang.empty() || r.loose || (shellish(r.lang) && shellish(n))))
            return done(n, "file content");
    }
    // .conf, .local, no extension: unless the name or an explicit directory
    // settled it, what the file looks like beats any grammar's claim
    if(r.lang.empty() || r.loose) {
        if(std::string s = by_shape(path, head);
           !s.empty() && r.why != "file name is a grammar name")
            return done(std::move(s), "config shape");
    }
    // an extension several languages share: let the content pick
    if(r.lang.empty() || r.why == "extension" ||
       r.why == "linguist extension" || r.why == "grammar file-types") {
        std::string w;
        if(std::string h = by_heuristic(path, head, &w); !h.empty())
            return done(std::move(h), std::move(w));
    }
    if(r.lang.empty()) {
        if(std::string pr = by_probe(path, head); !pr.empty())
            return done(std::move(pr), "parse probe");
        return {};
    }
    return done(std::move(r.lang), std::move(r.why));
}

}  // namespace

namespace ft {

std::string_view subtype(std::string_view path) {
    const std::string ext =
        lower(std::filesystem::path(std::string(path)).extension().string());
    for(const auto& [e, name] : kSubExts)
        if(ext == e) return name;
    return {};
}

std::string canonical(std::string s) {
    s = alias_of(std::move(s));
    for(const auto& [a, b] : kSubNames)
        if(s == a) return std::string(b);
    return s;
}

std::string normalize(std::string s) {
    s = alias_of(std::move(s));
    if(parser_usable(s)) return s;
    std::string_view alt = fallback_for(s);
    for(int i = 0; i < 4 && !alt.empty(); ++i, alt = fallback_for(alt))
        if(parser_usable(alt)) return std::string(alt);
    return s;
}

std::string_view detect(std::string_view path, std::string_view head) {
    const std::string w = wanted(path, head);
    return w.empty() ? std::string_view{} : intern(normalize(w));
}

std::string explain(std::string_view path, std::string_view head) {
    std::string why;
    const std::string w = wanted(path, head, &why);
    if(w.empty()) return "none (no rule matched)";
    const Resolved r = resolve(path, head);
    std::string o = w + " via " + why + "; parser: ";
    if(r.use.empty()) o += parser_known(w) ? "not installed" : "none exists";
    else if(r.use == r.want) o += std::string(r.use);
    else o += std::string(r.use) + " (fallback, " + w + " not installed)";
    return o;
}

Resolved resolve(std::string_view path, std::string_view head) {
    const std::string w = wanted(path, head);
    if(w.empty()) return {};
    const std::string_view want = intern(w);
    if(parser_usable(want)) return {want, want};
    std::string_view alt = fallback_for(want);
    for(int i = 0; i < 4 && !alt.empty(); ++i, alt = fallback_for(alt))
        if(parser_usable(alt)) return {want, alt};
    return {want, {}};
}

void invalidate() { g_t_ok = false; }

// ---- linguist sync ----------------------------------------------------------
namespace {

struct Ling {
    std::string name, group;
    std::vector<std::string> aliases, exts, files, interps;
};

std::string trim(std::string_view s) { return std::string(strutil::trim(s)); }

std::string unquote(std::string s) {
    s = trim(s);
    if(s.size() >= 2 && (s.front() == '"' || s.front() == '\'') &&
       s.back() == s.front())
        s = s.substr(1, s.size() - 2);
    return s;
}

// Only the handful of keys we need; the file is regular enough for this.
std::vector<Ling> parse_linguist(const std::string& txt) {
    enum class K { none, aliases, exts, files, interps } k = K::none;
    std::vector<Ling> out;
    std::istringstream in(txt);
    for(std::string line; std::getline(in, line);) {
        if(!line.empty() && line.back() == '\r') line.pop_back();
        if(line.empty() || line[0] == '#') continue;
        if(line[0] != ' ') {
            if(line.back() == ':' && line[0] != '-') {
                out.emplace_back();
                out.back().name = unquote(line.substr(0, line.size() - 1));
                k = K::none;
            }
            continue;
        }
        if(out.empty()) continue;
        if(line.starts_with("  - ")) {
            const std::string v = unquote(line.substr(4));
            Ling& L = out.back();
            switch(k) {
                case K::aliases: L.aliases.push_back(v); break;
                case K::exts: L.exts.push_back(v); break;
                case K::files: L.files.push_back(v); break;
                case K::interps: L.interps.push_back(v); break;
                case K::none: break;
            }
            continue;
        }
        const size_t colon = line.find(':');
        if(colon == std::string::npos || line.compare(0, 2, "  ") != 0)
            continue;
        const std::string key = trim(line.substr(0, colon));
        const std::string rest = trim(line.substr(colon + 1));
        k = K::none;
        if(rest.empty()) {
            if(key == "aliases") k = K::aliases;
            else if(key == "extensions") k = K::exts;
            else if(key == "filenames") k = K::files;
            else if(key == "interpreters") k = K::interps;
        } else if(key == "group") {
            out.back().group = unquote(rest);
        }
    }
    return out;
}

std::string slug(std::string s) {
    s = lower(s);
    if(s == "c++") return "cpp";
    if(s == "c#") return "c_sharp";
    for(char& c : s)
        if(c == ' ' || c == '-' || c == '.') c = '_';
    return s;
}

// Linguist language -> our grammar name ("" when we have none).
std::string map_lang(const Ling& L) {
    std::vector<std::string> cand{slug(L.name)};
    for(const std::string& a : L.aliases) cand.push_back(slug(a));
    if(!L.group.empty()) cand.push_back(slug(L.group));
    for(const std::string& c : cand) {
        const std::string a = alias_of(c);
        if(parser_known(a) || parser_builtin(a)) return a;
    }
    return {};
}

// A YAML subset: block maps and sequences (a sequence may sit at its key's
// indent), flow sequences, plain / '...' / "..." scalars. That is all
// heuristics.yml uses; no anchors, no multi-line scalars.
struct Y {
    enum class K { scalar, seq, map } k = K::scalar;
    std::string s;
    std::vector<Y> seq;
    std::vector<std::string> keys;
    std::vector<Y> vals;
    const Y* get(std::string_view key) const {
        for(size_t i = 0; i < keys.size(); ++i)
            if(keys[i] == key) return &vals[i];
        return nullptr;
    }
};
struct YLine {
    int indent;
    std::string text;
};

// A # starts a comment only outside quotes and after whitespace; a quote only
// opens a scalar at the start of a value (a regex may contain either).
std::string strip_comment(std::string_view l) {
    char q = 0;
    for(size_t i = 0; i < l.size(); ++i) {
        const char c = l[i];
        if(q == '\'') {
            if(c == '\'') q = 0;
        } else if(q == '"') {
            if(c == '\\') ++i;
            else if(c == '"') q = 0;
        } else if((c == '\'' || c == '"') &&
                  (i == 0 ||
                   std::isspace(static_cast<unsigned char>(l[i - 1])) ||
                   l[i - 1] == '[' || l[i - 1] == ',')) {
            q = c;
        } else if(c == '#' &&
                  (i == 0 ||
                   std::isspace(static_cast<unsigned char>(l[i - 1])))) {
            return trim(l.substr(0, i));
        }
    }
    return trim(l);
}

std::vector<YLine> ylines(const std::string& txt) {
    std::vector<YLine> out;
    std::istringstream in(txt);
    for(std::string line; std::getline(in, line);) {
        if(!line.empty() && line.back() == '\r') line.pop_back();
        size_t ind = 0;
        while(ind < line.size() && line[ind] == ' ') ++ind;
        const std::string t = strip_comment(line.substr(ind));
        if(t.empty() || t == "---" || t == "...") continue;
        out.push_back({static_cast<int>(ind), t});
    }
    return out;
}

std::string scalar_of(std::string_view v) {
    std::string t = trim(v);
    if(t.size() >= 2 && t.front() == '\'' && t.back() == '\'') {
        std::string o;
        for(size_t i = 1; i + 1 < t.size(); ++i) {
            o += t[i];
            if(t[i] == '\'' && i + 2 < t.size() && t[i + 1] == '\'') ++i;
        }
        return o;
    }
    if(t.size() >= 2 && t.front() == '"' && t.back() == '"') {
        std::string o;
        for(size_t i = 1; i + 1 < t.size(); ++i) {
            if(t[i] != '\\' || i + 2 >= t.size()) {
                o += t[i];
                continue;
            }
            switch(const char n = t[++i]) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case '0': o += '\0'; break;
                default: o += n; break;  // \\ \" \/ and unknown escapes
            }
        }
        return o;
    }
    return t;
}

Y flow_or_scalar(const std::string& v) {
    Y y;
    if(v.size() >= 2 && v.front() == '[' && v.back() == ']') {
        y.k = Y::K::seq;
        std::string cur;
        char q = 0;
        const auto flush = [&] {
            if(!trim(cur).empty()) {
                Y e;
                e.s = scalar_of(cur);
                y.seq.push_back(std::move(e));
            }
            cur.clear();
        };
        for(size_t i = 1; i + 1 < v.size(); ++i) {
            const char c = v[i];
            if(q) {
                cur += c;
                if(c == q) q = 0;
            } else if(c == '\'' || c == '"') {
                q = c;
                cur += c;
            } else if(c == ',') {
                flush();
            } else {
                cur += c;
            }
        }
        flush();
        return y;
    }
    y.s = scalar_of(v);
    return y;
}

bool is_item(const std::string& t) { return t == "-" || t.starts_with("- "); }

// "key:" / "key: value" (a plain scalar like "(?i:^foo)" is not a key)
bool split_key(const std::string& t, std::string& key, std::string& rest) {
    size_t i = 0;
    while(i < t.size() && (std::isalnum(static_cast<unsigned char>(t[i])) ||
                           t[i] == '_' || t[i] == '-'))
        ++i;
    if(i == 0 || i >= t.size() || t[i] != ':' ||
       (i + 1 < t.size() && t[i + 1] != ' '))
        return false;
    key = t.substr(0, i);
    rest = trim(std::string_view(t).substr(i + 1));
    return true;
}

Y parse_block(std::vector<YLine>& L, size_t& i, int indent) {
    Y y;
    if(i < L.size() && is_item(L[i].text)) {
        y.k = Y::K::seq;
        while(i < L.size() && L[i].indent == indent && is_item(L[i].text)) {
            const std::string rest =
                L[i].text.size() > 1
                    ? trim(std::string_view(L[i].text).substr(1))
                    : std::string();
            std::string k, v;
            if(rest.empty()) {
                ++i;
                if(i < L.size() && L[i].indent > indent)
                    y.seq.push_back(parse_block(L, i, L[i].indent));
                else y.seq.emplace_back();
            } else if(split_key(rest, k, v)) {
                // "- key: v": a map whose first entry sits right after the dash
                const int col =
                    indent + static_cast<int>(L[i].text.size() - rest.size());
                L[i] = {col, rest};
                y.seq.push_back(parse_block(L, i, col));
            } else {
                y.seq.push_back(flow_or_scalar(rest));
                ++i;
            }
        }
        return y;
    }
    y.k = Y::K::map;
    while(i < L.size() && L[i].indent == indent && !is_item(L[i].text)) {
        std::string k, v;
        if(!split_key(L[i].text, k, v)) {
            ++i;
            continue;
        }
        ++i;
        y.keys.push_back(k);
        if(!v.empty()) {
            y.vals.push_back(flow_or_scalar(v));
        } else if(i < L.size() &&
                  (L[i].indent > indent ||
                   (L[i].indent == indent && is_item(L[i].text)))) {
            y.vals.push_back(parse_block(L, i, L[i].indent));
        } else {
            y.vals.emplace_back();
        }
    }
    return y;
}

std::vector<std::string> alts_of(const Y& v) {
    std::vector<std::string> a;
    if(v.k == Y::K::scalar) {
        if(!v.s.empty()) a.push_back(v.s);
    } else if(v.k == Y::K::seq) {
        for(const Y& e : v.seq)
            if(e.k == Y::K::scalar && !e.s.empty()) a.push_back(e.s);
    }
    return a;
}

// Rule body (pattern / negative_pattern / named_pattern / and) -> clauses.
// False when it names a pattern we don't have: the rule can't be trusted.
bool clauses_of(const Y& r, const Y* named, std::vector<std::string>& out) {
    const auto add = [&](bool must, std::vector<std::string> alts) {
        std::string c(1, must ? '+' : '-');
        bool first = true;
        for(const std::string& a : alts) {
            if(a.find_first_of("\t\n\x1f") != std::string::npos) continue;
            if(!first) c += '\x1f';
            c += a;
            first = false;
        }
        if(!first) out.push_back(std::move(c));
    };
    if(const Y* p = r.get("pattern")) add(true, alts_of(*p));
    if(const Y* p = r.get("negative_pattern")) add(false, alts_of(*p));
    if(const Y* p = r.get("named_pattern")) {
        const Y* np =
            named && p->k == Y::K::scalar ? named->get(p->s) : nullptr;
        if(!np) return false;
        add(true, alts_of(*np));
    }
    if(const Y* a = r.get("and"))
        for(const Y& sub : a->seq)
            if(!clauses_of(sub, named, out)) return false;
    return true;
}

// heuristics.yml -> "x<TAB>ext<TAB>group" and
// "r<TAB>group<TAB>lang<TAB>clause..." rows. Every rule keeps its place, so a
// rule naming a language we have no grammar for ("-") still shadows the ones
// after it, as in linguist.
std::string heuristic_rows(const std::string& txt,
                           const std::map<std::string, std::string>& by_name) {
    std::vector<YLine> L = ylines(txt);
    if(L.empty()) return {};
    size_t at = 0;
    const Y doc = parse_block(L, at, L[0].indent);
    const Y* dis = doc.get("disambiguations");
    const Y* named = doc.get("named_patterns");
    if(!dis || dis->k != Y::K::seq) return {};
    std::string out;
    size_t gid = 0;
    for(const Y& g : dis->seq) {
        const Y* ex = g.get("extensions");
        const Y* rules = g.get("rules");
        if(!ex || !rules || ex->k != Y::K::seq || rules->k != Y::K::seq)
            continue;
        std::string rows;
        bool ok = true;
        for(const Y& r : rules->seq) {
            std::string lang = "-";
            if(const Y* lg = r.get("language"); lg && lg->k == Y::K::scalar)
                if(const auto it = by_name.find(lower(lg->s));
                   it != by_name.end())
                    lang = it->second;
            std::vector<std::string> cl;
            if(!clauses_of(r, named, cl)) {
                ok = false;
                break;
            }
            rows += "r\t" + std::to_string(gid) + '\t' + lang;
            for(const std::string& c : cl) rows += '\t' + c;
            rows += '\n';
        }
        if(!ok || rows.empty()) continue;
        for(const Y& e : ex->seq)
            if(e.k == Y::K::scalar && !e.s.empty())
                out += "x\t" + lower(e.s) + '\t' + std::to_string(gid) + '\n';
        out += rows;
        ++gid;
    }
    return out;
}

}  // namespace

bool rebuild(std::string& err) {
    const std::string dir = parser_data_dir();
    std::ifstream src(dir + "/languages.yml", std::ios::binary);
    const std::string txt{std::istreambuf_iterator<char>(src),
                          std::istreambuf_iterator<char>()};
    const std::vector<Ling> langs = parse_linguist(txt);
    if(langs.size() < 100) {
        err = "languages.yml missing or unreadable";
        return false;
    }
    // key -> set of languages; keys claimed by more than one are ambiguous
    // (.h, .m, .pl, ...) and dropped rather than guessed.
    std::map<std::string, std::set<std::string>> e, n, i;
    std::map<std::string, std::string>
        by_name;  // linguist name/alias -> grammar
    for(const Ling& L : langs) {
        const std::string lang = map_lang(L);
        if(lang.empty()) continue;
        by_name[lower(L.name)] = lang;
        for(const std::string& a : L.aliases) by_name.emplace(lower(a), lang);
        for(const std::string& x : L.exts) e[lower(x)].insert(lang);
        for(const std::string& x : L.files) n[lower(x)].insert(lang);
        for(const std::string& x : L.interps) i[lower(x)].insert(lang);
    }
    std::string tsv;
    size_t rows = 0;
    const auto emit = [&](char kind, const auto& m) {
        for(const auto& [k, v] : m)
            if(v.size() == 1 && k.find_first_of("\t\n") == std::string::npos) {
                tsv += kind;
                tsv += '\t' + k + '\t' + *v.begin() + '\n';
                ++rows;
            }
    };
    emit('e', e);
    emit('n', n);
    emit('i', i);
    if(rows < 100) {
        err = "linguist gave only " + std::to_string(rows) + " rows";
        return false;
    }
    {
        // optional: without heuristics.yml the other rows still work
        std::ifstream hs(dir + "/heuristics.yml", std::ios::binary);
        const std::string htxt{std::istreambuf_iterator<char>(hs),
                               std::istreambuf_iterator<char>()};
        tsv += heuristic_rows(htxt, by_name);
    }
    const std::string path = tsv_path();
    {
        std::ofstream o(path + ".new", std::ios::binary | std::ios::trunc);
        o << tsv;
        o.close();
        if(o.fail()) {
            err = "can't write " + path;
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(path + ".new", path, ec);
    if(ec) {
        err = ec.message();
        return false;
    }
    invalidate();
    return true;
}

}  // namespace ft
