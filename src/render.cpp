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

#include "render.hpp"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "buffer.hpp"
#include "buflist.hpp"
#include "colorhl.hpp"
#include "columns.hpp"
#include "command.hpp"
#include "complete.hpp"
#include "diag.hpp"
#include "dock.hpp"
#include "editor.hpp"
#include "events.hpp"
#include "fold_buf.hpp"
#include "gutter.hpp"
#include "lsp_sync.hpp"
#include "marks.hpp"
#include "multicursor.hpp"
#include "normal.hpp"
#include "options.hpp"
#include "overlay.hpp"
#include "prompt.hpp"
#include "search.hpp"
#include "snippet.hpp"
#include "src/core.hpp"
#include "src/fold.hpp"
#include "src/grapheme.hpp"
#include "src/markdown.hpp"
#include "src/piece.hpp"
#include "src/registry.hpp"
#include "src/window.hpp"
#include "statusline.hpp"
#include "terminal.hpp"
#include "theme.hpp"
#include "tree.hpp"
#include "utf8.hpp"
#include "virt.hpp"
#include "window_ed.hpp"

namespace {

Screen scr;
int g_px = 0;
bool g_win_active = true;  // drawing the focused window (cursorline, selection)

const fold::State& fs() { return E.buf().folds; }

// The rest of the cluster s[at, end) after its first code point, interned.
uint32_t cluster_tail(std::string_view s, size_t at, size_t end) {
    const size_t first = utf8_decode(s, at).len;
    if(at + first >= end) return 0;
    std::u32string t;
    for(size_t k = at + first; k < end;) {
        const Decoded d = utf8_decode(s, k);
        t += d.cp;
        k += d.len;
    }
    return gr_tail_intern(t);
}

// A zero-width cluster (ZWSP, a stray format char) rides on the cell before it.
void attach_to(Cell& c, std::string_view s, size_t at, size_t end) {
    std::u32string t(gr_tail_get(c.tail));
    for(size_t k = at; k < end;) {
        const Decoded d = utf8_decode(s, k);
        t += d.cp;
        k += d.len;
    }
    c.tail = gr_tail_intern(t);
}

int put_text(int x, int y, std::string_view s, int limit, Style st) {
    x += g_px;
    limit += g_px;
    for(size_t i = 0; i < s.size();) {
        const size_t at = i;
        i = gr_next(s, at);
        const Decoded d = utf8_decode(s, at);
        const int w = cluster_width(s, at, i, 0);
        if(w == 0) {
            if(x > 0) attach_to(scr.at(x - 1, y), s, at, i);
            continue;
        }
        if(x + w > limit) break;
        scr.at(x, y) =
            Cell{d.cp, static_cast<uint8_t>(w), st, 0, cluster_tail(s, at, i)};
        if(w == 2) scr.at(x + 1, y) = Cell{U'\0', 0, st};
        x += w;
    }
    return x - g_px;
}

std::string fold_text(int head, int last, std::string_view glyph) {
    const int n = last - head;
    if(fold_config().text_closer && n > 1) {
        const std::string s = E.buf().pt.line_text(static_cast<size_t>(last));
        if(closers_only(s))
            return std::format("{} {} lines {}", glyph, n - 1, glyph);
    }
    return std::format("{} {} line{}", glyph, n, n == 1 ? "" : "s");
}

// The hidden closing line shown at the end of a fold summary (`}`), or empty
// when foldcloser is off or the line is not made only of closers.
std::string fold_closer(int head, int last) {
    if(!fold_config().text_closer || last - head <= 1) return {};
    const std::string s = E.buf().pt.line_text(static_cast<size_t>(last));
    if(!closers_only(s)) return {};
    return s.substr(s.find_first_not_of(" \t"));
}

Style style_at(const std::vector<Span>& spans, size_t pos) {
    const auto it = std::ranges::upper_bound(spans, pos, {}, &Span::start);
    if(it == spans.begin()) return {};
    const Span& s = *std::prev(it);
    return pos < s.end ? s.st : Style{};
}

void put_eols(int y,
              std::string_view line,
              int g,
              std::vector<EolItem>& items,
              int col_off) {
    std::ranges::stable_sort(items, std::greater<>{}, &EolItem::prio);
    const int end_x =
        g + cx_to_rx(line, static_cast<int>(line.size())) - col_off;
    int x = std::max(g + 1, end_x + 2);
    for(const EolItem& it : items) {
        if(x >= E.term_cols - 4) break;
        x = put_text(x, y, it.vt->text, E.term_cols, it.vt->style) + it.gap;
    }
}

// Display-only indent leads: one chevron at the start of every indent level.
// Purely a screen-cell paint; the buffer is never touched.
void put_indent_leads(int y, std::string_view line, int x0, int s0, int cols) {
    if(!opts.indent_leads || E.buf().popup) return;  // not in hover panes
    int ind = 0;
    bool blank = true;
    for(const char ch : line) {
        if(ch == ' ') ++ind;
        else if(ch == '\t') ind += opt_ts() - ind % opt_ts();
        else {
            blank = false;
            break;
        }
    }
    if(blank) return;  // whitespace-only lines get no leads
    const int sw = std::max(1, opt_sw());
    const Style st = theme_ui("ui.indent_lead", Style{.attrs = ATTR_DIM});
    for(int col = 0; col < ind; col += sw) {
        if(col < s0 || col >= s0 + cols) continue;
        const int x = g_px + x0 + col - s0;
        if(x < 0 || x >= scr.width()) continue;
        Cell& c = scr.at(x, y);
        if(c.chr != U' ' && c.chr != U'\0') continue;
        c.chr = U'\uf105';
        c.width = 1;
        style_patch(c.style, st);
    }
}

void put_line(int y,
              std::string_view line,
              int col_off,
              int cols,
              int x0,
              const std::vector<Span>& spans = {},
              size_t sel_lo = 0,
              size_t sel_hi = 0,
              const std::vector<LineSpan>& runs = {}) {
    x0 += g_px;
    const Style ctl = theme_ui("ui.ctrl", Style{.attrs = ATTR_REVERSE});
    const Style vis = theme_ui("ui.visual", Style{.attrs = ATTR_REVERSE});
    const int end = col_off + cols;
    int rx = 0;
    int last = -1;
    size_t si = 0, ri = 0;
    for(size_t i = 0; i < line.size() && rx < end;) {
        const size_t at = i;
        const Decoded d = utf8_decode(line, i);
        i = gr_next(line, at);  // one grapheme cluster per iteration
        while(si < spans.size() && spans[si].end <= at) ++si;
        Style st = (si < spans.size() && spans[si].start <= at) ? spans[si].st
                                                                : Style{};
        while(ri < runs.size() && runs[ri].hi <= at) ++ri;
        if(ri < runs.size() && runs[ri].lo <= at) style_patch(st, runs[ri].st);
        if(at >= sel_lo && at < sel_hi) style_patch(st, vis);
        const char32_t cp = d.cp;
        const int w = cluster_width(line, at, i, rx);
        if(w == 0) {
            if(last >= 0) attach_to(scr.at(last, y), line, at, i);
            continue;
        }
        const int next = rx + w;
        if(next > col_off) {
            const int x = x0 + rx - col_off;
            if(cp == '\t' || rx < col_off || next > end) {
                for(int k = std::max(rx, col_off); k < std::min(next, end); k++)
                    scr.at(x0 + k - col_off, y) = Cell{U' ', 1, st};
                last = -1;
            } else if(is_ctl(cp)) {
                const char shown =
                    (cp <= 26) ? static_cast<char>('@' + cp) : '?';
                scr.at(x, y) = Cell{static_cast<char32_t>(shown), 1, ctl};
                last = -1;
            } else {
                scr.at(x, y) = Cell{cp,
                                    static_cast<uint8_t>(w),
                                    st,
                                    0,
                                    cluster_tail(line, at, i)};
                if(w == 2) scr.at(x + 1, y) = Cell{u'\0', 0, st};
                last = x;
            }
        }
        rx = next;
    }
}

// output
int gutter() {
    if(E.buf().popup) return 0;  // hover panes are bare text
    return std::min(gutter_width(E.num_rows()), std::max(E.term_cols - 1, 0));
}
int text_cols() { return std::max(E.term_cols - gutter(), 1); }

namespace {

constexpr std::string_view kWrapPrefix = "↪ ";

// Columns reserved at the start of a wrapped continuation row. 0 unless the
// wrap indicator is active.
int wrap_prefix_cols() {
    return opts.wrap && opts.wrap_indicator ? text_width(kWrapPrefix) : 0;
}

// Screen column of the cursor. E.rx counts source columns; on a concealed
// markdown line the cursor sits where its character lands in the drawn text.
int g_crx = 0;

int cursor_rx() {
    const std::string raw = E.buf().pt.line_text(E.cy);
    SubstView v;
    if(!md_line_view(E.cy, raw, text_cols(), v)) return E.rx;
    return cx_to_rx(v.text, snap_cx(v.text, static_cast<int>(v.map(E.cx))));
}

struct RowPos {  // a screen-row position: file line + wrapped segment of it
    int line = 0, sub = 0;
    auto operator<=>(const RowPos&) const = default;
};

// Width of wrapped segment `idx`: the first row uses the full width,
// continuation rows lose P columns to the indicator prefix.
int seg_w(size_t idx, int W, int P) { return idx == 0 ? W : std::max(1, W - P); }

// rx where each wrapped segment of `line` starts. A wide char never straddles
// a break; a tab may (put_line clips it per segment). The cursor line gets an
// extra row when the cursor sits just past a full last segment (insert mode).
std::vector<int> wrap_compute(int line, int W) {
    const int P = wrap_prefix_cols();
    const auto seg_width = [W, P](size_t idx) { return seg_w(idx, W, P); };
    const std::string raw = E.buf().pt.line_text(line);
    SubstView view;  // a concealed markdown line wraps as it is drawn
    const std::string_view text = md_line_view(line, raw, W, view)
                                      ? std::string_view(view.text)
                                      : std::string_view(raw);
    std::vector<int> st{0};
    int rx = 0, s = 0;
    for(size_t i = 0; i < text.size();) {
        const Decoded d = utf8_decode(text, i);
        const size_t at = i;
        i = gr_next(text, at);
        const int w = cluster_width(text, at, i, rx);
        if(w == 0) continue;
        if(d.cp == U'\t') {
            while(rx + w > s + seg_width(st.size() - 1))
                st.push_back(s += seg_width(st.size() - 1));
        } else if(rx + w > s + seg_width(st.size() - 1)) {
            st.push_back(s = rx);
        }
        rx += w;
    }
    return st;
}

// Per-frame memo of wrap_compute(). Everything the result depends on is in the
// key (buffer + revision, width, prefix, mode, cursor line, visual range,
// theme) and editor_scroll() drops it at the start of each frame, so an option
// flip between frames (conceal, tabstop, ...) is picked up next frame.
struct WrapMemo {
    uint64_t buf = 0, rev = 0, theme = 0;
    int W = -1, P = -1, mode = -1, cy = -1;
    size_t vlo = 0, vhi = 0;
    std::unordered_map<int, std::vector<int>> rows;
} g_wm;

const std::vector<int>& wrap_base(int line, int W) {
    const Buffer& b = E.buf();
    WrapMemo k;
    k.buf = b.id;
    k.rev = b.pt.revision();
    k.theme = theme_rev();
    k.W = W;
    k.P = wrap_prefix_cols();
    k.mode = static_cast<int>(E.mode);
    k.cy = E.cy;
    if(E.mode == VISUAL) {
        const Range r = visual_range();
        k.vlo = r.start;
        k.vhi = r.end;
    }
    if(k.buf != g_wm.buf || k.rev != g_wm.rev || k.theme != g_wm.theme ||
       k.W != g_wm.W || k.P != g_wm.P || k.mode != g_wm.mode ||
       k.cy != g_wm.cy || k.vlo != g_wm.vlo || k.vhi != g_wm.vhi) {
        k.rows = {};
        g_wm = std::move(k);
    }
    auto [it, fresh] = g_wm.rows.try_emplace(line);
    if(fresh) it->second = wrap_compute(line, W);
    return it->second;
}

// The cursor line gets one extra row when the cursor sits just past a full
// last segment (insert mode). Depends on g_crx, so it stays out of the memo.
bool wrap_extra_row(int line, int W, const std::vector<int>& st) {
    return line == E.cy &&
           g_crx >= st.back() + seg_w(st.size() - 1, W, wrap_prefix_cols());
}

std::vector<int> wrap_starts(int line, int W) {
    std::vector<int> st = wrap_base(line, W);
    if(wrap_extra_row(line, W, st))
        st.push_back(st.back() + seg_w(st.size() - 1, W, wrap_prefix_cols()));
    return st;
}

int rows_of(int line, int W) {
    const std::vector<int>& st = wrap_base(line, W);
    return static_cast<int>(st.size()) + (wrap_extra_row(line, W, st) ? 1 : 0);
}

int seg_of(const std::vector<int>& st, int rx) {
    return static_cast<int>(std::ranges::upper_bound(st, rx) - st.begin()) - 1;
}

RowPos step_up(RowPos p, int n, int W) {  // n screen rows back, clamps at 0
    while(n > 0) {
        if(p.sub > 0) {
            const int k = std::min(n, p.sub);
            p.sub -= k;
            n -= k;
            continue;
        }
        const int pv = fs().prev_visible(p.line);
        if(pv < 0) return p;
        p.line = pv;
        p.sub = rows_of(p.line, W);
    }
    return p;
}

// rows from a to b (a <= b), stopping early once the count reaches `cap`
int rows_between(RowPos a, RowPos b, int W, int cap = INT_MAX) {
    if(a.line == b.line) return b.sub - a.sub;
    int n = rows_of(a.line, W) - a.sub;
    for(int l = fs().next_visible(a.line); l < b.line && n < cap;
        l = fs().next_visible(l))
        n += rows_of(l, W);
    return n + b.sub;
}

}  // namespace

static void scroll_wrapped(int so, int bot, int pad) {
    const int W = text_cols();
    E.col_offset = 0;
    const RowPos cur{E.cy, seg_of(wrap_starts(E.cy, W), g_crx)};
    RowPos top{fs().head_of(std::clamp(E.row_offset, 0, E.num_rows() - 1)),
               E.row_sub};
    top.sub = std::clamp(top.sub, 0, rows_of(top.line, W) - 1);

    const RowPos lim = step_up(cur, so, W);  // highest top that keeps `so` rows
    if(top > lim) top = lim;
    const int rmax = E.term_rows - 1 - bot;
    if(rows_between(top, cur, W, rmax + 1) > rmax) top = step_up(cur, rmax, W);
    const RowPos eof = step_up(RowPos{E.num_rows(), 0}, E.term_rows - pad, W);
    if(top > eof) top = eof;
    E.row_offset = top.line;
    E.row_sub = top.sub;
}

void editor_scroll() {
    g_wm.rows.clear();  // wrap memo is per frame (see WrapMemo)
    fold_snap_cursor();  // the cursor never rests inside a closed fold
    E.rx = cx_to_rx(E.buf().pt.line_text(E.cy), E.cx);
    g_crx = cursor_rx();
    // Rows, not lines: a closed fold is one row. Without folds the two agree.
    const fold::State& F = fs();
    const int total = F.visible_count(E.num_rows());
    const int so = std::min(opts.scrolloff, (E.term_rows - 1) / 2);
    const int bot = std::min(opts.scrolloff, E.term_rows - 1 - so);
    const int pad = opts.scrolleof && !E.buf().popup ? bot : 0;
    if(opts.wrap) {
        scroll_wrapped(so, bot, pad);
        return;
    }
    E.row_sub = 0;
    const int cur = F.visible_row(E.cy);
    int off = F.visible_row(E.row_offset);
    if(cur < off + so) off = cur - so;
    if(cur > off + E.term_rows - 1 - bot) off = cur - (E.term_rows - 1 - bot);
    off = std::clamp(off, 0, std::max(0, total + pad - E.term_rows));
    E.row_offset = F.line_at_row(off);
    if(g_crx < E.col_offset) {
        E.col_offset = g_crx;
    }
    if(g_crx >= E.col_offset + text_cols()) {
        E.col_offset = g_crx - text_cols() + 1;
    }
}

namespace {
struct ParenPair {
    size_t a = 0, b = 0;
    bool ok = false;
};

ParenPair find_paren_pair() {
    ParenPair out;
    if(!opts.matchparen) return out;
    Buffer& B = E.buf();
    PieceTable& pt = B.pt;
    constexpr std::string_view kPairs = "()[]{}";
    const auto is_br = [&](size_t p) {
        return p < pt.size() && kPairs.find(pt.at(p)) != std::string_view::npos;
    };
    const size_t cur = cursor_offset();
    size_t p = cur;
    if(!is_br(p)) {
        if(E.mode == INSERT && cur > 0 && is_br(cur - 1)) p = cur - 1;
        else return out;
    }
    const char c = pt.at(p);
    const size_t idx = kPairs.find(c);
    const bool opening = idx % 2 == 0;
    const char other = kPairs[opening ? idx + 1 : idx - 1];

    B.syntax.update(pt, B.eol);
    const auto kind = [&](size_t i) { return B.syntax.literal_at(i).kind; };
    const auto here = kind(p);
    constexpr size_t kWindow = 20000;
    const size_t lo = opening ? p : (p > kWindow ? p - kWindow : 0);
    const size_t hi = opening ? std::min(pt.size(), p + kWindow) : p + 1;
    const std::string win = pt.text(lo, hi - lo);
    int depth = 0;
    for(size_t k = 0; k < win.size(); ++k) {
        const size_t i = opening ? lo + k : hi - 1 - k;
        const char x = win[i - lo];
        if(x != c && x != other) continue;
        if(kind(i) != here) continue;
        if(x == c) ++depth;
        else if(--depth == 0) {
            out = {p, i, true};
            return out;
        }
    }
    return out;
}
}  // namespace

void editor_draw_rows() {
    g_px = 0;  // the window's viewport already carries its offset
    const int total = E.num_rows();
    const fold::State& F = fs();
    // Lines are looked up one by one: with closed folds the lines on screen
    // are not contiguous.
    const int first = std::min(F.head_of(E.row_offset), std::max(total - 1, 0));
    size_t base = 0, view_end = 0;
    if(first < total) {
        const int last_line = std::min(
            total - 1, F.line_at_row(F.visible_row(first) + E.term_rows - 1));
        base = E.buf().pt.line_start(static_cast<size_t>(first));
        view_end = E.buf().pt.line_end(static_cast<size_t>(last_line));
        // A closed fold draws its hidden closing line in the summary. Those
        // bytes can sit past the last visible line, so widen rainbow prep to
        // cover them or the closer loses its delimiter color.
        if(opts.rainbow && fold_config().text_closer) {
            const auto& spans = F.spans();
            const auto begin =
                std::ranges::lower_bound(spans, first, {}, &fold::Span::head);
            for(auto it = begin; it != spans.end() && it->head <= last_line;
                ++it) {
                if(F.hidden(it->head) || it->end < 0 || it->end >= total)
                    continue;
                view_end =
                    std::max(view_end,
                             E.buf().pt.line_end(static_cast<size_t>(it->end)));
            }
        }
    }
    E.buf().syntax.poll();  // adopt a query the worker finished
    E.buf().syntax.rainbow_prepare(base, view_end);
    const int g = gutter();
    const auto mark_rows = mark_lines(E.buf().id);
    std::string row_text;
    const bool vis = E.mode == VISUAL || (E.mode == COMMAND && E.cmd_sel);
    const Range sel = E.mode == VISUAL ? visual_range()
                      : vis            ? Range{E.cmd_sel_start, E.cmd_sel_end}
                                       : Range{};
    const bool dg = opts.diagnostics;
    const ParenPair pp = find_paren_pair();
    const bool cl_on = opts.cursorline && !vis && g_win_active;
    const Style cl_st = theme_ui("ui.cursorline", Style{.bg = 0x313244});
    const Style cc_st = theme_ui("ui.colorcolumn", Style{.bg = 0x45475a});
    const Style tr_st = theme_ui("ui.trailing", Style{.bg = 0xf38ba8});
    const Style mp_st =
        theme_ui("ui.matchparen", Style{.bg = 0x585b70, .attrs = ATTR_BOLD});
    std::vector<LineSpan> decos, runs, view_decos;
    std::vector<EolItem> eols;
    SubstView pv;
    std::vector<Span> pv_syn;
    E.buf().sync_anchors();
    md_buffer_refresh(E.buf());
    colorhl_refresh(E.buf(), base, view_end);
    const bool wrap = opts.wrap;
    int cur_line = first;  // the file line drawn on this screen row
    int seg = wrap ? E.row_sub : 0;
    std::vector<int> starts;
    for(int y = 0; y < E.term_rows; ++y) {
        const int file_row = cur_line;
        if(E.buf().pt.size() == 0 && y == 0) {
            const std::string welcome =
                std::format("Winter Editor -- version {}", WINTER_VERSION);
            const int pad =
                std::max(0, (E.term_cols - text_width(welcome)) / 2);
            put_text(
                pad, y, welcome, E.term_cols, theme_ui("ui.welcome", Style{}));
        } else if(file_row >= total) {
            put_text(0, y, "~", E.term_cols, theme_ui("ui.tilde", Style{}));
        } else {
            const size_t ls =
                E.buf().pt.line_start(static_cast<size_t>(file_row));
            row_text = E.buf().pt.line_text(static_cast<size_t>(file_row));
            const size_t len = row_text.size();
            const std::string_view real(row_text);
            const auto& real_spans = E.buf().syntax.line_spans(ls, len);
            const bool pvw = subst_preview_line(file_row, real, pv);
            const bool mdv =
                !pvw && md_line_view(file_row, real, text_cols(), pv);
            const bool xf = pvw || mdv;  // `line` is a transformed view
            const std::string_view line = xf ? std::string_view(pv.text) : real;
            const size_t dlen = line.size();  // length of what gets drawn
            if(xf) {
                pv_syn.clear();
                for(Span sp : real_spans) {
                    sp.start = pv.map(sp.start);
                    sp.end = pv.map(sp.end);
                    if(sp.end > sp.start) pv_syn.push_back(sp);
                }
            }
            const std::vector<Span>& spans = xf ? pv_syn : real_spans;
            if(wrap && starts.empty())
                starts = wrap_starts(file_row, text_cols());
            const int nseg = wrap ? static_cast<int>(starts.size()) : 1;
            const int s0 = wrap ? starts[seg] : E.col_offset;
            const int pre = seg > 0 ? wrap_prefix_cols() : 0;
            const int x0 = g + pre;
            const int cols = wrap && seg + 1 < nseg
                                 ? starts[seg + 1] - s0
                                 : std::max(1, text_cols() - pre);
            if(g > 0 && seg == 0) {
                const Style gst =
                    file_row == E.cy
                        ? theme_ui("ui.linenr.cursor",
                                   Style{.attrs = ATTR_BOLD})
                        : theme_ui("ui.linenr", Style{.attrs = ATTR_DIM});
                put_text(0, y, gutter_label(file_row, E.cy, g), g, gst);
                if(const auto mk =
                       mark_rows.find(static_cast<size_t>(file_row));
                   mk !=
                   mark_rows
                       .end())  // mark letter over the gutter's last column
                    put_text(g - 1,
                             y,
                             std::string(1, mk->second),
                             1,
                             theme_ui("ui.mark", Style{.attrs = ATTR_BOLD}));
            }
            size_t lo = 0, hi = 0;
            if(vis && sel.end > ls && sel.start <= ls + len) {
                lo = std::max(sel.start, ls) - ls;
                hi = std::min(sel.end, ls + len) - ls;
                if(xf) {
                    lo = pv.map(lo);
                    hi = pv.map(hi);
                }
                if(len == 0)
                    put_text(
                        x0,
                        y,
                        " ",
                        E.term_cols,
                        theme_ui("ui.visual", Style{.attrs = ATTR_REVERSE}));
            }
            decos.clear();
            if(dg && !xf) diag_spans(E.buf().diags, ls, len, decos);
            if(!xf) search_spans(file_row, line, decos);
            if(cl_on && file_row == E.cy) decos.push_back({0, dlen, 1, cl_st});
            if(opts.hl_trailing && !(E.mode == INSERT && file_row == E.cy)) {
                // npos + 1 wraps to 0, so an all-blank line is fully trailing
                const size_t keep = line.find_last_not_of(" \t") + 1;
                if(keep < dlen) decos.push_back({keep, dlen, 2, tr_st});
            }
            if(pp.ok && !xf)
                for(const size_t o : {pp.a, pp.b})
                    if(o >= ls && o < ls + len)
                        decos.push_back({o - ls, o - ls + 1, 20, mp_st});
            if(!xf) {
                snippet_spans(ls, len, decos);
                E.buf().decos.spans_on_line(ls, len, decos);
            } else if(mdv) {
                // decorations speak source offsets: carry them over to the
                // concealed text, then lay the icons on top
                view_decos.clear();
                if(dg) diag_spans(E.buf().diags, ls, len, view_decos);
                search_spans(file_row, real, view_decos);
                if(pp.ok)
                    for(const size_t o : {pp.a, pp.b})
                        if(o >= ls && o < ls + len)
                            view_decos.push_back(
                                {o - ls, o - ls + 1, 20, mp_st});
                snippet_spans(ls, len, view_decos);
                E.buf().decos.spans_on_line(ls, len, view_decos);
                for(const LineSpan& v : view_decos)
                    decos.push_back({pv.map(v.lo), pv.map(v.hi), v.prio, v.st});
                decos.insert(decos.end(), pv.marks.begin(), pv.marks.end());
            } else {
                decos.insert(decos.end(), pv.marks.begin(), pv.marks.end());
                if(hi > lo) {
                    const Style vst =
                        theme_ui("ui.visual", Style{.attrs = ATTR_REVERSE});
                    size_t cur = lo;
                    for(const LineSpan& m : pv.marks) {
                        if(m.hi <= cur || m.lo >= hi) continue;
                        if(m.lo > cur) decos.push_back({cur, m.lo, 0, vst});
                        cur = std::max(cur, m.hi);
                    }
                    if(cur < hi) decos.push_back({cur, hi, 0, vst});
                    lo = hi = 0;
                }
            }
            compose_spans(decos, runs);
            put_line(y, line, s0, cols, x0, spans, lo, hi, runs);
            put_indent_leads(y, line, x0, s0, cols);
            if(cl_on && file_row == E.cy)  // tint the empty tail of the row too
                for(int x = g_px + g; x < g_px + x0 + cols && x < scr.width();
                    ++x)
                    if(Cell& c = scr.at(x, y); c == Cell{}) c.style = cl_st;
            if(!pvw)  // whole-line bands (markdown headings, code blocks)
                if(const auto f = E.buf().decos.fill_on_line(ls, len))
                    for(int x = g_px + g;
                        x < g_px + x0 + cols && x < scr.width();
                        ++x)
                        if(Cell& c = scr.at(x, y); c == Cell{}) c.style = *f;
            if(pre > 0) {  // Helix-style prefix; keep the row tint underneath
                Style ws = theme_ui("ui.wrap", Style{.attrs = ATTR_DIM});
                const uint32_t bg = scr.at(g_px + g, y).style.bg;
                if(bg != 0xFFFFFFFF) ws.bg = bg;
                put_text(g, y, kWrapPrefix, E.term_cols, ws);
            }
            if(opts.colorcolumn > 0) {
                const int x = g_px + x0 + (opts.colorcolumn - 1) - s0;
                if(x >= g_px + x0 && x < g_px + x0 + cols && x < scr.width())
                    style_patch(scr.at(x, y).style, cc_st);
            }
            if(seg + 1 == nseg) {  // virtual text goes after the last segment
                eols.clear();
                VirtText diag_vt;
                if(dg && opts.diag_virtual_text)
                    if(const Diag* w =
                           diag_worst_on_line(E.buf().diags, ls, len)) {
                        Style vs = theme_ui("diag.virtual",
                                            Style{.attrs = ATTR_ITALIC});
                        if(vs.fg == 0xFFFFFFFF) vs.fg = diag_color(w->severity);
                        diag_vt = {std::format("■ {}", diag_first_line(*w)),
                                   vs};
                        eols.push_back({kPrioDiag - w->severity, &diag_vt});
                    }
                E.buf().decos.eol_on_line(ls, len, eols);
                VirtText fold_vt;
                std::vector<VirtText> closer_vts;
                if(const fold::Span* sp = F.span_at(file_row);
                   sp && sp->head == file_row) {
                    // brighter while the cursor is on the fold line
                    const Style fst =
                        file_row == E.cy
                            ? theme_ui(
                                  "ui.fold.cursor",
                                  Style{.fg = 0xa6adc8, .attrs = ATTR_ITALIC})
                            : theme_ui(
                                  "ui.fold",
                                  Style{.fg = 0x6c7086, .attrs = ATTR_ITALIC});
                    fold_vt = {fold_text(sp->head,
                                         sp->end,
                                         opts.nerdicons ? "\uf141" : "⋯"),
                               fst};
                    const std::string closer = fold_closer(sp->head, sp->end);
                    // first, next to the head; the closer follows one space on
                    eols.push_back({INT_MAX, &fold_vt, closer.empty() ? 0 : 1});
                    if(!closer.empty()) {
                        // Draw the hidden closer with the syntax (and rainbow)
                        // style of the line it actually comes from.
                        const size_t ls_end =
                            E.buf().pt.line_start(static_cast<size_t>(sp->end));
                        const std::string ct =
                            E.buf().pt.line_text(static_cast<size_t>(sp->end));
                        const auto& cspans =
                            E.buf().syntax.line_spans(ls_end, ct.size());
                        const size_t off = ct.find_first_not_of(" \t");
                        if(off != std::string::npos) {
                            closer_vts.reserve(ct.size() - off);
                            for(size_t p = off; p < ct.size();) {
                                const Style st = style_at(cspans, p);
                                size_t q = p + 1;
                                while(q < ct.size() &&
                                      style_at(cspans, q) == st)
                                    ++q;
                                closer_vts.push_back({ct.substr(p, q - p), st});
                                p = q;
                            }
                            for(VirtText& vt : closer_vts)
                                eols.push_back({INT_MAX, &vt, 0});
                        }
                    }
                }
                put_eols(y, line, x0, eols, s0);
                // End-of-line text is drawn after the cursorline tint and
                // replaces those cells, so carry the tint over to it
                if(cl_on && file_row == E.cy && cl_st.bg != 0xFFFFFFFF)
                    for(int x = g_px + g;
                        x < g_px + x0 + cols && x < scr.width();
                        ++x)
                        if(Cell& c = scr.at(x, y); c.style.bg == 0xFFFFFFFF)
                            c.style.bg = cl_st.bg;
            }
            if(++seg >= nseg) {
                seg = 0;
                cur_line = F.next_visible(cur_line);
                starts.clear();
            }
        }
    }
    g_px = 0;
}

namespace {
struct ScreenPos {
    int x, y;
};

// The extra cursors (and their visual selections) as styled cells.
void draw_extra_cursors() {
    if(!mc_active() || hover_live()) return;
    const win::Win* fw = win::focus();
    const int ox = fw ? fw->rect.x : tree_cols();
    const int oy = fw ? fw->rect.y : 0;
    const int rows = fw ? fw->rect.h - 1 : win_area_rows();  // minus status row
    const int base = ox + gutter();
    const int W = text_cols();
    const Style cur = theme_ui("ui.multicursor", Style{.attrs = ATTR_REVERSE});
    const Style sel = theme_ui("ui.multicursor.select",
                               theme_ui("ui.visual", Style{.bg = 0x45475a}));
    const PieceTable& pt = E.buf().pt;

    // Byte range of the lines that can be on screen (a line takes at least
    // one row, so the row count bounds the line count). Marks outside it are
    // skipped before any per-mark work.
    const int last_line = std::clamp(
        fs().line_at_row(fs().visible_row(E.row_offset) + rows),
        0,
        E.num_rows() - 1);
    const size_t vis_lo = pt.line_start(static_cast<size_t>(
        std::clamp(E.row_offset, 0, E.num_rows() - 1)));
    const size_t vis_hi = pt.line_end(static_cast<size_t>(last_line));

    // One line's text and wrap starts, reused while painting runs along it.
    size_t c_line = std::string::npos;
    std::string c_text;
    std::vector<int> c_starts;

    const auto paint = [&](size_t off, const Style& st) {
        const LineCol lc = pt.to_linecol(std::min(off, pt.size()));
        const int line = static_cast<int>(lc.line);
        if(fs().head_of(line) != line) return;  // inside a closed fold
        if(lc.line != c_line) {
            c_line = lc.line;
            c_text = pt.line_text(lc.line);
            c_starts.clear();
        }
        const int rx = cx_to_rx(c_text, static_cast<int>(lc.col));
        int x, y;
        if(!opts.wrap) {
            x = base + rx - E.col_offset;
            y = oy + fs().visible_row(line) - fs().visible_row(E.row_offset);
        } else {
            if(c_starts.empty()) c_starts = wrap_starts(line, W);
            const std::vector<int>& starts = c_starts;
            const int seg = seg_of(starts, rx);
            if(line < E.row_offset || (line == E.row_offset && seg < E.row_sub))
                return;
            x = base + (seg > 0 ? wrap_prefix_cols() : 0) + rx - starts[seg];
            y = oy + rows_between(
                         {E.row_offset, E.row_sub}, {line, seg}, W, rows + 1);
        }
        if(y < oy || y >= oy + rows || x < base || x >= scr.width()) return;
        style_patch(scr.at(x, y).style, st);
    };

    for(const McMark& m : mc_marks()) {
        if(E.mode == VISUAL && m.anchor != m.pos) {
            // clipped to the screen, so a selection that starts above the
            // view still paints the part you can see
            const size_t lo = std::max(std::min(m.pos, m.anchor), vis_lo);
            const size_t hi = std::min(std::max(m.pos, m.anchor), vis_hi + 1);
            int budget = 4000;  // a huge selection is not worth painting
            for(size_t o = lo; o < hi && budget-- > 0;
                o += std::max<size_t>(utf8_seq_len(pt.at(o)), 1))
                paint(o, sel);
        }
        if(m.pos >= vis_lo && m.pos <= vis_hi) paint(m.pos, cur);
    }
}

ScreenPos cursor_screen() {
    // a focused hover pane owns the view registers, and sits at its own rect
    const win::Win* fw = hover_live() ? hover_live() : win::focus();
    const int ox = fw ? fw->rect.x : tree_cols();
    const int oy = fw ? fw->rect.y : 0;
    const int base = ox + gutter();
    if(!opts.wrap)
        return {base + g_crx - E.col_offset,
                oy + fs().visible_row(E.cy) - fs().visible_row(E.row_offset)};
    const int W = text_cols();
    const auto st = wrap_starts(E.cy, W);
    const int cs = seg_of(st, g_crx);
    const int pre = cs > 0 ? wrap_prefix_cols() : 0;
    return {base + pre + g_crx - st[cs],
            oy + rows_between({E.row_offset, E.row_sub}, {E.cy, cs}, W)};
}

}  // namespace

void editor_draw_tree() {
    const int w = tree_cols() - 1;
    if(w <= 0) return;
    const int rows = win_area_rows();
    const auto& lines = tree_view(rows);
    for(int y = 0; y < rows; ++y) {
        const TreeLine& l = lines[static_cast<size_t>(y)];
        const Style sel =
            theme_ui("ui.tree.select", Style{.attrs = ATTR_REVERSE});
        const Style vsel =
            theme_ui("ui.tree.visual",
                     theme_ui("ui.visual", Style{.attrs = ATTR_REVERSE}));
        const Style fill = l.selected ? sel : l.visual ? vsel : Style{};
        for(int x = 0; x < w; ++x) scr.at(x, y) = Cell{U' ', 1, fill};
        int x = 0;
        for(const TreeSeg& s : l.segs) {
            Style st = s.st;
            if(l.selected) style_patch(st, sel);
            else if(l.visual) style_patch(st, vsel);
            x = put_text(x, y, s.text, w, st);
        }
        scr.at(w, y) =
            Cell{U'│', 1, theme_ui("ui.tree.sep", Style{.attrs = ATTR_DIM})};
    }
}

namespace {
constexpr uint32_t kUnset = 0xFFFFFFFF;

// Draws (or just measures) one side of the bar. Left blocks are followed by
// an arrow into the next block (or the bar), right blocks are preceded by one.
int draw_side(int y,
              int x,
              const std::vector<StatusItem>& items,
              uint32_t bar_bg,
              std::string_view glyph,
              bool left,
              bool draw) {
    const int x0 = x;
    uint32_t prev = left ? kUnset : bar_bg;
    const auto boundary = [&](uint32_t from, uint32_t to) {
        if(glyph.empty() || from == kUnset || to == kUnset || from == to)
            return;
        if(draw)
            scr.at(x, y) = Cell{
                utf8_decode(glyph, 0).cp,
                1,
                left ? Style{.fg = from, .bg = to  }
                     : Style{.fg = to,   .bg = from}
            };
        ++x;
    };
    const auto emit = [&](std::string_view text, const Style& st) {
        if(draw) x = put_text(x, y, text, scr.width(), st);
        else x += text_width(text);
    };
    for(const StatusItem& it : items) {
        const StatusBlock& b = it.block;
        boundary(prev, b.base.bg);
        if(b.pad) emit(" ", b.base);
        for(const StatusPiece& p : b.pieces) {
            Style st = b.base;
            style_patch(st, p.st);
            emit(p.text, st);
        }
        if(b.pad) emit(" ", b.base);
        prev = b.base.bg;
    }
    if(left) boundary(prev, bar_bg);
    return x - x0;
}

// Drops the lowest-priority block of either side. False when nothing may go.
bool drop_one(std::vector<StatusItem>& l, std::vector<StatusItem>& r) {
    std::vector<StatusItem>* side = nullptr;
    size_t at = 0;
    int best = 100;  // 100+ (the mode pill) never goes
    for(auto* v : {&l, &r})
        for(size_t i = 0; i < v->size(); ++i)
            if((*v)[i].block.prio < best) {
                best = (*v)[i].block.prio;
                side = v;
                at = i;
            }
    if(!side) return false;
    side->erase(side->begin() + static_cast<std::ptrdiff_t>(at));
    return true;
}
}  // namespace

void editor_draw_output() {
    const int rows = dock_rows();
    if(rows == 0) return;
    const int y0 = win_area_rows();
    const int saved = g_px;
    g_px = 0;
    const int w = scr.width();
    dock_paint(
        [&](int x, int y, std::string_view s, Style st) {
            put_text(x, y0 + y, s, w, st);
        },
        w,
        rows);
    g_px = saved;
}

// A column between side-by-side windows. Rows that are some window's status
// bar stay filled with the bar colour, so the bars read as one line.
void editor_draw_win_seps() {
    const Style sep =
        theme_ui("ui.winsep", theme_ui("ui.tree.sep", Style{.fg = 0x585b70}));
    const Style bar = statusline_bar_style();
    for(const win::Rect& s : win::separators()) {
        for(int y = s.y; y < s.y + s.h && y < scr.height(); ++y) {
            bool status_row = false;
            for(const win::Win* w : win::all())
                if(w->rect.x + w->rect.w == s.x &&
                   w->rect.y + w->rect.h - 1 == y)
                    status_row = true;
            scr.at(s.x, y) =
                status_row ? Cell{U' ', 1, bar} : Cell{U'│', 1, sep};
        }
    }
}

// Inside a window's viewport; the bar is the viewport's last row. Only the
// focused window gets the full statusline, the others a quiet name + position.
void editor_draw_status_bar(bool active) {
    const int y = scr.height() - 1;
    Style bar = statusline_bar_style();
    if(!active) {
        bar = theme_ui("ui.statusline.nc", bar);
        for(int x = 0; x < scr.width(); ++x) scr.at(x, y) = Cell{U' ', 1, bar};
        const std::string pos = std::format("{}:{} ", E.cy + 1, E.cx + 1);
        put_text(1, y, buffer_name(E.cur), scr.width(), bar);
        put_text(std::max(scr.width() - static_cast<int>(pos.size()), 0),
                 y,
                 pos,
                 scr.width(),
                 bar);
        return;
    }
    for(int x = 0; x < scr.width(); ++x) scr.at(x, y) = Cell{U' ', 1, bar};
    const StatusLayout& lay = statusline_layout();
    if(!lay.enabled) return;

    std::vector<StatusItem> L = statusline_eval(lay.left);
    std::vector<StatusItem> R = statusline_eval(lay.right);
    const std::string lg = statusline_sep(true), rg = statusline_sep(false);
    const auto total = [&] {
        return draw_side(y, 0, L, bar.bg, lg, true, false) +
               draw_side(y, 0, R, bar.bg, rg, false, false);
    };
    while(total() + 1 > scr.width() && drop_one(L, R)) {
    }

    const int lw = draw_side(y, 0, L, bar.bg, lg, true, true);
    const int rw = draw_side(y, 0, R, bar.bg, rg, false, false);
    if(scr.width() - rw >= lw)
        draw_side(y, scr.width() - rw, R, bar.bg, rg, false, true);
}

void editor_draw_message_bar() {
    if(!E.status_message.empty() && time(nullptr) - E.status_message_time < 5) {
        put_text(0,
                 editor_message_row(),
                 E.status_message,
                 scr.width(),
                 theme_ui("ui.message", Style{}));
    } else if(opts.diagnostics) {
        const PieceTable& pt = E.buf().pt;
        const size_t ls = pt.line_start(static_cast<size_t>(E.cy));
        if(const Diag* w = diag_worst_on_line(
               E.buf().diags, ls, pt.line_end(static_cast<size_t>(E.cy)) - ls))
            put_text(0,
                     editor_message_row(),
                     std::format(
                         "{}: {}", diag_name(w->severity), diag_first_line(*w)),
                     scr.width(),
                     [&] {
                         Style ms = theme_ui("diag.message", Style{});
                         if(ms.fg == 0xFFFFFFFF)
                             ms.fg = diag_color(w->severity);
                         return ms;
                     }());
    }
}

}  // namespace

void render_resize(int rows, int cols) {
    rows = std::max(rows, 3);  // status + message bar + 1 text row
    cols = std::max(cols, 1);
    E.term_rows = rows - 2;
    E.term_cols = cols;
    scr.resize(cols, rows);
    if(term_caps().scroll_region) scr.set_scroll_rows(E.term_rows);
}

uint64_t overlay_stamp() {
    uint64_t h = reinterpret_cast<uintptr_t>(&E.buf());
    for(const uint64_t v : {E.buf().pt.revision(),
                            static_cast<uint64_t>(E.cx),
                            static_cast<uint64_t>(E.cy),
                            static_cast<uint64_t>(E.mode)})
        h = h * 1000003u ^ v;
    return h;
}

void emit_change_events() {
    static const Buffer* last_buf = nullptr;
    static uint64_t last_rev = 0;
    static int last_cx = -1, last_cy = -1;
    const Buffer* b = &E.buf();
    if(b == last_buf) {
        if(b->pt.revision() != last_rev) events_emit("text_changed");
        if(E.cx != last_cx || E.cy != last_cy) events_emit("cursor_moved");
    }
    last_buf = &E.buf();
    last_rev = E.buf().pt.revision();
    last_cx = E.cx;
    last_cy = E.cy;
}

namespace {

// The K popup's panes: real windows over their own buffers, drawn on top of
// the frame the overlay just painted (overlay_draw would wipe them if they
// went first). The focused one owns the view registers and is drawn live.
void draw_hover_windows(const Viewport& vp) {
    const std::vector<win::Win*> panes = hover_layout(vp);
    if(panes.empty()) return;
    win::Win* live = hover_live() ? hover_live() : win::focus();
    const EditorMode real_mode = E.mode;
    win_leave_view(live);
    for(win::Win* p : panes) {
        const bool act = p == hover_live();
        win_enter_view(p);
        win_apply_rect(p);
        E.mode = act ? real_mode : NORMAL;
        g_win_active = act;
        if(!act) win_clamp_view();
        E.buf().sync_anchors();
        editor_scroll();
        scr.set_viewport(p->rect.x, p->rect.y, p->rect.w, p->rect.h - 1);
        editor_draw_rows();
        // The popup's own styling goes under whatever the row drawing set
        // (cursorline, selection, search): ours first, theirs patched on top.
        for(int y = 0; y < p->rect.h - 1; ++y) {
            const auto* segs = hover_line_segs(p, E.row_offset + y);
            if(!segs) continue;
            for(const HoverSeg& sg : *segs)
                for(int c = sg.c0; c < sg.c1; ++c) {
                    const int x = c - E.col_offset;
                    if(x < 0 || x >= p->rect.w) continue;
                    Cell& cell = scr.at(x, y);
                    Style st = sg.st;
                    style_patch(st, cell.style);
                    cell.style = st;
                }
        }
        scr.clear_viewport();
        win_leave_view(p);
    }
    E.mode = real_mode;
    g_win_active = true;
    win_enter_view(live);
    win_apply_rect(live);
    editor_scroll();
}

}  // namespace

void editor_refresh_screen() {
    bool resized = false;
    if(resize_pending()) {
        resize_ack();  // clear first: a resize during the query re-arms it
        int rows, cols;
        if(query_window_size(&rows, &cols) == 0) {
            render_resize(rows, cols);
            resized = true;
        }
    }
    static uint64_t theme_seen = 0;
    if(const uint64_t r = theme_rev(); r != theme_seen) {
        theme_seen = r;
        for(auto& b : E.buffers) b->syntax.restyle();
        lsp_sync_semantic_refresh();
        scr.invalidate();
    }
    tree_layout(scr.width());
    dock_layout(scr.height() - 2);
    windows_ensure();
    {
        const int area = std::max(scr.height() - 1 - dock_rows(), 2);
        win_set_area_rows(area);
        win::layout(
            {tree_cols(), 0, std::max(scr.width() - tree_cols(), 1), area});
        // The terminal's scroll-region trick only fits one full-height window.
        if(term_caps().scroll_region)
            scr.set_scroll_rows(win::count() == 1 ? area - 1 : 0);
        win_apply_rect(win::focus());
    }
    if(resized) overlay_resized();
    lsp_sync_tick();
    emit_change_events();
    hover_tick();
    scr.clear();
    {
        win::Win* fw = win::focus();
        // With a hover pane focused the view registers are the pane's; the
        // tiled windows then all draw as inactive from their parked views.
        win::Win* live = hover_live() ? hover_live() : fw;
        const EditorMode real_mode = E.mode;
        win_leave_view(live);
        for(win::Win* w : win::all()) {
            const bool act = w == live;
            win_enter_view(w);
            win_apply_rect(w);
            E.mode = act ? real_mode : NORMAL;
            g_win_active = act;
            if(!act) win_clamp_view();  // its buffer may have shrunk
            Buffer& b = E.buf();
            b.syntax.update(b.pt, b.eol);
            b.sync_anchors();
            // Ranges are only shifted while typing; recompute once it is over,
            // and only when something is closed (nothing else needs them).
            if(E.mode != INSERT && b.folds.stale && !b.folds.anchors().empty())
                fold_ensure(b);
            editor_scroll();
            scr.set_viewport(w->rect.x, w->rect.y, w->rect.w, w->rect.h);
            editor_draw_rows();
            editor_draw_status_bar(act);
            scr.clear_viewport();
            win_leave_view(w);
        }
        E.mode = real_mode;
        g_win_active = true;
        win_enter_view(live);
        win_apply_rect(live);
        editor_scroll();  // g_crx and E.rx for the focused window again
        if(live == fw) win_set_hint(cursor_screen().x, cursor_screen().y);
        draw_extra_cursors();
    }
    overlay_tick();
    editor_draw_win_seps();
    editor_draw_tree();
    editor_draw_output();
    editor_draw_message_bar();
    const PromptView& pv = prompt_view();
    const ScreenPos cp = cursor_screen();
    const Viewport vp{.cols = scr.width(),
                      .text_rows = scr.height() - 1,
                      .rows = scr.height(),
                      .cur_x = cp.x,
                      .cur_y = cp.y};
    overlay_draw(scr, vp, pv.active);
    draw_hover_windows(vp);
    int ox = 0, oy = 0;
    bool ov_block = false;
    const bool ov_cur = !pv.active && overlay_cursor(vp, ox, oy, &ov_block);
    // A focused panel that hides its cursor (a terminal can) leaves the text
    // cursor where it was.
    int dx = 0, dy = 0;
    const bool dock_focus = !pv.active && !ov_cur && dock_cursor(dx, dy);
    const int sx = pv.active        ? std::min(pv.col, scr.width() - 1)
                   : ov_cur         ? ox
                   : dock_focus     ? dx
                   : tree_focused() ? 0
                                    : vp.cur_x;
    const int sy = pv.active        ? editor_message_row()
                   : ov_cur         ? oy
                   : dock_focus     ? win_area_rows() + dy
                   : tree_focused() ? tree_cursor_row()
                                    : vp.cur_y;
    scr.cursor(sx, sy);
    // text-entry overlays get the insert bar; a block overlay (the focused
    // hover popup) reads like normal mode
    set_cursor_for_mode(ov_cur && ov_block    ? NORMAL
                        : pv.active || ov_cur ? INSERT
                                              : E.mode);
    // Cursor colour. Never "unset" while cursor_inverse is on: OSC 112 hands
    // the colour to the terminal, whose default can resolve to the background.
    constexpr uint32_t kNone = 0xFFFFFFFF;
    constexpr uint32_t kCursorFallback = 0xffffff;
    constexpr uint32_t kCursorlineBg = 0x313244;
    uint32_t col = theme_ui("ui.cursor", Style{}).fg;
    if(opts.cursor_inverse) {
        if(col == kNone) col = kCursorFallback;
        const bool in_text =
            !pv.active && !ov_cur && !tree_focused() && !dock_focus;
        if(in_text && sx >= 0 && sx < scr.width() && sy >= 0 &&
           sy < scr.height()) {
            const Cell& c = scr.at(sx, sy);
            const bool glyph = c.width > 0 && c.chr > U' ' && c.chr != 0x7f;
            // reversed cells draw their fg as the background: skip them
            if(glyph && !(c.style.attrs & ATTR_REVERSE)) {
                const uint32_t cur_bg =
                    theme_ui("ui.search.current", Style{.bg = kSearchCurBg}).bg;
                const uint32_t tok =
                    c.style.bg == cur_bg
                        ? theme_ui("ui.search.cursor",
                                   Style{.fg = kSearchCurCursor})
                              .fg
                        : c.style.fg;
                const Style base = theme_ui("ui.normal", Style{});
                const bool is_bg =
                    tok == c.style.bg || tok == base.bg || tok == kCursorlineBg;
                if(tok != kNone && !is_bg) col = tok;
            }
        }
    }
    set_cursor_color(col);
    scr.flush();
}

int editor_message_row() { return scr.height() - 1; }

int editor_screen_cols() { return scr.width(); }
