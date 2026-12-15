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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class Src : uint8_t { Orig, Add };
enum class Origin : uint8_t { User, Undo, Redo, Snippet, Lsp, External };
enum class Gravity : uint8_t { Left, Right };

struct Anchor {
    size_t id;
    size_t pos;
    Gravity g;
};

struct Piece {
    Src src{};
    size_t off{};
    size_t len{};
};

struct LineCol {
    size_t line{};
    size_t col{};
};

struct TextEdit {
    size_t start = 0, old_end = 0, new_end = 0;
    LineCol start_pt{}, old_end_pt{}, new_end_pt{};
    size_t start_u16 = 0, old_end_u16 = 0, new_end_u16 = 0;
    bool reset = false;
};
TextEdit merge_edits(const TextEdit& a, const TextEdit& b);

inline size_t shift_pos(size_t p, const TextEdit& e, bool is_end) {
    if(p <= e.start) return p;
    if(p >= e.old_end) return p - e.old_end + e.new_end;
    return is_end ? e.new_end : e.start;
}

class PieceTable {
    using EditSink = std::function<void(const TextEdit&, Origin)>;

public:
    static constexpr size_t npos = static_cast<size_t>(-1);
    class Group {
    public:
        explicit Group(PieceTable& t)
            : _t(t) {
            _t.begin_group();
        }
        ~Group() { _t.end_group(); }
        Group(const Group&) = delete;
        Group& operator=(const Group&) = delete;

    private:
        PieceTable& _t;
    };

    struct SavedEdit {
        size_t pos = 0;
        std::string removed, inserted;
    };
    struct SavedHistory {
        std::vector<std::vector<SavedEdit>> revs;
        size_t head = 0;
    };
    SavedHistory export_history() const;
    bool import_history(const SavedHistory& h);

    // The table owns the text it starts from. With trim_eol, one final '\n'
    // stays out of the table (the buffer's `eol` flag stands in for it) but
    // is kept in original(), which is the text exactly as it was given.
    explicit PieceTable(std::string original = {}, bool trim_eol = false);
    explicit PieceTable(std::string_view original)
        : PieceTable(std::string(original)) {}
    explicit PieceTable(const char* original)
        : PieceTable(std::string(original)) {}
    const std::string& original() const { return _orig; }

    PieceTable& insert(size_t p, std::string_view text);
    PieceTable& remove(size_t p, size_t n);

    size_t size() const { return len_of(_root); }
    char at(size_t pos) const;
    std::string_view chunk_at(size_t pos) const;
    std::string text() const;
    std::string text(size_t pos, size_t n) const;

    size_t line_count() const { return 1 + lf_of(_root); }
    size_t line_start(size_t line) const;
    size_t line_of(size_t pos) const;
    size_t line_end(size_t line) const;
    std::string line_text(size_t line) const;
    LineCol to_linecol(size_t pos) const;
    size_t from_linecol(size_t line, size_t col) const;

    void for_each_chunk(size_t pos, size_t n,
                        const std::function<void(std::string_view)>& fn) const;

    // An anchor id is a handle: the low 32 bits name a slot, the high 32 a
    // generation that changes each time the slot is reused, so a stale id
    // never reaches somebody else's anchor. Ids are never 0.
    size_t anchor_add(size_t pos, Gravity g) {
        uint32_t slot;
        if(!_a_free.empty()) {
            slot = _a_free.back();
            _a_free.pop_back();
        } else {
            slot = static_cast<uint32_t>(_a_gen.size());
            _a_gen.push_back(1);
            _a_idx.push_back(kNoAnchor);
        }
        const size_t id = (static_cast<size_t>(_a_gen[slot]) << 32) | slot;
        _a_idx[slot] = static_cast<uint32_t>(_anchors.size());
        _anchors.push_back({id, std::min(pos, size()), g});
        return id;
    }
    std::optional<size_t> anchor_pos(size_t id) const {
        if(const Anchor* a = anchor_find(id)) return a->pos;
        return std::nullopt;
    }
    // O(1): the last anchor moves into the hole, so _anchors stays dense.
    void anchor_remove(size_t id) {
        const Anchor* a = anchor_find(id);
        if(!a) return;
        const uint32_t slot = static_cast<uint32_t>(id);
        const uint32_t i = _a_idx[slot];
        if(i + 1 != _anchors.size()) {
            _anchors[i] = _anchors.back();
            _a_idx[static_cast<uint32_t>(_anchors[i].id)] = i;
        }
        _anchors.pop_back();
        _a_idx[slot] = kNoAnchor;
        if(++_a_gen[slot] == 0) _a_gen[slot] = 1;  // 0 would make id 0
        _a_free.push_back(slot);
    }
    void anchor_set_gravity(size_t id, Gravity g) {
        if(Anchor* a = anchor_find(id)) a->g = g;
    }
    void anchor_move(size_t id, size_t pos) {
        if(Anchor* a = anchor_find(id)) a->pos = std::min(pos, size());
    }

    void begin_group();
    void end_group();
    std::optional<size_t> undo();
    std::optional<size_t> redo();
    bool can_undo() const { return _depth == 0 && _head > 0; }
    bool can_redo() const { return _depth == 0 && _head < _hist.size(); }

    void mark_saved() { _saved_head = _rev_open ? npos : _head; }
    bool modified() const {
        return (_depth > 0 && _rev_open) || _head != _saved_head;
    }
    void set_history_limit(size_t n);  // 0 = unlimited, not "none"

    // Read-only: insert/remove/undo/redo do nothing (the refuse sink tells
    // the user) until an Unlock is alive. The text can still change through
    // an Unlock, which is how a nofile buffer fed by a program stays
    // read-only for the user.
    bool locked = false;
    class Unlock {
    public:
        explicit Unlock(PieceTable& t)
            : _t(t),
              _was(t.locked) {
            _t.locked = false;
        }
        ~Unlock() { _t.locked = _was; }
        Unlock(const Unlock&) = delete;
        Unlock& operator=(const Unlock&) = delete;

    private:
        PieceTable& _t;
        bool _was;
    };
    void set_refuse_sink(std::function<void()> f) {
        _on_refused = std::move(f);
    }

    uint64_t revision() const { return _rev; }

    void set_edit_sink(EditSink f) { _on_edit = std::move(f); }
    void set_group_end_sink(std::function<void()> f) {
        _on_group_end = std::move(f);
    }
    Origin origin = Origin::User;

    std::vector<TextEdit> drain_deco_edits() {
        return std::exchange(_deco_q, {});
    }

    void lsp_track(bool on, bool utf16 = false);
    std::optional<TextEdit> take_lsp_edit();
    bool lsp_dirty() const { return _lsp_pending.has_value(); }

    size_t piece_count() const { return count_nodes(_root); }
    size_t arena_size() const { return _n.size(); }

private:
    using Id = uint32_t;
    static constexpr Id NIL = UINT32_MAX;

    struct Node {
        Piece p{};
        Id l = NIL, r = NIL;
        uint64_t prio = 0;
        size_t lf = 0;
        size_t sum_len = 0;
        size_t sum_lf = 0;
    };

    struct Edit {
        size_t pos{};
        std::vector<Piece> removed{};
        std::vector<Piece> inserted{};
        std::vector<std::pair<size_t, size_t>> orphans{};  // {anchor id, offset in removed}
    };

    struct Revision {
        std::vector<Edit> edits{};
    };

    // _anchors is dense and in no particular order; _a_idx maps a handle's
    // slot to its place in it. A lookup is two loads, however many anchors
    // there are (multicursor keeps two per cursor).
    static constexpr uint32_t kNoAnchor = UINT32_MAX;
    static_assert(sizeof(size_t) == 8, "anchor ids pack slot and generation");
    bool anchor_live(size_t id) const {
        const uint32_t slot = static_cast<uint32_t>(id);
        return slot < _a_gen.size() && _a_gen[slot] == (id >> 32) &&
               _a_idx[slot] != kNoAnchor;
    }
    Anchor* anchor_find(size_t id) {
        return anchor_live(id) ? &_anchors[_a_idx[static_cast<uint32_t>(id)]]
                               : nullptr;
    }
    const Anchor* anchor_find(size_t id) const {
        return anchor_live(id) ? &_anchors[_a_idx[static_cast<uint32_t>(id)]]
                               : nullptr;
    }

    size_t len_of(Id t) const { return t == NIL ? 0 : _n[t].sum_len; }
    size_t lf_of(Id t) const { return t == NIL ? 0 : _n[t].sum_lf; }

    size_t count_nodes(Id t) const {
        return t == NIL ? 0 : 1 + count_nodes(_n[t].l) + count_nodes(_n[t].r);
    }

    std::string_view bytes(const Piece& p) const;
    uint64_t next_rand();
    Id make(Piece p);
    void pull(Id t);
    Id merge(Id a, Id b);
    std::pair<Id, Id> split(Id t, size_t pos);

    void release(Id t);
    void gather(Id t, std::vector<Piece>& out) const;
    bool try_expanded(Id t, size_t add_off, size_t n);

    size_t raw_insert(size_t pos, std::string_view text);
    void raw_remove(size_t pos, size_t n, std::vector<Piece>* removed);
    void raw_insert_pieces(size_t pos, const std::vector<Piece>& ps);
    void replace_span(size_t pos, size_t del, const std::vector<Piece>& ins);
    void replace_span_tracked(TextEdit& te,
                              size_t pos,
                              size_t del,
                              const std::vector<Piece>& ins);

    Revision& open_rev();
    void record_insert(size_t pos, size_t add_off, size_t len);

    void collect(Id t, size_t lo, size_t hi, std::string& out) const;
    void chunks(Id t, size_t lo, size_t hi,
                const std::function<void(std::string_view)>& fn) const;
    void trim_history();
    size_t nth_lf(Id t, size_t k) const;
    void log_edit(const TextEdit& e, bool deco = true);
    void note_deco_replace(size_t pos, size_t del, size_t ins);

    void note_lsp(const TextEdit& e);
    size_t u16_range(size_t pos, size_t n) const;
    size_t u16_col(LineCol p) const {
        return u16_range(line_start(p.line), p.col);
    }

    const std::vector<size_t>& lf_index(Src s) const {
        return s == Src::Orig ? _orig_lf : _add_lf;
    }
    size_t count_lf(Src s, size_t off, size_t len) const;
    size_t add_text(std::string_view text);

    void anchors_insert(size_t p, size_t n);
    void anchors_remove(size_t p, size_t n);

    bool _rev_open = false;
    bool _lsp_on = false;
    bool _lsp_u16 = false;
    Id _root = NIL;
    size_t _head = 0;
    size_t _saved_head = 0;
    size_t _max_hist = 0;
    int _depth = 0;
    uint64_t _rng = 0x9E3779B97F4A7C15ULL;
    uint64_t _rev = 0;
    uint64_t _grp_rev = 0;
    // Not a string_view into _orig: moving a short (SSO) string moves its
    // bytes, and a stored view would be left pointing at the old copy.
    std::string _orig{};
    size_t _orig_len = 0;  // bytes of _orig inside the table
    std::string _add{};
    std::vector<size_t> _orig_lf{};
    std::vector<size_t> _add_lf{};
    std::vector<Node> _n{};
    std::vector<Id> _free{};
    std::deque<Revision> _hist{};  // trimmed from the front: no shifting
    std::vector<TextEdit> _deco_q{};
    std::vector<Anchor> _anchors{};
    std::vector<uint32_t> _a_idx{};   // slot -> index into _anchors
    std::vector<uint32_t> _a_gen{};   // slot -> current generation
    std::vector<uint32_t> _a_free{};  // slots to reuse
    std::vector<std::pair<size_t, size_t>> _orphans{};  // filled by anchors_remove
    std::function<void()> _on_group_end;
    std::function<void()> _on_refused;
    EditSink _on_edit;
    TextEdit span_edit(size_t pos, size_t del,
                       const std::vector<Piece>& ins) const;
    static void push_capped(std::vector<TextEdit>& q, const TextEdit& e);
    std::optional<TextEdit> _lsp_pending{};
    static constexpr size_t kJournalCap = 1024;
};
