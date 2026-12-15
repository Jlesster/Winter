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

#include "complete_local.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string_view>
#include "editor.hpp"
#include "piece.hpp"

namespace {

// LSP CompletionItemKind
constexpr int kProperty = 10, kKeyword = 14, kSnippet = 15, kEnumMember = 20;

// ---- meson.options ----------------------------------------------------------

struct Kwarg {
    const char* name;
    const char* body;  // snippet
    const char* doc;
};

constexpr Kwarg kOptionKwargs[] = {
    {"type",
     "type: '${1:string}'",        "Type of the option: `string`, `boolean`, `combo`, `integer`, `array` or "
     "`feature`. Required."                                              },
    {"value",
     "value: $1",                  "Default value. A `feature` defaults to `auto`, a `combo` to its first "
     "choice."                                                                     },
    {"description",
     "description: '$1'",          "Short text shown by `meson configure` and in the setup summary."},
    {"choices",
     "choices: [$1]",              "Allowed values. Required for `combo`, optional for `array`."    },
    {"min",         "min: ${1:0}", "Smallest allowed value of an `integer` option."                 },
    {"max",         "max: $1",     "Largest allowed value of an `integer` option."                  },
    {"yield",
     "yield: ${1:true}",           "If true, take the value of the parent project's option of the same "
     "name."                                                                            },
    {"deprecated",
     "deprecated: ${1:true}", "Mark the option deprecated: a bool, the name of its replacement, a list "
     "of deprecated values, or a dict mapping old values to new ones."                                                                        },
};

struct Choice {
    const char* name;
    const char* doc;
};

constexpr Choice kOptionTypes[] = {
    {"string",  "Free text."                                            },
    {"boolean", "`true` or `false`."                                    },
    {"combo",   "One of `choices`."                                     },
    {"integer", "A whole number, optionally bounded by `min` and `max`."},
    {"array",   "A list of strings, optionally restricted to `choices`."},
    {"feature", "`enabled`, `disabled` or `auto`."                      },
};

constexpr Choice kFeatureValues[] = {
    {"auto",     "Use it if it is found."          },
    {"enabled",  "Required: fail if it is missing."},
    {"disabled", "Never use it."                   },
};

constexpr char kOptionSkeleton[] =
    "option(\n  '${1:name}',\n  type: '${2:string}',\n  value: ${3:''},\n"
    "  description: '${4}',\n)";

// ---- a lexical scan of the text before the cursor
// -----------------------------
//
// Not a parser: enough to know which call the cursor is in, which keyword
// arguments it already has, and whether it sits in a string. It stays right
// while the line being typed is half finished, which a parser would not.

struct Frame {
    char open = 0;
    bool option = false;            // the arguments of an option(...) call
    int commas = 0;                 // arguments finished so far
    std::vector<std::string> keys;  // keyword names already written
    std::string key;                // keyword whose value comes next / is open
    bool value_started = false;
    std::string type;  // the literal given for `type:`
};

struct Scan {
    std::vector<Frame> stack;
    bool in_string = false;  // the text ends inside a string
};

bool ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

Scan scan(std::string_view s) {
    Scan r;
    std::string last;  // identifier just read; empty after any other token
    const auto top = [&]() -> Frame* {
        return r.stack.empty() ? nullptr : &r.stack.back();
    };
    const auto began = [&] {  // a value token starts
        if(Frame* f = top(); f && !f->key.empty()) f->value_started = true;
    };
    for(size_t i = 0; i < s.size();) {
        const char c = s[i];
        if(std::isspace(static_cast<unsigned char>(c))) {
            ++i;
        } else if(c == '#') {
            while(i < s.size() && s[i] != '\n') ++i;
        } else if(c == '\'') {
            began();
            const bool tri = s.compare(i, 3, "'''") == 0;
            size_t j = i + (tri ? 3 : 1);
            std::string body;
            bool closed = false;
            while(j < s.size()) {
                if(s[j] == '\\' && j + 1 < s.size()) {
                    body += s[j + 1];
                    j += 2;
                } else if(tri ? s.compare(j, 3, "'''") == 0 : s[j] == '\'') {
                    j += tri ? 3 : 1;
                    closed = true;
                    break;
                } else if(!tri && s[j] == '\n') {
                    break;  // an unterminated string ends with its line
                } else {
                    body += s[j++];
                }
            }
            if(!closed && j >= s.size()) r.in_string = true;
            if(Frame* f = top(); f && closed && f->key == "type")
                f->type = body;
            last.clear();
            i = j;
        } else if(ident_start(c)) {
            size_t j = i;
            while(j < s.size() && ident_char(s[j])) ++j;
            const std::string id(s.substr(i, j - i));
            size_t k = j;
            while(k < s.size() &&
                  std::isspace(static_cast<unsigned char>(s[k])))
                ++k;
            Frame* f = top();
            if(f && f->key.empty() && !f->value_started && k < s.size() &&
               s[k] == ':') {
                f->keys.push_back(id);
                f->key = id;
                last.clear();
                i = k + 1;
            } else {
                began();
                last = id;
                i = j;
            }
        } else if(c == '(' || c == '[' || c == '{') {
            began();
            Frame f;
            f.open = c;
            f.option = c == '(' && last == "option";
            r.stack.push_back(std::move(f));
            last.clear();
            ++i;
        } else if(c == ')' || c == ']' || c == '}') {
            if(!r.stack.empty()) r.stack.pop_back();
            last.clear();
            ++i;
        } else if(c == ',') {
            if(Frame* f = top()) {
                ++f->commas;
                f->key.clear();
                f->value_started = false;
            }
            last.clear();
            ++i;
        } else {
            began();
            last.clear();
            ++i;
        }
    }
    return r;
}

LocalItem choice_item(const Choice& c, bool quoted, int kind) {
    LocalItem it;
    it.label = c.name;
    it.filter = c.name;
    it.text = quoted ? std::string("'") + c.name + "'" : std::string(c.name);
    it.doc = c.doc;
    it.kind = kind;
    return it;
}

LocalItem word_item(const char* w) {
    LocalItem it;
    it.label = it.filter = it.text = w;
    it.kind = kKeyword;
    return it;
}

// What `key:` takes in an option() call. `in_string`: the cursor is inside the
// quotes already, so the values are inserted bare.
void option_values(const Frame& f,
                   bool in_string,
                   std::vector<LocalItem>& out) {
    if(f.key == "type") {
        for(const Choice& c : kOptionTypes)
            out.push_back(choice_item(c, !in_string, kEnumMember));
    } else if(f.key == "value" && f.type == "feature") {
        for(const Choice& c : kFeatureValues)
            out.push_back(choice_item(c, !in_string, kEnumMember));
    } else if(!in_string &&
              ((f.key == "value" && f.type == "boolean") || f.key == "yield")) {
        out.push_back(word_item("true"));
        out.push_back(word_item("false"));
    }
}

std::vector<LocalItem> meson_options_items(const PieceTable& pt, size_t ws) {
    const Scan sc = scan(pt.text(0, ws));
    std::vector<LocalItem> out;
    const Frame* f = sc.stack.empty() ? nullptr : &sc.stack.back();

    if(!f) {  // top level: a new statement at the start of a line
        if(sc.in_string) return out;
        const size_t ls = pt.line_start(pt.line_of(ws));
        if(pt.text(ls, ws - ls).find_first_not_of(" \t") != std::string::npos)
            return out;
        LocalItem it;
        it.label = it.filter = "option";
        it.detail = "option(name, type: ...)";
        it.doc = "Declare a build option.";
        it.text = kOptionSkeleton;
        it.kind = kSnippet;
        it.snippet = true;
        out.push_back(std::move(it));
        return out;
    }
    if(!f->option) return out;

    if(sc.in_string) {
        option_values(*f, true, out);
    } else if(f->key.empty()) {
        if(f->commas == 0) return out;  // the first argument is the name
        for(const Kwarg& k : kOptionKwargs) {
            if(std::ranges::find(f->keys, k.name) != f->keys.end()) continue;
            LocalItem it;
            it.label = it.filter = k.name;
            it.detail = "option() argument";
            it.doc = k.doc;
            it.text = k.body;
            it.kind = kProperty;
            it.snippet = true;
            out.push_back(std::move(it));
        }
    } else if(!f->value_started) {
        option_values(*f, false, out);
    }
    return out;
}

}  // namespace

bool completion_local_applies(const Buffer& b) {
    if(b.nofile || b.filename.empty()) return false;
    const std::string n = std::filesystem::path(b.filename).filename().string();
    return n == "meson.options" || n == "meson_options.txt";
}

std::vector<LocalItem>
completion_local_items(const Buffer& b, size_t word_start, size_t cursor) {
    (void)cursor;
    if(!completion_local_applies(b)) return {};
    return meson_options_items(b.pt, word_start);
}

