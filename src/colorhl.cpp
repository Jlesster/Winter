#include "colorhl.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "options.hpp"
#include "theme.hpp"
#include "virt.hpp"

namespace {
constexpr int kPrioColor = 7;  // over semantic (5)/refs (4), under search (10)

struct Rgba {
    int r, g, b, a;
};

bool is_hex(char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}
bool is_word(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}
int hexv(char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }

// s[i] == '#': #rgb #rgba #rrggbb #rrggbbaa. Returns bytes used, 0 = no match.
size_t parse_hash(std::string_view s, size_t i, Rgba& o) {
    if(i > 0 && (is_word(s[i - 1]) || s[i - 1] == '&')) return 0;
    size_t n = 0;
    while(i + 1 + n < s.size() && is_hex(s[i + 1 + n])) ++n;
    if(i + 1 + n < s.size() && is_word(s[i + 1 + n])) return 0;
    const char* p = s.data() + i + 1;
    if(n == 3 || n == 4) {
        o = {hexv(p[0]) * 17,
             hexv(p[1]) * 17,
             hexv(p[2]) * 17,
             n == 4 ? hexv(p[3]) * 17 : 255};
    } else if(n == 6 || n == 8) {
        const auto b = [&](size_t k) {
            return hexv(p[k]) * 16 + hexv(p[k + 1]);
        };
        o = {b(0), b(2), b(4), n == 8 ? b(6) : 255};
    } else {
        return 0;
    }
    return 1 + n;
}

// s[i] == '0': 0xRRGGBB, exactly six digits.
size_t parse_0x(std::string_view s, size_t i, Rgba& o) {
    if(i > 0 && is_word(s[i - 1])) return 0;
    if(i + 8 > s.size() || s[i + 1] != 'x') return 0;
    for(size_t k = 2; k < 8; ++k)
        if(!is_hex(s[i + k])) return 0;
    if(i + 8 < s.size() && is_word(s[i + 8])) return 0;
    const auto b = [&](size_t k) {
        return hexv(s[i + k]) * 16 + hexv(s[i + k + 1]);
    };
    o = {b(2), b(4), b(6), 255};
    return 8;
}

// s[i] == 'r': rgb(r,g,b) / rgba(r,g,b,a), integer channels, a in 0..1 or
// 0..255.
size_t parse_func(std::string_view s, size_t i, Rgba& o) {
    if(i > 0 && is_word(s[i - 1])) return 0;
    size_t p = i;
    if(s.substr(p, 5) == "rgba(") p += 5;
    else if(s.substr(p, 4) == "rgb(") p += 4;
    else return 0;
    double v[4] = {0, 0, 0, 1};
    int n = 0;
    while(n < 4) {
        while(p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
        size_t q = p;
        while(q < s.size() &&
              (std::isdigit(static_cast<unsigned char>(s[q])) || s[q] == '.'))
            ++q;
        if(q == p) return 0;
        v[n++] = std::stod(std::string(s.substr(p, q - p)));
        p = q;
        while(p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
        if(p < s.size() && s[p] == ',') {
            ++p;
            continue;
        }
        break;
    }
    if(n < 3 || p >= s.size() || s[p] != ')') return 0;
    for(int k = 0; k < 3; ++k)
        if(v[k] > 255) return 0;
    const double a = v[3] <= 1.0 ? v[3] * 255.0 : std::min(v[3], 255.0);
    o = {static_cast<int>(v[0]),
         static_cast<int>(v[1]),
         static_cast<int>(v[2]),
         static_cast<int>(a)};
    return p + 1 - i;
}

uint32_t blend(const Rgba& c, uint32_t bg) {
    const int br = (bg >> 16) & 255, bgc = (bg >> 8) & 255, bb = bg & 255;
    const auto mix = [&](int f, int b) {
        return (f * c.a + b * (255 - c.a)) / 255;
    };
    return static_cast<uint32_t>(mix(c.r, br) << 16 | mix(c.g, bgc) << 8 |
                                 mix(c.b, bb));
}

uint32_t contrast(uint32_t rgb) {
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    return (r * 299 + g * 587 + b * 114) / 1000 > 140 ? 0x000000u : 0xffffffu;
}

struct Key {
    uint64_t rev = ~0ull, theme = ~0ull;
    size_t lo = 0, hi = 0, spans = 0;
    bool on = false;
};
}  // namespace

void colorhl_refresh(Buffer& b, size_t lo, size_t hi) {
    static const NsId ns = deco_ns("colorhl");
    static std::unordered_map<uint64_t, Key> keys;
    Key& k = keys[b.id];

    const bool want = opts.colorhl && hi > lo;
    if(!want && !k.on) return;
    const uint64_t rev = b.pt.revision(), th = theme_rev();
    // a reload wipes every deco without bumping our key
    const bool wiped = k.spans > 0 && b.decos.empty();
    if(want && k.on && k.rev == rev && k.theme == th && k.lo == lo &&
       k.hi == hi && !wiped)
        return;

    b.sync_anchors();  // flush pending deco shifts BEFORE adding new spans
    k = {rev, th, lo, hi, 0, want};
    if(!want) {
        b.decos.clear_ns(ns);
        return;
    }
    const std::string text = b.pt.text(lo, hi - lo);
    uint32_t nbg = theme_ui("ui.normal", Style{}).bg;
    if(nbg == 0xFFFFFFFF) nbg = 0x1e1e2e;

    std::vector<SpanDeco> spans;
    for(size_t i = 0; i < text.size();) {
        Rgba c{};
        size_t n = 0;
        if(text[i] == '#') n = parse_hash(text, i, c);
        else if(text[i] == '0') n = parse_0x(text, i, c);
        else if(text[i] == 'r') n = parse_func(text, i, c);
        if(n == 0) {
            ++i;
            continue;
        }
        const uint32_t col = blend(c, nbg);
        SpanDeco sd{};
        sd.start = lo + i;
        sd.end = lo + i + n;
        sd.ns = ns;
        sd.prio = kPrioColor;
        sd.st = Style{.fg = contrast(col), .bg = col};
        spans.push_back(sd);
        i += n;
    }
    k.spans = spans.size();
    b.decos.replace_ns_spans(ns, std::move(spans));
}

