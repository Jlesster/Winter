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

#include "terminal.hpp"
#include "buflist.hpp"
#include "core.hpp"
#include "events.hpp"
#include "job.hpp"
#include "loop.hpp"
#include "overlay.hpp"
#include "script.hpp"

#include <asm-generic/ioctls.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <trux/core.hpp>
#include <trux/terminal/ansi.hpp>
#include <utility>

#include "keys.hpp"
#include "options.hpp"
#include "pty.hpp"

namespace {
termios g_orig{};
TermCaps g_caps{};
volatile sig_atomic_t g_resized = 0;

void on_winch(int) {
    g_resized = 1;
    loop_wake();
}  // only touch the flag in here

constexpr int kEscWaitMs = 5;

bool next_byte(char& b, int ms = 50) {
    pollfd p{STDIN_FILENO, POLLIN, 0};
    int r;
    while((r = poll(&p, 1, ms)) < 0 && errno == EINTR) {
    }
    return r > 0 && read(STDIN_FILENO, &b, 1) == 1;
}

std::string g_paste;
void read_paste() {
    static constexpr std::string_view kEnd = "\x1b[201~";
    g_paste.clear();
    char buf[4096];
    pollfd p{STDIN_FILENO, POLLIN, 0};
    for(;;) {
        int r;
        while((r = poll(&p, 1, 1000)) < 0 && errno == EINTR) {
        }
        if(r <= 0) return;
        const ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if(n <= 0) return;
        g_paste.append(buf, static_cast<size_t>(n));
        const size_t from =
            g_paste.size() > static_cast<size_t>(n) + kEnd.size()
                ? g_paste.size() - static_cast<size_t>(n) - kEnd.size()
                : 0;
        if(const size_t at = g_paste.find(kEnd, from);
           at != std::string::npos) {
            g_paste.resize(at);
            return;
        }
    }
}

int get_cursor_position(int* rows, int* cols);  // below

}  // namespace

const TermCaps& term_caps() { return g_caps; }

// terminal
[[noreturn]] void die(const char* s) {
    write(STDOUT_FILENO, "\x1b[2J", 4);
    write(STDOUT_FILENO, "\x1b[H", 3);
    perror(s);
    exit(1);
}

void install_winch_handler() {
    struct sigaction sa{};
    sa.sa_handler = on_winch;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // deliberately no SA_RESTART
    if(sigaction(SIGWINCH, &sa, nullptr) == -1) die("sigaction");
}

bool resize_pending() { return g_resized != 0; }
void resize_ack() { g_resized = 0; }

void editor_quit() {
    events_emit("quit");
    overlay_close_all();  // float on_close callbacks, Lua still alive
    buffer_remember_cursor();
    job_kill_all();
    pty_kill_all();
    script_shutdown();  // __gc handlers, then g_L = nullptr
    trux::ansi::leave_alt_screen();
    write(STDOUT_FILENO, "\x1b[2J", 4);
    write(STDOUT_FILENO, "\x1b[H", 3);
    exit(0);
}

void disable_raw_mode() {
    if(g_caps.cursor_shapes &&
       write(STDOUT_FILENO, "\x1b[0 q", 5) != 5) { /* best effort */
    }
    constexpr char kResetCursorColor[] = "\x1b]112\x1b\\";
    if(g_caps.cursor_shapes &&
       write(STDOUT_FILENO, kResetCursorColor, sizeof kResetCursorColor - 1) <
           0) { /* best effort */
    }
    write(STDOUT_FILENO, "\x1b[>4;0m", 7);
    write(STDOUT_FILENO, "\x1b[?2004l", 8);
    if(tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig) == -1) die("tcsetattr");
}

void enable_raw_mode() {
    {
        const char* t = std::getenv("TERM");
        const bool modern = !t || std::string_view(t) != "linux";
        g_caps = {modern, modern};
        if(!modern) opts.diag_undercurl = false;
    }
    if(tcgetattr(STDIN_FILENO, &g_orig) == -1) die("tcgetattr");
    atexit(disable_raw_mode);
    termios raw = g_orig;
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(OPOST);
    raw.c_cflag |= (CS8);
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;
    trux::ansi::enter_alt_screen();
    write(STDOUT_FILENO, "\x1b[>4;2m", 7);
    write(STDOUT_FILENO, "\x1b[?2004h", 8);
    if(tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) die("tcsetattr");
}

namespace {

int legacy_key(int k) {
    const int base = key_base(k);
    if(base >= ARROW_LEFT) return base;
    return key_mods(k) ? NONE : k;
}

int read_key(bool want_mods, int timeout_ms) {
    static int pushed = -1;
    if(pushed != -1) {
        const int k = pushed;
        pushed = -1;
        return k;
    }
    char c;
    for(;;) {
        if(!loop_wait(timeout_ms)) return NONE;
        const ssize_t n = read(STDIN_FILENO, &c, 1);
        if(n == 1) break;
        if(n == -1 && errno != EAGAIN && errno != EINTR) die("read");
    }
    if(c != '\x1b') return static_cast<unsigned char>(c);
    char b;
    if(!next_byte(b, kEscWaitMs)) return '\x1b';
    if(b == 'O') {
        if(!next_byte(b)) return '\x1b';
        switch(b) {
            case 'A': return ARROW_UP;
            case 'B': return ARROW_DOWN;
            case 'C': return ARROW_RIGHT;
            case 'D': return ARROW_LEFT;
            case 'H': return HOME;
            case 'F': return END;
            case 'P': return F1;
            case 'Q': return F2;
            case 'R': return F3;
            case 'S': return F4;
        }
        return NONE;
    }
    if(b != '[') {
        // legacy Alt-x arrives as ESC x. Esc-Esc and ESC + UTF-8 byte stay
        // "Esc, then the key", as before.
        if(want_mods && b != '\x1b' && static_cast<unsigned char>(b) < 0x80)
            return static_cast<unsigned char>(b) | MOD_ALT;
        pushed = static_cast<unsigned char>(b);
        return '\x1b';
    }

    int p[3] = {0, 0, 0};
    int np = 0;
    bool sub = false;
    // xterm/kitty modifier parameter (1 + bits: shift=1 alt=2 ctrl=4) -> MOD_*
    // bits; -1 for modifiers we don't model (super, hyper, meta)
    const auto mods_of = [](int m) -> int {
        const int bits = m > 1 ? m - 1 : 0;
        if(bits & 0x38) return -1;
        return ((bits & 1) ? MOD_SHIFT : 0) | ((bits & 2) ? MOD_ALT : 0) |
               ((bits & 4) ? MOD_CTRL : 0);
    };
    // base key + modifier parameter -> the canonical key (NONE if impossible)
    const auto with = [&](int base, int modparam, int extra = 0) -> int {
        const int m = mods_of(modparam);
        if(m < 0) return NONE;
        const int k = key_normalize(base, m | extra);
        return k < 0 ? NONE : k;
    };
    for(int i = 0; i < 16; ++i) {
        if(!next_byte(b)) return '\x1b';
        if(b >= '0' && b <= '9') {
            if(!sub && np < 3) p[np] = p[np] * 10 + (b - '0');
        } else if(b == ':') {
            sub = true;
        } else if(b == ';') {
            sub = false;
            ++np;
        } else if(b >= 0x40 && b <= 0x7E) {
            switch(b) {
                case 'A': return with(ARROW_UP, p[1]);  // CSI 1;5A
                case 'B': return with(ARROW_DOWN, p[1]);
                case 'C': return with(ARROW_RIGHT, p[1]);
                case 'D': return with(ARROW_LEFT, p[1]);
                case 'H': return with(HOME, p[1]);
                case 'F': return with(END, p[1]);
                case 'P': return with(F1, p[1]);
                case 'Q': return with(F2, p[1]);
                case 'R': return with(F3, p[1]);
                case 'S': return with(F4, p[1]);
                case 'Z': return with('\t', p[1], MOD_SHIFT);  // Shift-Tab
                case 'u':  // kitty / CSI-u: 97;5u
                    return p[0] > 0 && p[0] < 128 ? with(p[0], p[1]) : NONE;
                case '~':
                    switch(p[0]) {
                        case 1:
                        case 7: return with(HOME, p[1]);
                        case 3: return with(DELETE, p[1]);
                        case 4:
                        case 8: return with(END, p[1]);
                        case 5: return with(PAGE_UP, p[1]);
                        case 6: return with(PAGE_DOWN, p[1]);
                        case 11: return with(F1, p[1]);
                        case 12: return with(F2, p[1]);
                        case 13: return with(F3, p[1]);
                        case 14: return with(F4, p[1]);
                        case 15: return with(F5, p[1]);
                        case 17: return with(F6, p[1]);
                        case 18: return with(F7, p[1]);
                        case 19: return with(F8, p[1]);
                        case 20: return with(F9, p[1]);
                        case 21: return with(F10, p[1]);
                        case 23: return with(F11, p[1]);
                        case 24: return with(F12, p[1]);
                        case 27:  // modifyOtherKeys: 27;5;13~
                            return p[2] > 0 && p[2] < 128 ? with(p[2], p[1])
                                                          : NONE;
                        case 200: read_paste(); return PASTE;
                    }
                    break;
            }
            return NONE;
        }
    }
    return NONE;
}

}  // namespace

int editor_read_key(bool want_mods) {
    const int k = read_key(want_mods, -1);
    return want_mods ? k : legacy_key(k);
}

int editor_read_key_timeout(bool want_mods, int timeout_ms) {
    const int k = read_key(want_mods, timeout_ms);
    return want_mods ? k : legacy_key(k);
}

std::string editor_take_paste() { return std::exchange(g_paste, {}); }

namespace {
int get_cursor_position(int* rows, int* cols) {
    char buf[32];
    unsigned int i = 0;
    if(write(STDOUT_FILENO, "\x1b[6n", 4) != 4) return -1;
    while(i < sizeof(buf) - 1) {
        if(read(STDIN_FILENO, &buf[i], 1) != 1) break;
        if(buf[i] == 'R') break;
        i++;
    }
    buf[i] = '\0';
    if(buf[0] != '\x1b' || buf[1] != '[') return -1;
    if(sscanf(&buf[2], "%d;%d", rows, cols) != 2) return -1;
    return 0;
}
}  // namespace

int query_window_size(int* rows, int* cols) {
    winsize ws;
    if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) return -1;
    *rows = ws.ws_row;
    *cols = ws.ws_col;
    return 0;
}

int get_window_size(int* rows, int* cols) {
    winsize ws;
    if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) {
        if(write(STDOUT_FILENO, "\x1b[999C\x1b[999B", 12) != 12) return -1;
        return get_cursor_position(rows, cols);
    } else {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
        return 0;
    }
}

namespace {

static int decscursr(const CursorStyle& c) {
    if(c.shape == CursorShape::Default) return 0;
    const int steady = 2 * static_cast<int>(c.shape);
    return c.blink ? steady - 1 : steady;
}

static int cursor_style_for(EditorMode m) {
    switch(m) {
        case EditorMode::INSERT: return decscursr(opts.cursor_insert);
        case EditorMode::VISUAL: return decscursr(opts.cursor_visual);
        case EditorMode::REPLACE: return decscursr(opts.cursor_replace);
        default: return decscursr(opts.cursor_normal);
    }
}

static void set_cursor_style(int style) {
    static int current = -1;  // what the terminal has right now
    if(style == current) return;
    current = style;
    char buf[16];
    const int n = std::snprintf(buf, sizeof buf, "\x1b[%d q", style);
    if(n > 0 && write(STDOUT_FILENO, buf, static_cast<size_t>(n)) != n) return;
}

}  // namespace

void set_cursor_color(uint32_t rgb) {
    if(!g_caps.cursor_shapes) return;
    static uint32_t current = 0xFFFFFFFF;
    if(rgb == current) return;
    current = rgb;
    char buf[32];
    const int n =
        rgb == 0xFFFFFFFF
            ? std::snprintf(buf, sizeof buf, "\x1b]112\x1b\\")
            : std::snprintf(
                  buf, sizeof buf, "\x1b]12;#%06x\x1b\\", rgb & 0xFFFFFFFF);
    if(n > 0 && write(STDOUT_FILENO, buf, static_cast<size_t>(n)) != n) return;
}

void set_cursor_for_mode(EditorMode m) {
    if(g_caps.cursor_shapes) set_cursor_style(cursor_style_for(m));
}
