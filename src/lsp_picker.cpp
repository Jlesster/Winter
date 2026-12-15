#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <vector>
#include "buflist.hpp"
#include "loop.hpp"
#include "lsp_db.hpp"
#include "lsp_install.hpp"
#include "lsp_sync.hpp"
#include "picker.hpp"
#include "render.hpp"
#include "src/core.hpp"
#include "src/editor.hpp"

namespace {

enum class View { All, Buffer, Installed, Outdated, Running };

unsigned g_serial = 0;
bool g_pending = false;
View g_view = View::All;
std::string g_lang;  // filetype of the buffer :lsp was opened from

struct Look {
    const char* glyph;
    uint32_t fg;
};
Look look(PkgState s) {
    switch(s) {
        case PkgState::Installed: return {"●", 0xa6e3a1};
        case PkgState::Outdated: return {"↑", 0xf9e2af};
        case PkgState::Installing: return {"◐", 0x89b4fa};
        case PkgState::Failed: return {"✗", 0xf38ba8};
        case PkgState::OnPath: return {"◇", 0x94e2d5};
        case PkgState::Available: return {"○", 0x9399b2};
        case PkgState::Unsupported: return {"–", 0x6c7086};
    }
    return {"?", 0xFFFFFFFF};
}

const char* state_name(PkgState s) {
    switch(s) {
        case PkgState::Installed: return "installed";
        case PkgState::Outdated: return "installed, update available";
        case PkgState::Installing: return "installing";
        case PkgState::Failed: return "install failed";
        case PkgState::OnPath: return "found on PATH (not installed by winter)";
        case PkgState::Available: return "available";
        case PkgState::Unsupported: return "can't be installed here";
    }
    return "";
}

// The registry has placeholder versions ("<short-sha>"): not worth showing.
std::string ver(const std::string& v) {
    if(v.starts_with('<')) return {};
    if(v.size() > 1 && v[0] == 'v' && v[1] >= '0' && v[1] <= '9')
        return v.substr(1);  // "v0.24.0" and "0.13.0" line up
    return v;
}

size_t cells(const std::string& s) {  // good enough: one cell per code point
    size_t n = 0;
    for(const unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

std::string pad(std::string s, size_t w) {
    const size_t n = cells(s);
    if(n < w) s.append(w - n, ' ');
    return s;
}

std::vector<LspRow> g_rows;  // what the list was last built from

const LspRow* cached(const std::string& server) {
    for(const LspRow& r : g_rows)
        if(r.server == server) return &r;
    return nullptr;
}

bool is_running(const std::string& server) {
    const std::string s = lsp_sync_server_state(server);
    return !s.empty() && !s.starts_with("dead");
}

bool in_lang(const LspRow& r) {
    return !g_lang.empty() &&
           std::ranges::find(r.filetypes, g_lang) != r.filetypes.end();
}

bool shown(const LspRow& r) {
    switch(g_view) {
        case View::All: return true;
        case View::Buffer: return in_lang(r);
        case View::Installed:
            return r.state == PkgState::Installed ||
                   r.state == PkgState::Outdated;
        case View::Outdated: return r.state == PkgState::Outdated;
        case View::Running: return is_running(r.server);
    }
    return true;
}

std::string view_name() {
    switch(g_view) {
        case View::All: return "all";
        case View::Buffer: return g_lang;
        case View::Installed: return "installed";
        case View::Outdated: return "outdated";
        case View::Running: return "running";
    }
    return "";
}

void next_view() {
    constexpr View order[] = {View::All,
                              View::Buffer,
                              View::Installed,
                              View::Outdated,
                              View::Running};
    size_t i = 0;
    while(order[i] != g_view) ++i;
    do i = (i + 1) % std::size(order);
    while(order[i] == View::Buffer && g_lang.empty());
    g_view = order[i];
}

std::string detail_of(const LspRow& r) {
    std::string v;
    switch(r.state) {
        case PkgState::Installed:
            v = ver(r.have).empty() ? "installed" : ver(r.have);
            break;
        case PkgState::Outdated:
            v = (ver(r.have).empty() || ver(r.latest).empty())
                    ? std::string("update")
                    : ver(r.have) + "→" + ver(r.latest);
            break;
        case PkgState::Available: v = ver(r.latest); break;
        case PkgState::OnPath: break;
        case PkgState::Installing:
        case PkgState::Failed:
        case PkgState::Unsupported: v = r.note; break;
    }
    const std::string rt = lsp_sync_server_state(r.server);
    std::string flag;
    if(rt.starts_with("dead")) flag = "dead";
    else if(rt == "starting") flag = "starting";
    else if(rt == "ready") flag = "running";
    else if(r.enabled) flag = "⏻";
    if(r.state == PkgState::Installing || r.state == PkgState::Failed ||
       r.state == PkgState::Unsupported)
        return v;  // the note is the whole story
    return flag.empty() ? v : pad(v, 8) + " " + flag;
}

const char* group_of(PkgState s) {
    switch(s) {
        case PkgState::Installing: return "Installing";
        case PkgState::Outdated: return "Update available";
        case PkgState::Installed: return "Installed";
        case PkgState::Failed: return "Failed";
        case PkgState::OnPath: return "On PATH (not managed by winter)";
        case PkgState::Available: return "Available";
        case PkgState::Unsupported: return "No install recipe";
    }
    return "";
}

std::vector<PickItem> items_of(const std::vector<LspRow>& rows) {
    std::vector<PickItem> v;
    size_t id = 0;
    for(const LspRow& r : rows) {
        if(!shown(r)) continue;
        const Look l = look(r.state);
        v.push_back({.text = r.server,
                     .detail = detail_of(r),
                     .icon = std::string(l.glyph) + " ",
                     .id = id++,
                     .icon_fg = l.fg,
                     .dim = r.state == PkgState::Unsupported,
                     .group = group_of(r.state)});
    }
    if(v.empty())
        v.push_back(rows.empty() ? PickItem{.text = "(no server database yet)",
                                            .detail = "C-s to fetch"}
                                 : PickItem{.text = "(nothing in this view)",
                                            .detail = "C-f for another view"});
    return v;
}

std::string title_of(const std::vector<LspRow>& rows) {
    size_t inst = 0, out = 0, run = 0;
    for(const LspRow& r : rows) {
        if(r.state == PkgState::Installed || r.state == PkgState::Outdated)
            ++inst;
        if(r.state == PkgState::Outdated) ++out;
        if(is_running(r.server)) ++run;
    }
    std::string t = std::format("LSP · {} · {} installed", view_name(), inst);
    if(out) t += std::format(" · {} outdated", out);
    if(run) t += std::format(" · {} running", run);
    return t;
}

// Keys that do something for the highlighted row, plus the always-on ones.
std::string enter_action(const LspRow& r) {
    switch(r.state) {
        case PkgState::Available: return "install";
        case PkgState::Failed: return "retry the install";
        case PkgState::Outdated: return "update";
        case PkgState::Installed:
        case PkgState::OnPath:
            return r.enabled ? "restart" : "enable and start";
        case PkgState::Installing: return "(installing...)";
        case PkgState::Unsupported: return "(no install recipe)";
    }
    return "";
}

std::string hint_of(const LspRow* r) {
    std::string h;
    if(r) {
        h = "Enter " + enter_action(*r);
        if(r->state == PkgState::Installed || r->state == PkgState::Outdated)
            h += "  ^x uninstall";
    }
    if(editor_screen_cols() < 110) {  // no pane
        if(!h.empty()) h += "  ";
        h += "^d on/off  ^l info  ^f view  ^s sync";
        size_t out = 0;
        for(const LspRow& x : g_rows) out += x.state == PkgState::Outdated;
        if(out) h += std::format("  ^t update all ({})", out);
    }
    return h;
}

void update_hint() {
    if(!picker_active() || picker_serial() != g_serial) return;
    const auto sel = picker_selected();
    picker_set_hint(hint_of(sel ? cached(sel->text) : nullptr));
}

void refresh_now() {
    if(!picker_active() || picker_serial() != g_serial) return;
    g_rows = lsp_rows();
    picker_set_title(title_of(g_rows));
    picker_set_items(items_of(g_rows));
    update_hint();
}

// Coalesced: npm and friends print a line per package.
void refresh() {
    if(g_pending) return;
    g_pending = true;
    loop_after(80, [] {
        g_pending = false;
        refresh_now();
    });
}

void say(const std::string& m) { editor_set_status_message("lsp: {}", m); }

void after_install(const std::string& server, bool ok, const std::string& msg) {
    say((ok ? "" : "failed: ") + msg);
    if(!ok) return;
    if(!lsp_sync_server_state(server).empty()) lsp_sync_server_restart(server);
    for(auto& b : E.buffers) lsp_sync_attach(*b);
}

std::optional<LspRow> row_of(const std::string& server) {
    for(LspRow& r : lsp_rows())
        if(r.server == server) return std::move(r);
    return std::nullopt;
}

std::string info_of(const LspRow& r) {
    std::string o = lsp_db_describe(r.server);
    o += std::format("\nstatus:      {}{}\n",
                     state_name(r.state),
                     r.enabled ? "" : "  (not enabled)");
    if(!r.have.empty()) o += "installed:   " + r.have + "\n";
    if(!r.latest.empty()) o += "registry:    " + r.latest + "\n";
    if(!r.note.empty()) o += "note:        " + r.note + "\n";
    if(!r.package.empty())
        if(const std::string log = lsp_install_log(r.package); !log.empty())
            o += "\ninstall log:\n" + log + "\n";
    o += lsp_sync_server_log(r.server);
    return o;
}

std::string enter_action(const LspRow& r);

std::string preview_of(const LspRow& r) {
    const std::string rt = lsp_sync_server_state(r.server);
    std::string o = "# Status\n";
    o += std::format("  state:       {}\n", state_name(r.state));
    if(r.state == PkgState::Installed || r.state == PkgState::Outdated ||
       r.state == PkgState::OnPath)
        o += std::format("  enabled:     {}\n", r.enabled ? "yes" : "no");
    if(!rt.empty()) o += "  running:     " + rt + "\n";
    if(!ver(r.have).empty()) o += "  installed:   " + ver(r.have) + "\n";
    if(!ver(r.latest).empty() && r.latest != r.have)
        o += "  registry:    " + ver(r.latest) + "\n";
    if(r.state == PkgState::Installed || r.state == PkgState::Outdated)
        o += "  location:    " + lsp_pkg_root() + "/" + r.package + "\n";
    if(!r.note.empty()) o += "  note:        " + r.note + "\n";

    // the db description minus its name line
    std::string d = lsp_db_describe(r.server);
    if(const size_t nl = d.find('\n'); nl != std::string::npos)
        d.erase(0, nl + 1);
    o += "\n# Server\n" + d;

    o += "\n# Keys\n";
    o += "  Enter        " + enter_action(r) + "\n";
    o += "  ^d           enable / disable\n";
    o += "  ^x           uninstall\n";
    o += "  ^r           restart\n";
    o += "  ^l           full info and logs\n";
    o += "  ^f           next view\n";
    o += "  ^s           refresh the server database\n";
    o += "  ^t           update everything outdated\n";
    return o;
}

void act_default(const LspRow& r) {
    switch(r.state) {
        case PkgState::Available:
        case PkgState::Failed:
            lsp_install(r.server, {}, [s = r.server](bool ok, std::string m) {
                after_install(s, ok, m);
            });
            break;
        case PkgState::Outdated:
            lsp_update(r.server, {}, [s = r.server](bool ok, std::string m) {
                after_install(s, ok, m);
            });
            break;
        case PkgState::Installed:
        case PkgState::OnPath:
            if(!r.enabled)
                say(lsp_set_enabled(r.server, true) + " - " +
                    lsp_sync_server_start(r.server));
            else say(lsp_sync_server_restart(r.server));
            break;
        case PkgState::Installing:
            say(r.server + ": already installing");
            break;
        case PkgState::Unsupported: say(r.server + ": " + r.note); break;
    }
}

bool on_key(int c, const PickItem* sel) {
    loop_after(0, update_hint);
    switch(c) {
        case CTRL_KEY('s'):
            say("updating the server database...");
            lsp_db_refresh([](bool ok, std::string m) {
                say((ok ? "" : "failed: ") + m);
                refresh();
            });
            return true;
        case CTRL_KEY('t'):  // C-u is the input's erase-line
            lsp_update("", {}, [](bool ok, std::string m) {
                say((ok ? "" : "failed: ") + m);
                for(auto& b : E.buffers) lsp_sync_attach(*b);
            });
            return true;
        case CTRL_KEY('f'):
            next_view();
            refresh_now();
            return true;
        default: break;
    }
    if(c != '\r' && c != CTRL_KEY('x') && c != CTRL_KEY('r') &&
       c != CTRL_KEY('d') && c != CTRL_KEY('l'))
        return false;
    if(!sel) return true;
    const auto r = row_of(sel->text);
    if(!r) return true;
    if(c == '\r') {
        act_default(*r);
    } else if(c == CTRL_KEY('l')) {
        const std::string text = info_of(*r);
        picker_close();
        buffer_show_text("[lsp]", text);
        return true;
    } else if(c == CTRL_KEY('r')) {
        say(lsp_sync_server_restart(r->server));
    } else if(c == CTRL_KEY('d')) {
        const bool usable = r->state == PkgState::Installed ||
                            r->state == PkgState::Outdated ||
                            r->state == PkgState::OnPath;
        if(!usable) {
            say(r->server + ": install it first");
        } else {
            const bool on = !r->enabled;
            if(!on && !lsp_sync_server_state(r->server).empty())
                lsp_sync_server_stop(r->server);
            say(lsp_set_enabled(r->server, on));
        }
    } else {  // C-x
        if(!lsp_sync_server_state(r->server).empty())
            lsp_sync_server_stop(r->server);
        say(lsp_uninstall(r->server));
    }
    refresh();
    return true;
}

}  // namespace

void picker_lsp() {
    g_lang = std::string(E.buf().syntax.lang());
    g_view = View::All;
    if(!g_lang.empty() && std::ranges::any_of(lsp_rows(), in_lang))
        g_view = View::Buffer;

    PickerSpec s;
    s.prompt = "LSP> ";
    s.max_results = 2000;
    s.preview = true;
    s.on_preview = [](const PickItem& it) {
        const auto r = cached(it.text);
        return r ? preview_of(*r) : std::string();
    };
    s.on_key = on_key;
    s.on_accept = [](const PickItem&) {};
    s.on_close = [] {
        lsp_on_change({});
        lsp_sync_on_state({});
    };
    picker_open(std::move(s));  // runs the old picker's on_close first
    g_serial = picker_serial();
    lsp_on_change(refresh);
    lsp_sync_on_state(refresh);
    refresh_now();
}
