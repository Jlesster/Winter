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

#pragma once
#include <tree_sitter/api.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "buffer.hpp"
#include "fold.hpp"
#include "parser.hpp"
#include "piece.hpp"

class Syntax {
public:
    Syntax();
    ~Syntax();
    Syntax(const Syntax&) = delete;
    Syntax& operator=(const Syntax&) = delete;

    std::string_view lang() const { return _name; }

    // first_line (optional) enables shebang detection for extensionless files.
    static std::string_view detect(std::string_view path,
                                   std::string_view first_line = {});
    bool attach(std::string_view filename, std::string_view first_line = {});
    // Attach by language name ("cpp", "c++", "rs", ...) instead of a file name.
    bool attach_lang(std::string_view lang);
    // Highlights `code` as a standalone document and returns styled byte ranges
    // (sorted, non-overlapping). Leaves the object detached from any buffer.
    std::optional<std::vector<Span>> highlight_text(std::string_view code);
    void parse(const PieceTable& pt, bool trailing_nl);
    std::string summary() const;

    void on_edit(const TextEdit& e);
    void update(PieceTable& pt, bool trailing_nl);
    const std::vector<Span>& line_spans(size_t ls, size_t len);

    void rainbow_prepare(size_t lo, size_t hi);

    std::optional<int> indent_for(size_t line) const;

    enum class Lit { None, Comment, String };
    struct LitSpan {
        Lit kind = Lit::None;
        size_t start = 0, end = 0;
    };
    LitSpan literal_at(size_t byte) const;
    void restyle();

    // While a Defer is active, update() leaves the tree alone. Edits still
    // reach it through on_edit (ts_tree_edit), so positions stay right, but
    // its structure is stale until the next undeferred update() reparses once.
    struct Defer {
        Syntax& s;
        bool on;
        Defer(Syntax& s_, bool on_) : s(s_), on(on_) {
            if(on) ++s._defer;
        }
        ~Defer() {
            if(on) --s._defer;
        }
        Defer(const Defer&) = delete;
        Defer& operator=(const Defer&) = delete;
    };

    // Highlight queries compile on a worker thread (see compile()). Until the
    // one for this buffer's language lands, line_spans() returns no spans.
    // poll() adopts finished queries and rebuilds injection layers; call it
    // once per frame, before any line_spans() call. True if highlighting
    // changed. A sync Syntax blocks on the compile instead (hover snippets,
    // file previews), which is the old behaviour.
    bool poll();
    void set_sync(bool on) { _sync = on; }
    bool highlighted() const { return _adopted; }

    // Fold ranges from the syntax tree. `override_src` is a user folds.scm
    // (captures named @fold*); empty = the built-in body-block list for this
    // language. Heads follow the body-block rule: a captured node that starts
    // its own line (Allman `{`, a Python/Lua block) folds under the line
    // before it. False when there is no tree.
    bool fold_ranges(std::vector<fold::Raw>& out,
                     const std::string& override_src) const;

    // For winter.ts. tree_gen() changes whenever the tree is replaced, edited
    // in place or dropped: a TSNode taken under an older value must not be
    // used.
    const TSTree* tree() const { return _tree; }
    uint64_t tree_gen() const { return _gen; }
    // A builtin or installed grammar by name; null when there is none.
    static const TSLanguage* language_by_name(std::string_view name);

private:
    using Meta = std::vector<std::pair<std::string, std::string>>;
    struct SvHash {  // lets the #match? memo be probed with a string_view
        using is_transparent = void;
        size_t operator()(std::string_view s) const {
            return std::hash<std::string_view>{}(s);
        }
    };
    struct Pred {
        enum Op {
            Eq,
            Match,
            AnyOf,
            Contains,
            KindEq,
            HasParent,
            HasAncestor
        } op{};
        bool negate = false;
        uint32_t cap = 0;
        bool rhs_is_cap = 0;
        uint32_t rhs_cap = 0;
        std::string rhs;
        // #match? compiles on first use: most predicates in a highlights
        // query never see a capture in a given file.
        std::string pat;
        mutable std::optional<std::regex> re;
        mutable bool re_bad = false;
        std::vector<std::string> any;
        // #match? result per captured text. Identifiers repeat constantly and
        // std::regex is slow; the answer depends only on the text.
        mutable std::unordered_map<std::string, bool, SvHash, std::equal_to<>>
            memo;
    };

    struct CacheLine {
        size_t len;
        std::vector<Span> spans;
    };

    struct Delim {
        size_t byte;
        uint32_t depth;
    };

    // One per (grammar, query text), shared by every Syntax. Compiling a
    // query costs far more than parsing a file, so it runs on a worker.
    // Everything down to `err` is written by the worker and may be read only
    // once ready() is true. Never freed (the worker may outlive main).
    struct Compiled {
        const TSLanguage* lang = nullptr;
        TSQuery* q = nullptr;
        std::vector<std::vector<Pred>> preds;
        std::vector<int> prio;
        TSQuery* inj = nullptr;
        std::vector<std::vector<Pred>> inj_preds;
        std::vector<Meta> inj_meta;
        std::string err;

        std::atomic<bool> ready{false};
        std::promise<void> done_p;
        std::shared_future<void> done = done_p.get_future().share();

        // Indents compile on the first indent_for(), on the main thread.
        std::string isrc;
        mutable bool iq_tried = false;
        mutable TSQuery* iq = nullptr;
        mutable std::vector<std::vector<Pred>> ipreds;
        mutable std::vector<Meta> imeta;
    };

    struct LangHl {
        const Compiled* c = nullptr;  // highlight + injection queries
        std::vector<std::optional<Style>> cap_style;
        uint64_t rev = ~0ULL;
    };

    struct Layer {
        std::string lang;
        std::vector<TSRange> ranges;
        TSParser* parser = nullptr;
        TSTree* tree = nullptr;
        LangHl* hl = nullptr;
    };

    const Compiled* compile(const TSLanguage* lang, std::string_view name);
    static void build(Compiled& c,
                      const std::string& full,
                      const std::string& own,
                      const std::string& inj);
    static bool ready(const Compiled* c) {
        return c && c->ready.load(std::memory_order_acquire);
    }
    static void wait(const Compiled* c) {
        if(c && !ready(c)) c->done.wait();
    }
    static void ensure_indents(const Compiled& c);
    bool adopt();
    void recollect();

    void cache_erase_range(size_t lo, size_t hi);
    void cache_apply_edit(const TextEdit& e);

    bool use_lang(std::string_view lang);
    void drop_tree();
    void detach();
    static void build_preds(TSQuery* q,
                            std::vector<std::vector<Pred>>& out,
                            std::vector<Meta>* meta);
    static void add_pred(TSQuery* q,
                         std::vector<std::vector<Pred>>& out,
                         Meta* meta,
                         uint32_t pattern,
                         const std::vector<const TSQueryPredicateStep*>& s);
    bool eval(const std::vector<std::vector<Pred>>& preds,
              const TSQueryMatch& m) const;
    const std::vector<Span>& base_spans(size_t line_start, size_t line_len);
    void rb_walk(TSTreeCursor& c,
                 size_t d,
                 bool generic,
                 std::string_view self = {});
    void rb_emit(size_t s, size_t e, size_t depth);
    std::vector<Span> compute_spans(size_t ls, size_t len);

    LangHl* hl_for(std::string_view lang);
    void
    collect(TSNode root, LangHl& hl, size_t depth, std::vector<Layer>& out);
    void add_layer(const std::string& lang,
                   std::vector<TSRange> rs,
                   size_t depth,
                   std::vector<Layer>& out);
    void free_layers();

    static constexpr size_t kSpanCacheCap = 4096;

    const Compiled* _c = nullptr;
    bool _adopted = false;  // _c is ready and _cap_style matches it
    bool _sync = false;
    std::vector<const Compiled*> _waiting;  // injected languages still compiling

    bool _nl = true;
    bool _edited = false;
    int _defer = 0;
    size_t _rb_lo = 0, _rb_hi = 0;
    uint64_t _rb_gen = ~0ULL;  // tree_gen() that _rb was computed for
    std::string _err;
    std::string_view _name{};
    std::string _name_store;  // backs _name for attach_lang
    uint64_t _seen_rev = ~0ULL;
    TSQueryCursor* _qc = nullptr;
    TSParser* _parser = nullptr;
    TSTree* _tree = nullptr;
    uint64_t _gen = 0;  // see tree_gen()
    std::vector<Delim> _rb;
    std::vector<Span> _merged;
    std::vector<std::optional<Style>> _cap_style;
    std::vector<Layer> _layers;
    std::map<size_t, CacheLine> _span_cache;
    const PieceTable* _pt = nullptr;
};
std::optional<Style> syntax_theme(std::string_view capture);

// One-shot highlighting of a code snippet (hover fences). Syntax objects are
// kept per language, so the query compiles once. nullopt when the language is
// unknown, not installed, has no highlight query, or `code` is too large.
std::optional<std::vector<Span>> syntax_highlight(std::string_view lang,
                                                  std::string_view code);
