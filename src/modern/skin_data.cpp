#include "modern/skin_data.h"
#include "modern/parts.h"
#include "modern/script_object.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>

namespace wsz::modern {

static void hoist_containers(XmlNode& node); // below

namespace {

constexpr int max_include_depth = 32;

bool parse_rgb(const std::string& s, COLORREF& out) {
    // SkinParser::parseColor: "#rrggbb" too (swscanf "#%02x%02x%02x": three hex pairs, the rest ignored)
    if (!s.empty() && s[0] == '#') {
        int v[3];
        for (int i = 0; i < 3; ++i) {
            const std::string h = s.substr(1 + 2 * i, 2);
            if (h.empty() || !std::isxdigit((unsigned char)h[0])) return false;
            v[i] = int(std::strtol(h.c_str(), nullptr, 16)); // a lone or partial pair: as %02x, what parses
        }
        out = RGB(v[0], v[1], v[2]);
        return true;
    }
    const auto parts = split(s, ',');
    if (parts.size() < 3) return false;
    // swscanf "%d,%d,%d": the first three numbers, whatever follows (EI_V2's "0,0,0," is black)
    for (size_t i = 0; i < 3; ++i) {
        const std::string t = trim(parts[i]);
        if (t.empty() || !(std::isdigit((unsigned char)t[0]) || t[0] == '-')) return false;
    }
    // RGB(r, g, b) casts each to a byte: 256 is 0 (Manutd's "256,256,256" list background is black), -1 is 255
    auto c = [](const std::string& v) { return parse_int(v) & 0xFF; };
    out = RGB(c(parts[0]), c(parts[1]), c(parts[2]));
    return true;
}

// Wasabi's $solid generator (imgldr/imggen/solid.cpp): w x h (0 or missing: 1) of color= (SkinParser::parseColor:
// "r,g,b", "#rrggbb", white, black; else magenta) with alpha= (& 0xFF), premultiplied with >> 8 as Wasabi's.
// The parameters go into the image path, so equal bitmaps share one image.
std::string solid_key(const XmlNode& c) {
    int w = c.get_int("w", 1), h = c.get_int("h", 1);
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    const std::string cs = trim(c.get("color"));
    COLORREF col = RGB(255, 0, 255);
    if (iequals(cs, "white")) col = RGB(255, 255, 255);
    else if (iequals(cs, "black")) col = RGB(0, 0, 0);
    else parse_rgb(cs, col);
    const int a = c.get_int("alpha", 255) & 0xFF;
    return "$solid#" + std::to_string(w) + "," + std::to_string(h) + "," + std::to_string(col) + "," + std::to_string(a);
}

Bitmap solid_image(const std::string& key) {
    const auto p = split(key.substr(7), ',');
    Bitmap b;
    if (p.size() != 4) return b;
    const int w = parse_int(p[0]), h = parse_int(p[1]);
    if (w <= 0 || h <= 0 || int64_t(w) * h > (1 << 26)) return b;
    const COLORREF col = COLORREF(std::stoul(p[2]));
    const uint32_t a = uint32_t(parse_int(p[3]));
    uint32_t r = GetRValue(col), g = GetGValue(col), bl = GetBValue(col);
    if (a != 255) {
        r = (r * a) >> 8;
        g = (g * a) >> 8;
        bl = (bl * a) >> 8;
    }
    b.w = w;
    b.h = h;
    b.px.assign(size_t(w) * h, (a << 24) | (r << 16) | (g << 8) | bl);
    return b;
}

// Wasabi's $polygon generator (imgldr/imggen/poly.cpp, Draw::drawPointList): w x h (0 or missing: 1) of
// bgcolor= (SkinParser::parseColor) with bgalpha= (default 0), then each "x,y;x,y;...=r,g,b[,a]" of points=
// ("|"-separated; a coordinate with a "." is a fraction of w / h) filled as a convex polygon in that color
// (parseColorAlpha: "r,g,b[,a]" / "#rrggbb[aa]", white, black, else magenta; none: opaque white).
std::string polygon_key(const XmlNode& c) {
    int w = c.get_int("w", 1), h = c.get_int("h", 1);
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    COLORREF bg = 0;
    if (const std::string bs = trim(c.get("bgcolor")); !bs.empty()) {
        bg = RGB(255, 0, 255);
        if (iequals(bs, "white")) bg = RGB(255, 255, 255);
        else if (iequals(bs, "black")) bg = RGB(0, 0, 0);
        else parse_rgb(bs, bg);
    }
    const int a = c.get_int("bgalpha", 0) & 0xFF;
    return "$polygon#" + std::to_string(w) + "," + std::to_string(h) + "," + std::to_string(bg) + "," + std::to_string(a) + "#" +
           c.get("points");
}

namespace {

uint32_t premultiplied(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (a != 255) {
        r = (r * a) >> 8;
        g = (g * a) >> 8;
        b = (b * a) >> 8;
    }
    return (a << 24) | (r << 16) | (g << 8) | b;
}

// Abrash's convex polygon fill, as Wasabi's: per scan line from the top vertex down to (not including) the
// bottom one, the first pixel not left of the left edge up to the last one left of the right edge.
void fill_convex(Bitmap& b, const std::vector<POINT>& pts, uint32_t color) {
    if (pts.empty()) return;
    int top = pts[0].y, bottom = pts[0].y;
    for (const POINT& p : pts) {
        top = std::min<int>(top, p.y);
        bottom = std::max<int>(bottom, p.y);
    }
    auto ceil_div = [](int64_t n, int64_t d) { return n >= 0 ? (n + d - 1) / d : -((-n) / d); };
    for (int y = std::max(top, 0); y < std::min(bottom, b.h); ++y) {
        int64_t lo = INT64_MAX, hi = INT64_MIN;
        for (size_t i = 0; i < pts.size(); ++i) {
            POINT p = pts[i], q = pts[(i + 1) % pts.size()];
            if (p.y == q.y) continue;
            if (p.y > q.y) std::swap(p, q);
            if (y < p.y || y >= q.y) continue;
            const int64_t x = ceil_div(int64_t(p.x) * (q.y - p.y) + int64_t(y - p.y) * (q.x - p.x), q.y - p.y);
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
        if (lo == INT64_MAX) continue;
        const int64_t x0 = std::max<int64_t>(lo, 0), x1 = std::min<int64_t>(hi - 1, b.w - 1);
        for (int64_t x = x0; x <= x1; ++x) b.px[size_t(y) * b.w + size_t(x)] = color;
    }
}

} // namespace

// Wasabi's $gradient generator (imgldr/imggen/grad.cpp): w x h (0 or missing: 1) of Gradient::renderGradient with
// gradient_x1..y2 (WTOF: missing ones 0), points=, mode= and antialias=; then, as every generated image, the
// bitmap's gammagroup (ApplySkinFilters). Magic_Snow_Globe's "flock" snowflakes.
std::string gradient_key(const XmlNode& c) {
    int w = c.get_int("w", 1), h = c.get_int("h", 1);
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    const char sep = '\x1f';
    return "$gradient#" + std::to_string(w) + "," + std::to_string(h) + "," + std::to_string(c.get_int("antialias")) + "#" +
           c.get("gradient_x1") + sep + c.get("gradient_y1") + sep + c.get("gradient_x2") + sep + c.get("gradient_y2") + sep +
           c.get("mode") + sep + c.get("points");
}

// The points' colors through the color theme without a group (GradientPoint's FilteredColor: the generator sets
// no gammagroup on them), before the bitmap's own.
Bitmap gradient_image(const std::string& key, const std::function<COLORREF(COLORREF)>& filter) {
    Bitmap b;
    const size_t sep = key.find('#', 10);
    if (sep == std::string::npos) return b;
    const auto p = split(key.substr(10, sep - 10), ',');
    if (p.size() != 3) return b;
    const int w = parse_int(p[0]), h = parse_int(p[1]);
    if (w <= 0 || h <= 0 || int64_t(w) * h > (1 << 26)) return b;
    std::vector<std::string> f;
    for (size_t i = sep + 1;;) {
        const size_t e = key.find('\x1f', i);
        f.push_back(key.substr(i, e == std::string::npos ? std::string::npos : e - i));
        if (e == std::string::npos || f.size() == 6) break;
        i = e + 1;
    }
    if (f.size() != 6) return b;
    std::vector<GradientPoint> pts = parse_gradient_points(f[5]);
    std::stable_sort(pts.begin(), pts.end(), [](const GradientPoint& x, const GradientPoint& y) { return x.pos < y.pos; });
    for (GradientPoint& pt : pts) {
        const COLORREF c = filter(RGB((pt.argb >> 16) & 0xff, (pt.argb >> 8) & 0xff, pt.argb & 0xff));
        pt.argb = (pt.argb & 0xff000000u) | (uint32_t(GetRValue(c)) << 16) | (uint32_t(GetGValue(c)) << 8) | GetBValue(c);
    }
    auto num = [](const std::string& s) { return float(atof(s.c_str())); };
    b.w = w;
    b.h = h;
    b.px = render_gradient(w, h, pts, num(f[0]), num(f[1]), num(f[2]), num(f[3]), trim(f[4]), parse_int(p[2]) != 0);
    return b;
}

Bitmap polygon_image(const std::string& key) {
    Bitmap b;
    const size_t sep = key.find('#', 9);
    if (sep == std::string::npos) return b;
    const auto p = split(key.substr(9, sep - 9), ',');
    if (p.size() != 4) return b;
    const int w = parse_int(p[0]), h = parse_int(p[1]);
    if (w <= 0 || h <= 0 || int64_t(w) * h > (1 << 26)) return b;
    const COLORREF bg = COLORREF(std::stoul(p[2]));
    b.w = w;
    b.h = h;
    b.px.assign(size_t(w) * h, premultiplied(GetRValue(bg), GetGValue(bg), GetBValue(bg), uint32_t(parse_int(p[3]))));
    const std::string points = key.substr(sep + 1);
    if (trim(points).empty()) return b;
    for (const std::string& poly : split(points, '|')) {
        const size_t eq = poly.find('=');
        const std::string cs = trim(eq == std::string::npos ? std::string("255,255,255,255") : poly.substr(eq + 1));
        uint32_t color = premultiplied(255, 0, 255, 255);
        if (iequals(cs, "white")) color = 0xFFFFFFFF;
        else if (iequals(cs, "black") || cs.empty()) color = 0xFF000000;
        else if (cs.find(',') != std::string::npos) {
            int r = 0, g = 0, bl = 0, a = 255;
            if (sscanf_s(cs.c_str(), "%d,%d,%d,%d", &r, &g, &bl, &a) >= 3) color = premultiplied(r & 0xFF, g & 0xFF, bl & 0xFF, a & 0xFF);
        } else if (cs[0] == '#') {
            unsigned r = 0, g = 0, bl = 0, a = 255;
            if (sscanf_s(cs.c_str(), "#%02x%02x%02x%02x", &r, &g, &bl, &a) >= 3) color = premultiplied(r & 0xFF, g & 0xFF, bl & 0xFF, a & 0xFF);
        }
        std::vector<POINT> pts;
        for (const std::string& pt : split(eq == std::string::npos ? poly : poly.substr(0, eq), ';')) {
            if (pts.size() >= 32) break;
            const auto xy = split(pt, ',');
            auto coord = [](const std::string& s, int size) {
                return s.find('.') != std::string::npos ? int(std::floor(std::atof(s.c_str()) * size + .5f)) : std::atoi(s.c_str());
            };
            pts.push_back({coord(xy.size() > 0 ? xy[0] : "0", w), coord(xy.size() > 1 ? xy[1] : "0", h)});
        }
        fill_convex(b, pts, color);
    }
    return b;
}

// Multiplier for a theme value (-4095..4095): 1.0 at 0, ~2.0 at 4095, 0 at -4095.
int gamma_mul(int v) { return 65535 + v * 16; } // as Winamp's

void apply_gamma(Bitmap& b, const GammaGroup& g) {
    if (!g.r && !g.g && !g.b && !g.gray && !g.boost) return;
    const int rm = gamma_mul(g.r), gm = gamma_mul(g.g), bm = gamma_mul(g.b);
    for (auto& p : b.px) {
        const int a = int(p >> 24);
        int r = (p >> 16) & 0xFF, gg = (p >> 8) & 0xFF, bb = p & 0xFF;
        if (g.gray == 1 || g.gray == 2) { // other values (AS_Fx21_EVO's gray="3") none, as Winamp's GammaFilter
            const int c = g.gray == 2 ? (r + gg + bb) / 3 : std::max({r, gg, bb});
            r = gg = bb = c;
        }
        if (g.boost) {
            r = (r >> 1) + (a >> 1);
            gg = (gg >> 1) + (a >> 1);
            bb = (bb >> 1) + (a >> 1);
        }
        // on premultiplied pixels and clamped at 255, not at alpha, as Winamp's filter: brightened
        // semi-transparent pixels (glows) add light
        r = std::clamp(int((int64_t(r) * rm) >> 16), 0, 255);
        gg = std::clamp(int((int64_t(gg) * gm) >> 16), 0, 255);
        bb = std::clamp(int((int64_t(bb) * bm) >> 16), 0, 255);
        p = (uint32_t(a) << 24) | (uint32_t(r) << 16) | (uint32_t(gg) << 8) | uint32_t(bb);
    }
}

} // namespace

std::unique_ptr<SkinData> SkinData::load(const std::wstring& path) {
    std::unique_ptr<SkinData> s = load_archive(path);
    s->m_system = system();
    return s;
}

const SkinData* SkinData::system() {
    static const std::unique_ptr<SkinData> sys = []() -> std::unique_ptr<SkinData> {
        const std::wstring path = parts_path();
        if (path.empty()) return nullptr;
        try {
            std::unique_ptr<SkinData> s = load_archive(path);
            for (auto& [id, f] : s->m_fonts) f.system = true;
            return s;
        } catch (const std::exception&) {
            return nullptr;
        }
    }();
    return sys.get();
}

const std::vector<uint8_t>* SkinData::font_file(const FontDef& d) const {
    if (d.system) return m_system ? m_system->file(d.file) : file(d.file);
    return file(d.file);
}

std::unique_ptr<SkinData> SkinData::load_archive(const std::wstring& path) {
    std::unique_ptr<SkinData> s(new SkinData());
    s->m_archive = Archive::load(path);
    {
        std::wstring n = path;
        while (!n.empty() && (n.back() == L'\\' || n.back() == L'/')) n.pop_back();
        const size_t slash = n.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            s->m_skins_dir = n.substr(0, slash + 1);
            n = n.substr(slash + 1);
        }
        const size_t dot = n.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) {
            const std::wstring ext = n.substr(dot);
            if (_wcsicmp(ext.c_str(), L".wal") == 0 || _wcsicmp(ext.c_str(), L".zip") == 0) n = n.substr(0, dot);
        }
        s->m_file_name = n;
    }
    const auto* xml = s->m_archive->find("skin.xml");
    if (!xml) throw std::runtime_error("skin.xml not found");
    s->m_doc = parse_xml(*xml, "");
    {
        const XmlNode* root = s->m_doc.get();
        if (root->tag != "winampabstractionlayer" && root->tag != "wasabixml")
            for (const auto& c : root->children)
                if (c->tag == "winampabstractionlayer" || c->tag == "wasabixml") root = c.get();
        s->m_format_version = atof(root->get("version").c_str());
    }
    s->expand(*s->m_doc, 0);
    hoist_containers(*s->m_doc);
    { // gen_ff's custom variables (getCustomVar): @HAVE_LIBRARY@ is 1 with the Media Library installed, as our
      // library stand-in always is
        auto subst = [](auto&& self, XmlNode& n) -> void {
            for (auto& [k, v] : n.attrs)
                for (size_t p; (p = to_lower(v).find("@have_library@")) != std::string::npos;) v.replace(p, 14, "1");
            for (auto& c : n.children) self(self, *c);
        };
        subst(subst, *s->m_doc);
    }
    s->collect(*s->m_doc, true);
    { // document order: each element's start and end (after its descendants), for groupdef_before
        size_t n = 0;
        auto number = [&](auto&& self, const XmlNode& node) -> void {
            const size_t start = n++;
            for (const auto& ch : node.children) self(self, *ch);
            s->m_doc_pos[&node] = {start, n++};
            if (node.tag == "groupdef" && !node.get("id").empty()) s->m_groupdef_history[to_lower(node.get("id"))].push_back({start, &node});
        };
        number(number, *s->m_doc);
        for (auto& [id, defs] : s->m_groupdef_history) std::sort(defs.begin(), defs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    // GammaMgr::loadDefault: the set saved for the skin, else "Default" (GammaManagerAPI::setGammaSet: by name,
    // any case), else the first
    if (!s->m_gamma_sets.empty()) {
        s->m_gamma = s->m_gamma_sets.front().id;
        for (const auto& g : s->m_gamma_sets)
            if (iequals(g.id, "Default")) {
                s->m_gamma = g.id;
                break;
            }
    }
    return s;
}

void SkinData::warn(std::string w) {
    if (m_warnings.size() < 500) m_warnings.push_back(std::move(w));
}

std::string SkinData::substitute(const std::string& s) const {
    if (s.find('@') == std::string::npos) return s;
    std::string out = s;
    auto rep = [&](const char* from, const char* to) {
        for (size_t p; (p = out.find(from)) != std::string::npos;) out.replace(p, strlen(from), to);
    };
    // Winamp 5 leaves @DEFAULTSKINPATH@ as it is (varmgr.cpp): a folder name Windows cancels with a following ".."
    // (Braun_CC_50's "@DEFAULTSKINPATH@/../about/about_fg.jpg" is its own about/about_fg.jpg); else a file name
    // that isn't there, for which Winamp falls back to its default skin
    for (const char* dotdot : {"@DEFAULTSKINPATH@/../", "@DEFAULTSKINPATH@\\..\\", "@DEFAULTSKINPATH@/..\\", "@DEFAULTSKINPATH@\\../"})
        rep(dotdot, "");
    rep("@DEFAULTSKINPATH@", "@default/");
    return out;
}

const std::vector<uint8_t>* SkinData::raw(const std::string& path) const {
    if (path.compare(0, 9, "@default/") == 0) return nullptr; // Winamp's default skin
    if (path.compare(0, 7, "@skins/") == 0) {
        // another skin's file (@SKINSPATH@): that skin as Winamp's skins folder has it, a folder of its name, else
        // a .wal / .zip of it (spaces as underscores too, as our test skins are named)
        const size_t slash = path.find('/', 7);
        if (slash == std::string::npos || m_skins_dir.empty()) return nullptr;
        const std::string name = path.substr(7, slash - 7);
        auto it = m_other_skins.find(name);
        if (it == m_other_skins.end()) {
            std::unique_ptr<Archive> a;
            std::string under = name;
            std::replace(under.begin(), under.end(), ' ', '_');
            for (const std::string& n : {name, name + ".wal", under + ".wal", name + ".zip", under + ".zip"}) {
                try {
                    a = Archive::load(m_skins_dir + widen(n));
                    break;
                } catch (const std::exception&) {
                }
            }
            it = m_other_skins.emplace(name, std::move(a)).first;
        }
        return it->second ? it->second->find(path.substr(slash + 1)) : nullptr;
    }
    return m_archive->find(path);
}

std::string SkinData::resolve(const std::string& file, const std::string& dir) const {
    const bool in_default = dir.compare(0, 9, "@default/") == 0;
    std::string f = substitute(file);
    // @SKINSPATH@ is Winamp's skins folder (varmgr.cpp): "@SKINSPATH@\\Big Bento\\scripts\\notifier.maki" is a file of the
    // skin installed as "Big Bento" (Big Bento's notifier.xml; Defix - Yukon 080 borrows it). This skin's own name
    // (its file's, underscores as spaces) is its own root.
    if (f.compare(0, 11, "@SKINSPATH@") == 0) {
        std::string rest = f.substr(11);
        while (!rest.empty() && (rest.front() == '\\' || rest.front() == '/')) rest.erase(0, 1);
        const size_t sep = rest.find_first_of("\\/");
        if (sep != std::string::npos) {
            auto key = [](std::string n) {
                n = to_lower(trim(n));
                std::replace(n.begin(), n.end(), '_', ' ');
                return n;
            };
            const std::string name = rest.substr(0, sep), inner = normalize_path(rest.substr(sep + 1));
            if (key(name) == key(narrow(m_file_name))) return inner;
            return "@skins/" + key(name) + "/" + inner;
        }
    }
    {
        // @SKINPATH@ is the skin the XML belongs to.
        const std::string root = in_default ? "@default/" : "/";
        for (size_t p; (p = f.find("@SKINPATH@")) != std::string::npos;) f.replace(p, 10, root);
    }
    // Older skins reach the default skin as "../default/..." (Winamp's skins folder layout).
    const std::string lf = to_lower(f);
    for (const char* pre : {"../default/", "..\\default\\", "..default/"})
        if (lf.compare(0, strlen(pre), pre) == 0) f = "@default/" + f.substr(strlen(pre));
    if (f.compare(0, 9, "@default/") == 0) return "@default/" + normalize_path(f.substr(9));
    if (!dir.empty()) {
        if (in_default) {
            const std::string p = "@default/" + join_path(dir.substr(9), f);
            if (raw(p)) return p;
            return "@default/" + normalize_path(f);
        }
        const std::string p = join_path(dir, f);
        if (m_archive->exists(p)) return p;
    }
    return normalize_path(f);
}

const std::vector<uint8_t>* SkinData::file(const std::string& path, const std::string& dir) const {
    return raw(resolve(path, dir));
}

// Wasabi's static skin parse (SkinParser::_onXmlStartElement / _onXmlEndElement): inside a container, a <container>
// tag is ignored and its layouts are the outer container's (Fiery_Gear's "equaliser"), but its end tag ends the
// outer one (inContainer = 0, curContainer = NULL). A later <container> still inside it is a container of its own,
// a later <layout> belongs to none. Vodafone_Zoozoo's main container includes xml/windows.xml: its first container
// (MLibrary) adds to main, the others (eq, pledit...) are windows. Those are moved out after the outer one here.
// A dynamic container is only recorded (instantiated as written): left as it is.
static void hoist_containers(XmlNode& node) {
    for (size_t i = 0; i < node.children.size(); ++i) {
        XmlNode& c = *node.children[i];
        if (c.tag == "groupdef") continue;
        if (c.tag != "container") {
            hoist_containers(c);
            continue;
        }
        if (c.get("dynamic") == "1") continue;
        std::vector<std::unique_ptr<XmlNode>> out;
        bool ended = false;
        for (size_t k = 0; k < c.children.size();) {
            const std::string& t = c.children[k]->tag;
            if (ended && t == "container") {
                out.push_back(std::move(c.children[k]));
                c.children.erase(c.children.begin() + k);
                continue;
            }
            if (ended && t == "layout") {
                c.children.erase(c.children.begin() + k);
                continue;
            }
            if (t == "container") ended = true;
            ++k;
        }
        for (size_t k = 0; k < out.size(); ++k) node.children.insert(node.children.begin() + i + 1 + k, std::move(out[k]));
    }
}

void SkinData::expand(XmlNode& node, int depth) {
    for (size_t i = 0; i < node.children.size(); ++i) {
        XmlNode& c = *node.children[i];
        if (c.tag != "include") {
            expand(c, depth);
            continue;
        }
        const std::string f = c.get("file");
        std::vector<std::unique_ptr<XmlNode>> repl;
        std::string path = resolve(f, c.dir);
        // XMLAutoInclude: a relative include is only the including file's folder's (no fall-back to the skin's
        // root, as for bitmaps): Braun_CC_42's xml/player-normal.xml including "xml/eq.xml" (xml/xml/eq.xml) gets
        // nothing, so its main container doesn't take the equalizer's layout
        if (!c.dir.empty() && c.dir.compare(0, 9, "@default/") != 0 && f.find('@') == std::string::npos &&
            path != join_path(c.dir, f))
            path.clear();
        // A file of Winamp's (a path with @WINAMPPATH@, @COLORTHEMESPATH@...: its default skin, color themes)
        // isn't available; one in a Winamp plugin's folder (e.g. cPro's @COLORTHEMESPATH@/../../Plugins/
        // classicPro/engine/load.xml) is that plugin's skin part: a gap.
        std::string lf = to_lower(f);
        std::replace(lf.begin(), lf.end(), '\\', '/');
        const size_t plug = f.find('@') != std::string::npos ? lf.find("plugins/") : std::string::npos;
        if (plug != std::string::npos) {
            const std::string rest = f.substr(plug + 8);
            const std::string name = rest.substr(0, rest.find_first_of("/\\"));
            if (!name.empty()) m_gaps.insert("plugin: " + name);
        } else if (path.find('@') != std::string::npos) {
        } else if (depth >= max_include_depth) {
            warn("include nesting too deep: " + f);
        } else {
            if (const auto* data = raw(path)) {
                auto doc = parse_xml(*data, dir_of(path));
                expand(*doc, depth + 1);
                repl = std::move(doc->children);
            } else {
                warn("missing include: " + f);
            }
        }
        node.children.erase(node.children.begin() + i);
        for (size_t k = 0; k < repl.size(); ++k) node.children.insert(node.children.begin() + i + k, std::move(repl[k]));
        i += repl.size();
        --i;
    }
}

namespace {
// Winamp's system element aliases (Plugins/freeform/xml/wasabi/xml/system-element-aliases.xml, always
// loaded): a skin's <bitmap>/<color> with an old id is stored under the new one (skinelem.cpp), so e.g.
// a skin's studio.list.text replaces Winamp's wasabi.list.text.
const std::pair<const char*, const char*> g_system_aliases[] = {
    {"studio.basetexture", "wasabi.basetexture"},
    {"component.basetexture", "wasabi.frame.basetexture"}, // xml/xui/standardframe/standardframe-elements.xml
    {"studio.framewnd.verticaldivider", "wasabi.framewnd.verticaldivider"},
    {"studio.framewnd.verticalgrabber", "wasabi.framewnd.verticalgrabber"},
    {"studio.framewnd.horizontaldivider", "wasabi.framewnd.horizontaldivider"},
    {"studio.framewnd.horizontalgrabber", "wasabi.framewnd.horizontalgrabber"},
    {"studio.framewnd.windowshade", "wasabi.framewnd.windowshade"},
    {"studio.list.background", "wasabi.list.background"},
    {"sutdio.list.background", "wasabi.list.background"},
    {"studio.tree.background", "wasabi.tree.background"},
    {"studio.tree.tab.closed", "wasabi.tree.tab.closed"},
    {"studio.tree.tab.open", "wasabi.tree.tab.open"},
    {"studio.tree.link.top.bottom", "wasabi.tree.link.top.bottom"},
    {"studio.tree.link.top.right", "wasabi.tree.link.top.right"},
    {"studio.tree.link.top.rightbottom", "wasabi.tree.link.top.rightbottom"},
    {"studio.tree.link.tab.top.bottom", "wasabi.tree.link.tab.top.bottom"},
    {"studio.tree.link.tab.top.right", "wasabi.tree.link.tab.top.right"},
    {"studio.tree.link.tab.top.rightbottom", "wasabi.tree.link.tab.top.rightbottom"},
    {"studio.scrollbar.horizontal.left", "wasabi.scrollbar.horizontal.left"},
    {"studio.scrollbar.horizontal.left.hilite", "wasabi.scrollbar.horizontal.left.hover"},
    {"studio.scrollbar.horizontal.left.pressed", "wasabi.scrollbar.horizontal.left.pressed"},
    {"studio.scrollbar.horizontal.right", "wasabi.scrollbar.horizontal.right"},
    {"studio.scrollbar.horizontal.right.hilite", "wasabi.scrollbar.horizontal.right.hover"},
    {"studio.scrollbar.horizontal.right.pressed", "wasabi.scrollbar.horizontal.right.pressed"},
    {"studio.scrollbar.horizontal.button", "wasabi.scrollbar.horizontal.button"},
    {"studio.scrollbar.horizontal.button.hilite", "wasabi.scrollbar.horizontal.button.hover"},
    {"studio.scrollbar.horizontal.button.pressed", "wasabi.scrollbar.horizontal.button.pressed"},
    {"studio.scrollbar.vertical.left", "wasabi.scrollbar.vertical.left"},
    {"studio.scrollbar.vertical.left.hilite", "wasabi.scrollbar.vertical.left.hover"},
    {"studio.scrollbar.vertical.left.pressed", "wasabi.scrollbar.vertical.left.pressed"},
    {"studio.scrollbar.vertical.right", "wasabi.scrollbar.vertical.right"},
    {"studio.scrollbar.vertical.right.hilite", "wasabi.scrollbar.vertical.right.hover"},
    {"studio.scrollbar.vertical.right.pressed", "wasabi.scrollbar.vertical.right.pressed"},
    {"studio.scrollbar.vertical.button", "wasabi.scrollbar.vertical.button"},
    {"studio.scrollbar.vertical.button.hilite", "wasabi.scrollbar.vertical.button.hover"},
    {"studio.scrollbar.vertical.button.pressed", "wasabi.scrollbar.vertical.button.pressed"},
    {"studio.label.upperleft", "wasabi.label.top.left"},
    {"studio.label.top", "wasabi.label.top"},
    {"studio.label.upperright", "wasabi.label.top.right"},
    {"studio.label.left", "wasabi.label.left"},
    {"studio.label.middle", "wasabi.label.middle"},
    {"studio.label.right", "wasabi.label.right"},
    {"studio.label.lowerleft", "wasabi.label.bottom.left"},
    {"studio.label.bottom", "wasabi.label.bottom"},
    {"studio.label.lowerright", "wasabi.label.bottom.right"},
    {"studio.button.upperleft", "wasabi.button.top.left"},
    {"studio.button.top", "wasabi.button.top"},
    {"studio.button.upperright", "wasabi.button.top.right"},
    {"studio.button.left", "wasabi.button.left"},
    {"studio.button.middle", "wasabi.button.middle"},
    {"studio.button.right", "wasabi.button.right"},
    {"studio.button.lowerleft", "wasabi.button.bottom.left"},
    {"studio.button.bottom", "wasabi.button.bottom"},
    {"studio.button.lowerright", "wasabi.button.bottom.right"},
    {"studio.button.pressed.upperleft", "wasabi.button.pressed.top.left"},
    {"studio.button.pressed.top", "wasabi.button.pressed.top"},
    {"studio.button.pressed.upperright", "wasabi.button.pressed.top.right"},
    {"studio.button.pressed.left", "wasabi.button.pressed.left"},
    {"studio.button.pressed.middle", "wasabi.button.pressed.middle"},
    {"studio.button.pressed.right", "wasabi.button.pressed.right"},
    {"studio.button.pressed.lowerleft", "wasabi.button.pressed.bottom.left"},
    {"studio.button.pressed.bottom", "wasabi.button.pressed.bottom"},
    {"studio.button.pressed.lowerright", "wasabi.button.pressed.bottom.right"},
    {"studio.button.checkmark", "wasabi.popup.menu.check"},
    {"studio.popup.submenuicon", "wasabi.popup.menu.submenu"},
    {"studio.popup.seperator", "wasabi.popup.menu.seperator"},
    {"studio.popup.background", "wasabi.popup.menu.background"},
    {"studio.popup.border.topleft", "wasabi.popup.menu.border.topleft"},
    {"studio.popup.border.top", "wasabi.popup.menu.border.top"},
    {"studio.popup.border.topright", "wasabi.popup.menu.border.topright"},
    {"studio.popup.border.left", "wasabi.popup.menu.border.left"},
    {"studio.popup.border.right", "wasabi.popup.menu.border.right"},
    {"studio.popup.border.bottomleft", "wasabi.popup.menu.border.bottomleft"},
    {"studio.popup.border.bottom", "wasabi.popup.menu.border.bottom"},
    {"studio.popup.border.bottomright", "wasabi.popup.menu.border.bottomright"},
    {"studio.popup.selection.left", "wasabi.popup.menu.selection.left"},
    {"studio.popup.selection.right", "wasabi.popup.menu.selection.right"},
    {"studio.popup.selection.center", "wasabi.popup.menu.selection.center"},
    {"studio.seekbar.left", "wasabi.slider.horizontal.left"},
    {"studio.seekbar.middle", "wasabi.slider.horizontal.middle"},
    {"studio.seekbar.right", "wasabi.slider.horizontal.right"},
    {"studio.seekbar.top", "wasabi.slider.vertical.top"},
    {"studio.seekbar.middle", "wasabi.slider.horizontal.middle"},
    {"studio.seekbar.bottom", "wasabi.slider.vertical.bottom"},
    {"studio.seekbar.button.nonpressed", "wasabi.slider.horizontal.button"},
    {"studio.seekbar.button.pressed", "wasabi.slider.horizontal.button.pressed"},
    {"studio.tree.text", "wasabi.tree.text"},
    {"studio.tree.selected", "wasabi.tree.selected"},
    {"studio.tree.hiliteddrop", "wasabi.tree.hiliteddrop"},
    {"studio.list.text", "wasabi.list.text"},
    {"studio.list.item.selected", "wasabi.list.item.selected"},
    {"studio.list.item.focused", "wasabi.list.item.focused"},
    {"studio.list.column.background", "wasabi.list.column.background"},
    {"studio.list.column.text", "wasabi.list.column.text"},
    {"studio.list.item.selected.fg", "wasabi.list.item.selected.fg"},
    {"studio.list.column.separator", "wasabi.list.column.separator"},
    {"common.itemlist.outline.current", "wasabi.itemlist.outline.current"},
    {"common.itemlist.outline.focus", "wasabi.itemlist.outline.focus"},
    {"common.itemlist.selborder", "wasabi.itemlist.selborder"},
    {"studio.msgbox.background", "wasabi.msgbox.background"},
    {"studio.textbar.text", "wasabi.textbar.text"},
    {"studio.textbar.background", "wasabi.textbar.background"},
    {"studio.button.text", "wasabi.button.text"},
    {"studio.button.hilitetext", "wasabi.button.hilitetext"},
    {"studio.button.dimmedtext", "wasabi.button.dimmedtext"},
    {"studio.popup.text", "wasabi.popup.text"},
    {"studio.popup.hilitetext", "wasabi.popup.hilitetext"},
    {"studio.popup.dimmedtext", "wasabi.popup.dimmedtext"},
    {"studio.component.title.foreground", "wasabi.component.title.foreground"},
    {"studio.component.title.border", "wasabi.component.title.border"},
    {"common.labelwnd.foreground", "wasabi.labelwnd.foreground"},
    {"common.labelwnd.background", "wasabi.labelwnd.background"},
};

const char* system_alias(const std::string& id) {
    for (const auto& [from, to] : g_system_aliases)
        if (id == from) return to;
    return nullptr;
}
} // namespace

void SkinData::read_groupdef(const XmlNode& c) {
    const std::string id = to_lower(c.get("id"));
    if (!id.empty()) m_groupdefs[id] = &c;
    if (!c.get("windowtype").empty()) m_typed_groupdefs.push_back(&c);
    const std::string xui = to_lower(c.get("xuitag"));
    if (!xui.empty() && !id.empty()) m_xuitags[xui] = id;
    // groupdefs may carry their own <elements>
    for (const auto& g : c.children)
        if (g->tag == "elements") read_elements(*g);
}

void SkinData::read_elements(const XmlNode& elements) {
    for (const auto& cp : elements.children) {
        const XmlNode& c = *cp;
        std::string id = to_lower(c.get("id"));
        // As Wasabi (SkinElementsMgr): a bitmap or color defined under an alias id defines the alias' target
        // (the alias stays): studio.BaseTexture with 15_June's gammagroup after its alias to wasabi.frame.basetexture.
        if (c.tag == "bitmap" || c.tag == "color")
            if (auto a = m_aliases.find(id); a != m_aliases.end()) id = a->second;
        if (c.tag == "elements") {
            read_elements(c);
        } else if (c.tag == "groupdef") {
            // a groupdef inside <elements> is one too (the skin's parser takes it wherever it stands; Classix_10k_Modern's
            // wasabi.text.group, its checkbox texts' style)
            read_groupdef(c);
        } else if (c.tag == "bitmap") {
            if (id.empty()) continue;
            // Wasabi's image generators (imgldr/imggen: $solid, $gradient, $polygon, ...) draw the bitmap
            // from color=/points=/mode=... attributes; we have $solid, $gradient and $polygon.
            const std::string f = trim(c.get("file"));
            const bool solid = iequals(f, "$solid"), polygon = iequals(f, "$polygon"), gradient = iequals(f, "$gradient");
            if (!f.empty() && f[0] == '$' && !solid && !polygon && !gradient) m_gaps.insert("param value: bitmap.file=" + to_lower(f).substr(0, 40));
            BitmapDef d;
            d.file = solid ? solid_key(c) : polygon ? polygon_key(c) : gradient ? gradient_key(c) : resolve(c.get("file"), c.dir);
            d.x = c.get_int("x", -1);
            d.y = c.get_int("y", -1);
            d.w = c.get_int("w", -1);
            d.h = c.get_int("h", -1);
            d.gammagroup = to_lower(c.get("gammagroup"));
            // Hack for Wasabi's image-cache gamma quirk: an ungrouped scrollbar background takes the gamma group of
            // its scrollbar's button when both come from the same file, as Winamp ends up drawing it
            // (Winamp_Modern's color themes). Other ungrouped bitmaps keep the general group only.
            if (d.gammagroup.empty() && id.rfind("wasabi.scrollbar.", 0) == 0 && id.find(".background") != std::string::npos) {
                const std::string button = id.substr(0, id.find(".background")) + ".button";
                if (auto b = m_bitmaps.find(button); b != m_bitmaps.end() && b->second.file == d.file) d.gammagroup = b->second.gammagroup;
            }
            if (const char* to = system_alias(id)) {
                m_bitmaps[to] = d;
                m_aliases.erase(to);
            }
            m_bitmap_history[id].push_back({&c, d});
            m_bitmaps[id] = std::move(d);
            m_aliases.erase(id); // an alias chain ends at the skin's own bitmap
        } else if (c.tag == "bitmapfont") {
            if (id.empty()) continue;
            // Font::installBitmapFont reads no gammagroup (a typo): the image gets its bitmap element's (file=
            // naming one) or none (a file: the theme's general group), as here.
            if (c.has("gammagroup")) m_gaps.insert("param ignored: bitmapfont.gammagroup (Winamp's bitmap fonts don't read it)");
            FontDef d;
            d.bitmap = true;
            d.file = resolve(c.get("file"), c.dir);
            d.element = c.get("file");
            d.charwidth = c.get_int("charwidth");
            d.charheight = c.get_int("charheight");
            d.hspacing = c.get_int("hspacing");
            d.vspacing = c.get_int("vspacing");
            m_fonts[id] = std::move(d);
        } else if (c.tag == "truetypefont") {
            if (id.empty()) continue;
            // Font::installTrueTypeFont reads file, id and allowmapping only
            if (c.has("gammagroup")) m_gaps.insert("param ignored: truetypefont.gammagroup (Winamp's TrueType fonts don't read it)");
            if (c.has("allowmapping")) m_gaps.insert("param unknown: truetypefont.allowmapping");
            FontDef d;
            d.file = resolve(c.get("file"), c.dir);
            // ours (the system skin's fixed-size fonts; FontDef)
            if (const std::string f = c.get("face"); !f.empty()) {
                d.face.resize(f.size());
                d.face.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, f.data(), int(f.size()), d.face.data(), int(d.face.size()))));
            }
            d.px = c.get_int("size");
            d.width = c.get_int("width");
            if (c.has("antialias")) d.antialias = c.get_int("antialias") ? 1 : 0;
            d.faux_bold = c.get_int("fauxbold") != 0;
            d.spacing = c.get_int("spacing");
            d.charwidth = std::max(0, c.get_int("charwidth"));
            d.cap = c.get_int("capheight");
            d.charheight = std::max(0, c.get_int("charheight"));
            d.cap_top = std::max(0, c.get_int("captop"));
            d.uppercase = c.get_int("uppercase") != 0;
            if (c.has("glyphcolor")) d.glyph_color_set = parse_rgb(c.get("glyphcolor"), d.glyph_color);
            d.glyph_gamma = c.get("glyphgamma");
            // Font::installTrueTypeFont adds no font for a file it can't open, and requestSkinFont takes the last
            // one installed under the id: an earlier definition stays (Itemskin's notifier redefines "digiface" as
            // file="Arial", its player keeps digiface.ttf)
            if (d.face.empty() && !d.system && m_fonts.count(id) && !file(d.file)) continue;
            m_fonts[id] = std::move(d);
        } else if (c.tag == "color") {
            if (id.empty()) continue;
            if (c.has("colorgroup")) m_gaps.insert("param unknown: color.colorgroup");
            ColorDef d;
            const std::string value = c.get("value");
            if (value.find(',') == std::string::npos) {
                // As Wasabi: value= naming another color element copies its color as defined so far (the system
                // skin's too), else a color it parses (#rrggbb, white, black: SkinParser::parseColor; opensource_notifier's
                // value="black" is black in Winamp); neither: magenta (PaletteManager::getColorElement).
                std::string key = to_lower(trim(value));
                for (int guard = 0; guard < 8; ++guard) {
                    auto a = m_aliases.find(key);
                    if (a == m_aliases.end()) break;
                    key = a->second;
                }
                const ColorDef* ref = color_def(key);
                if (ref) d.color = ref->color;
                else if (iequals(trim(value), "white")) d.color = RGB(255, 255, 255);
                else if (iequals(trim(value), "black")) d.color = RGB(0, 0, 0);
                else if (!parse_rgb(value, d.color)) d.color = RGB(255, 0, 255);
            } else if (!parse_rgb(value, d.color)) continue;
            d.gammagroup = to_lower(c.get("gammagroup"));
            if (const char* to = system_alias(id)) {
                m_colors[to] = d;
                m_aliases.erase(to);
            }
            m_colors[id] = std::move(d);
            m_aliases.erase(id);
        } else if (c.tag == "cursor") {
            // Winamp reads only bitmap= (file="x.cur" does nothing there either).
            if (id.empty() || c.get("bitmap").empty()) continue;
            CursorDef d;
            d.bitmap = c.get("bitmap");
            d.dir = c.dir;
            d.hotspot_x = c.get_int("hotspot_x");
            d.hotspot_y = c.get_int("hotspot_y");
            m_cursors[id] = std::move(d);
        } else if (c.tag == "elementalias") {
            if (!id.empty()) m_aliases[id] = to_lower(c.get("target"));
        }
    }
}

void SkinData::collect(const XmlNode& node, bool top, bool in_container) {
    for (const auto& cp : node.children) {
        const XmlNode& c = *cp;
        if (c.tag == "skininfo") {
            for (const auto& f : c.children) {
                const std::string v = trim(f->text);
                if (f->tag == "name") m_info.name = v;
                else if (f->tag == "version") m_info.version = v;
                else if (f->tag == "comment") m_info.comment = v;
                else if (f->tag == "author") m_info.author = v;
                else if (f->tag == "email") m_info.email = v;
                else if (f->tag == "homepage") m_info.homepage = v;
                else if (f->tag == "screenshot") m_info.screenshot = v;
            }
        } else if (c.tag == "elements") {
            read_elements(c);
        } else if (c.tag == "groupdef") {
            read_groupdef(c);
        } else if (c.tag == "container") {
            // A container inside a container isn't one (Wasabi's skinparse: inContainer takes only layouts and
            // such): its layouts are the outer one's (Engine::build_container). Fiery_Gear's "equaliser".
            // The same id again (Vodafone_Zoozoo includes xml/windows.xml twice: before its groups are defined and
            // after): Wasabi makes both windows, the later one on top of the earlier, which is all that shows (the
            // earlier one's groups had no definition yet: an empty Equalizer). Only the later one is kept, when it's
            // the same window again (the same name); another window under that id is kept too (HandComputerV2's
            // "Colors": its Color Themes and its About " ", both shown by Winamp; Engine keys the later one apart).
            // In a dynamic one it's recorded with the rest (SkinParser: recording_container, guiTree) and
            // newDynamicContainer finds it there: Winamp_Modern's "searchresults" in its Pledit.
            if (in_container && node.get_int("dynamic") != 0) m_nested_containers.push_back(&c);
            if (!in_container) {
                const std::string id = to_lower(c.get("id"));
                const std::string name = c.get("name");
                if (!id.empty())
                    m_containers.erase(std::remove_if(m_containers.begin(), m_containers.end(),
                                                      [&](const XmlNode* o) { return to_lower(o->get("id")) == id && o->get("name") == name; }),
                                       m_containers.end());
                m_containers.push_back(&c);
                // a <script> in the container itself (not in a layout): Wasabi's skinparse loads it as a skin-level
                // script where it stands, unless the container is dynamic (recorded for later). Coca_Cola__My_Coke_Music's
                // display.maki, which sets its volume bar's frame. In a <scripts> there too (SkinParser takes any script
                // outside a layout, group or groupdef; Akarin_Yuru_Yuri's oldtimer.maki, its shade timer's "00:05").
                if (c.get_int("dynamic") == 0)
                    for (const auto& s : c.children) {
                        if (s->tag == "script") m_scripts.push_back(s.get());
                        else if (s->tag == "scripts")
                            for (const auto& ss : s->children)
                                if (ss->tag == "script") m_scripts.push_back(ss.get());
                    }
            }
            collect(c, false, true); // nested groupdefs / elements
        } else if (c.tag == "script") {
            if (top) m_scripts.push_back(&c);
        } else if (c.tag == "scripts") {
            // no such tag (SkinParser skips it, its children made where it stands): WooHoo-FER's skin.xml scripts
            if (top)
                for (const auto& s : c.children)
                    if (s->tag == "script") m_scripts.push_back(s.get());
        } else if (c.tag == "gammaset") {
            GammaSet set;
            set.id = c.get("id");
            for (const auto& g : c.children) {
                if (g->tag != "gammagroup") continue;
                GammaGroup gg;
                const auto v = split(g->get("value"), ',');
                gg.r = v.size() > 0 ? std::clamp(parse_int(v[0]), -4095, 4095) : 0;
                gg.g = v.size() > 1 ? std::clamp(parse_int(v[1]), -4095, 4095) : 0;
                gg.b = v.size() > 2 ? std::clamp(parse_int(v[2]), -4095, 4095) : 0;
                gg.gray = g->get_int("gray"); // as given: OR-ed with general's, then only 1 and 2 gray
                gg.boost = g->get_int("boost") != 0;
                const std::string gid = to_lower(g->get("id"));
                if (gid != "general" && std::find(set.order.begin(), set.order.end(), gid) == set.order.end()) set.order.push_back(gid);
                set.groups[gid] = gg;
            }
            // A set whose id (no case) came before is that one, emptied and filled again in its place
            // (GammaMgr: resetGammaSet + newGammaSet): Shark_by_HH's two "XP - Sea Blue" are one theme.
            auto same = std::find_if(m_gamma_sets.begin(), m_gamma_sets.end(), [&](const GammaSet& s) { return iequals(s.id, set.id); });
            if (same != m_gamma_sets.end()) same->groups = std::move(set.groups), same->order = std::move(set.order);
            else m_gamma_sets.push_back(std::move(set));
        } else if (c.tag == "layout" || c.tag == "group") {
            // inside containers: definitions only matter for nested groupdefs
            collect(c, false);
        } else if (c.tag == "accelerators") {
            // the skin's keyboard shortcuts (LocalesManager's accelerators): a later bind of a key in a section
            // replaces the earlier one
            const std::string section = to_lower(c.get("section"));
            for (const auto& a : c.children) {
                if (!iequals(a->tag, "accelerator")) continue;
                Accelerator acc{section, to_lower(trim(a->get("bind"))), a->get("action")};
                if (acc.bind.empty()) continue;
                m_accelerators.erase(std::remove_if(m_accelerators.begin(), m_accelerators.end(),
                                                    [&](const Accelerator& o) { return o.section == acc.section && o.bind == acc.bind; }),
                                     m_accelerators.end());
                m_accelerators.push_back(std::move(acc));
            }
        } else {
            collect(c, top);
        }
    }
}

void SkinData::set_gamma_set(const std::string& id) {
    if (m_gamma == id) return;
    m_gamma = id;
    m_images.clear();
    m_image_groups.clear();
}

void SkinData::gamma_changed() {
    m_images.clear();
    m_image_groups.clear();
}

bool SkinData::has_gamma_set(const std::string& set) const {
    return std::any_of(m_gamma_sets.begin(), m_gamma_sets.end(), [&](const GammaSet& s) { return iequals(s.id, set); });
}

GammaGroup* SkinData::gamma_group(const std::string& set, const std::string& group) {
    for (auto& s : m_gamma_sets) {
        if (!iequals(s.id, set)) continue;
        const std::string g = to_lower(group);
        if (g == "general") return &s.groups["general"];
        auto it = s.groups.find(g);
        return it == s.groups.end() ? nullptr : &it->second;
    }
    return nullptr;
}

std::string SkinData::gamma_group_id(const std::string& set, int n) const {
    for (const auto& s : m_gamma_sets)
        if (iequals(s.id, set)) return n >= 0 && n < int(s.order.size()) ? s.order[n] : "general";
    return {};
}

int SkinData::gamma_group_count(const std::string& set) const {
    for (const auto& s : m_gamma_sets)
        if (iequals(s.id, set)) return int(s.order.size());
    return 0;
}

const CursorDef* SkinData::cursor(const std::string& id) const {
    std::string key = to_lower(id);
    for (int guard = 0; guard < 8; ++guard) {
        auto a = m_aliases.find(key);
        if (a == m_aliases.end()) break;
        key = a->second;
    }
    auto it = m_cursors.find(key);
    return it == m_cursors.end() ? nullptr : &it->second;
}

const BitmapDef* SkinData::bitmap_def(const std::string& id, size_t limit) const {
    std::string key = to_lower(id);
    for (int guard = 0; guard < 8; ++guard) {
        auto a = m_aliases.find(key);
        if (a == m_aliases.end()) break;
        key = a->second;
    }
    auto it = m_bitmaps.find(key);
    // Winamp's system element aliases (system-element-aliases.xml) for an id the skin doesn't define: Echo's layout
    // background "sutdio.list.background" is its studio.list.background (-> wasabi.list.background)
    if (it == m_bitmaps.end())
        if (const char* to = system_alias(key)) {
            key = to;
            it = m_bitmaps.find(key);
        }
    if (it == m_bitmaps.end()) return nullptr;
    if (limit != SIZE_MAX)
        if (auto h = m_bitmap_history.find(key); h != m_bitmap_history.end() && h->second.size() > 1) {
            // the last definition starting before the limit; none yet (defined later only): the last
            const BitmapDef* found = nullptr;
            for (const auto& [node, def] : h->second)
                if (auto p = m_doc_pos.find(node); p != m_doc_pos.end() && p->second.first < limit) found = &def;
            if (found) return found;
        }
    return &it->second;
}

// image()'s gamma group for an image without the color theme, kept apart from the shared copies
static const std::string unthemed_group = "\x01unthemed";

const Bitmap* SkinData::image(const std::string& path, const std::string& gammagroup) const {
    const std::string key = path + "|" + gammagroup;
    auto it = m_images.find(key);
    if (it != m_images.end()) return it->second.get();
    // As Wasabi's image cache (imageLoader::requestSkinBitmap): a file is decoded once per gamma group, and the
    // first copy loaded is reused when either side has no group (GammaMgr::gammaEqual): CD_Amp's frame close
    // button (player.main.close, none) shows main.close's "Buttons" copy of close.png. One way only: we load at
    // first paint, Wasabi mostly as objects are created, so which comes first differs; a grouped bitmap taking an
    // ungrouped copy loaded first here would lose its theme where Winamp shows it (Rumbling_Amp's list
    // scrollbars after the status bar's objectframe).
    const bool unthemed = gammagroup == unthemed_group;
    auto& groups = m_image_groups[path];
    for (const std::string& g : groups)
        if (!unthemed && (gammagroup.empty() || iequals(g, gammagroup))) {
            auto shared = m_images[path + "|" + g];
            m_images[key] = shared;
            return shared.get();
        }
    if (!unthemed) groups.push_back(gammagroup);
    std::shared_ptr<Bitmap> img;
    if (path.rfind("$solid#", 0) == 0 || path.rfind("$polygon#", 0) == 0 || path.rfind("$gradient#", 0) == 0) {
        Bitmap b;
        if (path[1] == 's') b = solid_image(path);
        else if (path[1] == 'g') b = gradient_image(path, [&](COLORREF c) { return filter_color(c, ""); });
        else b = polygon_image(path);
        if (!b.empty()) {
            if (!unthemed) apply_gamma(b, gamma_for(gammagroup)); // ApplySkinFilters, as for files
            img = std::make_shared<Bitmap>(std::move(b));
        }
    } else if (const auto* data = raw(path)) {
        Bitmap b = decode_bitmap(data->data(), data->size());
        if (!b.empty()) {
            if (path.size() > 4 && path.compare(path.size() - 4, 4, ".bmp") == 0) key_magenta(b);
            if (!unthemed) apply_gamma(b, gamma_for(gammagroup)); // color theme
            img = std::make_shared<Bitmap>(std::move(b));
        }
    }
    m_images[key] = img;
    return img.get();
}

GammaGroup SkinData::gamma_for(const std::string& gammagroup) const {
    GammaGroup g;
    const GammaSet* set = nullptr;
    for (const auto& s : m_gamma_sets)
        if (iequals(s.id, m_gamma)) set = &s;
    if (!set) return g;
    auto general = set->groups.find("general");
    if (general != set->groups.end()) g = general->second;
    auto gi = gammagroup.empty() ? set->groups.end() : set->groups.find(to_lower(gammagroup));
    if (gi != set->groups.end()) {
        g.r = std::clamp(g.r + gi->second.r, -4095, 4095);
        g.g = std::clamp(g.g + gi->second.g, -4095, 4095);
        g.b = std::clamp(g.b + gi->second.b, -4095, 4095);
        g.gray = g.gray | gi->second.gray;
        g.boost = g.boost || gi->second.boost;
    }
    return g;
}

std::string SkinInfo::text() const {
    std::string out;
    auto line = [&](const std::string& s, const char* prefix = "") {
        if (s.empty()) return;
        if (!out.empty()) out += "\n";
        out += prefix + s;
    };
    line(version.empty() ? name : name + " " + version);
    line(author, "by ");
    line(email);
    line(homepage);
    if (!comment.empty()) out += (out.empty() ? "" : "\n\n") + comment;
    return out;
}

void SkinData::apply_theme(Bitmap& b, const std::string& gammagroup) const {
    apply_gamma(b, gamma_for(gammagroup));
}

COLORREF SkinData::filter_color(COLORREF c, const std::string& gammagroup) const {
    Bitmap b;
    b.w = b.h = 1;
    b.px.assign(1, 0xFF000000u | (uint32_t(GetRValue(c)) << 16) | (uint32_t(GetGValue(c)) << 8) | GetBValue(c));
    apply_gamma(b, gamma_for(gammagroup));
    const uint32_t p = b.px[0];
    return RGB((p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF);
}

bool SkinData::bitmap_missing(const std::string& id) const {
    if (id.empty() || id[0] == '$') return false; // generated ($gradient, $wallpaper)
    const BitmapDef* d = bitmap_def(id);
    // an id defined nowhere (nor a file): SkinBitmap's error image too (Nitrogen_Crystal's pledit.winshade.bg)
    if (!d) return !bitmap(id);
    return !d->file.empty() && !image(d->file, d->gammagroup);
}

BitmapRef SkinData::bitmap(const std::string& id_or_file, const std::string& dir, size_t limit, bool themed) const {
    BitmapRef ref;
    if (id_or_file.empty()) return ref;
    std::string path, gamma;
    int x = -1, y = -1, w = -1, h = -1;
    if (const BitmapDef* d = bitmap_def(id_or_file, limit)) {
        path = d->file;
        gamma = d->gammagroup;
        x = d->x;
        y = d->y;
        w = d->w;
        h = d->h;
    } else {
        path = resolve(id_or_file, dir);
        if (!raw(path)) {
            // Winamp's own window texture (system-elements.xml / standardframe-elements.xml: window/background.png,
            // 498x394; component.basetexture an elementalias of wasabi.frame.basetexture), when the skin has none:
            // ours instead, the same size (a layout sized by its background comes out as in Winamp)
            const std::string key = to_lower(id_or_file);
            if (key == "component.basetexture") return bitmap("wasabi.frame.basetexture", {}, SIZE_MAX, themed);
            // else the system skin's (Winamp's own art: ours), through this skin's color theme by the gammagroup
            // Winamp gives that element (its system-elements: wasabi.frame.* "Backgrounds"; Psonidelic_v2's gold)
            if (!m_system) return ref;
            BitmapRef s = m_system->bitmap(id_or_file);
            const BitmapDef* sd = s ? m_system->bitmap_def(id_or_file) : nullptr;
            if (!themed || !sd || sd->gammagroup.empty() || !s.img) return s;
            const GammaGroup g = gamma_for(sd->gammagroup);
            if (!g.r && !g.g && !g.b && !g.gray && !g.boost) return s;
            auto& copy = m_images["$system#" + sd->file + "|" + to_lower(sd->gammagroup)];
            if (!copy) {
                copy = std::make_shared<Bitmap>(*s.img);
                apply_gamma(*copy, g);
            }
            s.img = copy;
            return s;
        }
    }
    if (!themed) gamma = unthemed_group;
    const Bitmap* img = image(path, gamma);
    if (!img) return ref;
    auto it = m_images.find(path + "|" + gamma);
    ref.img = it->second;
    if ((x < -1 && w > 0) || y < -1) {
        // As Wasabi: only -1 means 0 (PaletteManager); a sub-bitmap further left or up reads its rows from
        // y*width + x on (SkinBitmap / alphaToRegionRect: no clipping), so its left columns are the previous
        // row's last ones (Barracuda_Winamp's component.region.top.right, x=-7: the image's top-right corner,
        // one row down). Before the image's first pixel: transparent here (memory in front of Winamp's bits).
        // Further up: hm_Touch_m_1's bitmapfont.player.BIGNUM, y=-30 h=60 over a 30 px row of digits, which its
        // bitmap font reads as its second row of characters (the digits' row).
        if (x == -1) x = 0;
        if (y == -1) y = 0;
        if (w < 0) w = img->w - std::max(0, x);
        const int hh = std::min(h < 0 ? img->h - y : h, img->h - y);
        const std::string key = path + "|" + gamma + "|" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(w) + "," + std::to_string(hh);
        auto& sub = m_images[key];
        if (!sub) {
            sub = std::make_shared<Bitmap>();
            sub->w = w;
            sub->h = std::max(0, hh);
            sub->px.assign(size_t(sub->w) * sub->h, 0);
            const long long n = (long long)img->w * img->h;
            for (int r = 0; r < sub->h; ++r)
                for (int c = 0; c < w; ++c) {
                    const long long i = (long long)(y + r) * img->w + x + c;
                    if (i >= 0 && i < n) sub->px[size_t(r) * w + c] = img->px[size_t(i)];
                }
        }
        ref.img = sub;
        ref.src = {0, 0, sub->w, sub->h};
        return ref;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    // SkinBitmap: an offset past the image is its last column / row, the size then what's left (Vista's
    // seeker.bg.vertical.right, y=37 h=3 in a 30 px image: its last row, 1 px high)
    if (x > img->w) x = img->w - 1;
    if (y > img->h) y = img->h - 1;
    if (w < 0) w = img->w - x;
    if (h < 0) h = img->h - y;
    ref.src = {x, y, std::min(x + w, img->w), std::min(y + h, img->h)};
    if (ref.src.right < ref.src.left) ref.src.right = ref.src.left;
    if (ref.src.bottom < ref.src.top) ref.src.bottom = ref.src.top;
    return ref;
}

const FontDef* SkinData::font(const std::string& id) const {
    auto it = m_fonts.find(to_lower(id));
    if (it != m_fonts.end()) return &it->second;
    // As Font::requestSkinFont: an id no font has, matched against the installed TrueType fonts' face names,
    // their file names up to the first dot (installTrueTypeFont): Eve_01_Amp's font="font" is its font.TTF.
    for (const auto& [fid, d] : m_fonts) {
        if (d.bitmap || !d.face.empty()) continue;
        std::string stem = d.file;
        if (const size_t slash = stem.find_last_of("/\\"); slash != std::string::npos) stem.erase(0, slash + 1);
        if (const size_t dot = stem.find('.'); dot != std::string::npos) stem.erase(dot);
        if (!stem.empty() && iequals(stem, id)) return &d;
    }
    return m_system ? m_system->font(id) : nullptr; // Winamp's own fonts: the system skin's
}

const ColorDef* SkinData::color_def(const std::string& key) const {
    auto it = m_colors.find(key);
    if (it != m_colors.end()) return &it->second;
    return m_system ? m_system->color_def(key) : nullptr; // Winamp's own colors: the system skin's
}

bool SkinData::color(const std::string& id_or_rgb, COLORREF& out) const {
    if (parse_rgb(id_or_rgb, out)) return true;
    static const std::pair<const char*, COLORREF> named[] = {{"black", RGB(0, 0, 0)}, {"white", RGB(255, 255, 255)},
                                                            {"red", RGB(255, 0, 0)},   {"green", RGB(0, 255, 0)},
                                                            {"blue", RGB(0, 0, 255)},  {"gray", RGB(128, 128, 128)},
                                                            {"grey", RGB(128, 128, 128)}};
    const ColorDef* d = color_def(to_lower(id_or_rgb));
    if (!d) {
        for (const auto& [n, c] : named)
            if (iequals(id_or_rgb, n)) {
                out = c;
                return true;
            }
        return false;
    }
    out = d->color;
    return true;
}

bool SkinData::themed_color(const std::string& id, COLORREF& out, const std::string& default_group) const {
    std::string key = to_lower(id);
    for (int guard = 0; guard < 8; ++guard) {
        auto a = m_aliases.find(key);
        if (a == m_aliases.end()) break;
        key = a->second;
    }
    const ColorDef* d = color_def(key);
    // Winamp always loads its system element aliases: an old name the skin doesn't define gets the system
    // color of the new one (studio.list.column.separator -> wasabi.list.column.separator).
    if (!d)
        if (const char* to = system_alias(key)) d = color_def(to);
    if (!d) return false;
    out = filter_color(d->color, d->gammagroup.empty() ? default_group : d->gammagroup);
    return true;
}

bool SkinData::bitmap_average(const std::string& id, COLORREF& out) const {
    const BitmapRef bmp = bitmap(id);
    if (!bmp) return false;
    uint64_t r = 0, g = 0, b = 0, n = 0;
    for (int y = 0; y < bmp.height(); ++y)
        for (int x = 0; x < bmp.width(); ++x) {
            const uint32_t p = bmp.pixel(x, y);
            if ((p >> 24) == 0) continue;
            r += (p >> 16) & 0xFF, g += (p >> 8) & 0xFF, b += p & 0xFF, ++n;
        }
    if (!n) return false;
    out = RGB(BYTE(r / n), BYTE(g / n), BYTE(b / n));
    return true;
}

COLORREF SkinData::list_background(COLORREF def) const {
    COLORREF c = 0;
    for (const char* id : {"wasabi.list.background", "pledit.bgcolor"})
        if (themed_color(id, c, "display backgrounds")) return c;
    for (const char* id : {"wasabi.list.background", "studio.list.background"})
        if (bitmap_average(id, c)) return c;
    return filter_color(def, "display backgrounds");
}

COLORREF SkinData::button_text() const {
    // As ButtonWnd: wasabi.button.text as it is (no contrast fix-ups); Wasabi's magenta when missing.
    COLORREF t = RGB(255, 0, 255);
    if (!themed_color("wasabi.button.text", t, "text") && !themed_color("studio.button.text", t, "text")) t = filter_color(t, "text");
    return t;
}

void SkinData::add_groupdef(std::unique_ptr<XmlNode> def) {
    m_groupdefs[to_lower(def->get("id"))] = def.get();
    m_added.push_back(std::move(def));
}

const XmlNode* SkinData::groupdef_before(const std::string& id, size_t pos) const {
    const std::string key = to_lower(id);
    auto it = m_groupdef_history.find(key);
    if (it == m_groupdef_history.end()) return groupdef(key); // made by the engine (add_groupdef)
    const XmlNode* found = nullptr;
    for (const auto& [start, def] : it->second)
        if (start < pos) found = def;
    return found;
}

const XmlNode* SkinData::groupdef_ancestor(const XmlNode& def) const {
    auto it = m_groupdef_history.find(to_lower(def.get("id")));
    if (it == m_groupdef_history.end()) return nullptr;
    const XmlNode* prev = nullptr;
    for (const auto& [start, d] : it->second) {
        if (d == &def) return prev;
        prev = d;
    }
    return nullptr;
}

bool SkinData::owns_groupdef(const XmlNode& def) const {
    auto it = m_groupdef_history.find(to_lower(def.get("id")));
    if (it == m_groupdef_history.end()) return false;
    for (const auto& [start, d] : it->second)
        if (d == &def) return true;
    return false;
}

size_t SkinData::doc_start(const XmlNode& n) const {
    auto it = m_doc_pos.find(&n);
    return it == m_doc_pos.end() ? SIZE_MAX : it->second.first;
}

size_t SkinData::doc_end(const XmlNode& n) const {
    auto it = m_doc_pos.find(&n);
    return it == m_doc_pos.end() ? SIZE_MAX : it->second.second;
}

std::vector<std::string> SkinData::script_files(bool used_ones) const {
    std::vector<std::string> out;
    if (!m_archive || !m_doc) return out;
    // The skin's own files its XML names in <script> anywhere (loaded at startup or not); leftovers in the
    // archive that nothing loads (a base skin's scripts) don't count, nor do the scripts of Winamp 3's attribute
    // editors (groupdefs studio.configgroup.*): Winamp 5 never creates those groups (getAttributeConfigGroup unused).
    std::set<const std::vector<uint8_t>*> used;
    std::function<void(const XmlNode&)> walk = [&](const XmlNode& n) {
        if (n.tag == "groupdef" && to_lower(n.get("id")).rfind("studio.configgroup.", 0) == 0) return;
        if (n.tag == "script")
            if (const auto* d = file(n.get("file"), n.dir)) used.insert(d);
        for (const auto& c : n.children) walk(*c);
    };
    walk(*m_doc);
    for (const auto& d : m_added) walk(*d);
    for (const auto& p : m_archive->paths())
        if (p.size() > 5 && p.compare(p.size() - 5, 5, ".maki") == 0 &&
            (used.count(m_archive->find(p)) != 0) == used_ones)
            out.push_back(p);
    return out;
}

const XmlNode* SkinData::groupdef(const std::string& id) const {
    auto it = m_groupdefs.find(to_lower(id));
    return it == m_groupdefs.end() ? nullptr : it->second;
}

std::vector<const XmlNode*> SkinData::groupdefs_of_type(const std::string& type) const {
    std::vector<const XmlNode*> out;
    for (const XmlNode* d : m_typed_groupdefs) {
        if (!iequals(d->get("windowtype"), type)) continue;
        const XmlNode* latest = groupdef(d->get("id"));
        out.push_back(latest ? latest : d);
    }
    return out;
}

const std::string* SkinData::accelerator(const std::string& section, const std::string& key) const {
    for (const auto& a : m_accelerators)
        if (iequals(a.section, section) && a.bind == key) return &a.action;
    return nullptr;
}

std::string SkinData::xui_group(const std::string& tag) const {
    auto it = m_xuitags.find(to_lower(tag));
    return it == m_xuitags.end() ? std::string() : it->second;
}

std::vector<GradientPoint> parse_gradient_points(const std::string& v) {
    // Gradient::setPoints: "pos=color;...", each color as SkinParser::parseColorAlpha ("r,g,b[,a]",
    // "#rrggbb[aa]", white, black; alpha 255 by default); an entry without one '=' skipped
    std::vector<GradientPoint> pts;
    size_t i = 0;
    while (i <= v.size()) {
        size_t e = v.find(';', i);
        if (e == std::string::npos) e = v.size();
        const std::string item = v.substr(i, e - i);
        i = e + 1;
        const size_t eq = item.find('=');
        if (item.empty() || eq == std::string::npos || item.find('=', eq + 1) != std::string::npos) continue;
        const std::string c = trim(item.substr(eq + 1));
        int r = 0, g = 0, b = 0, a = 255;
        uint32_t argb = 0;
        if (iequals(c, "white")) argb = 0xffffffffu;
        else if (iequals(c, "black")) argb = 0xff000000u;
        else if (c.find(',') != std::string::npos && sscanf_s(c.c_str(), "%d,%d,%d,%d", &r, &g, &b, &a) >= 3)
            argb = (uint32_t(a & 0xff) << 24) | (uint32_t(r & 0xff) << 16) | (uint32_t(g & 0xff) << 8) | uint32_t(b & 0xff);
        else if (!c.empty() && c[0] == '#' && sscanf_s(c.c_str(), "#%02x%02x%02x%02x", &r, &g, &b, &a) >= 3)
            argb = (uint32_t(a & 0xff) << 24) | (uint32_t(r & 0xff) << 16) | (uint32_t(g & 0xff) << 8) | uint32_t(b & 0xff);
        else argb = 0xff0000ffu; // COLOR_ERRORA
        pts.push_back({float(atof(item.substr(0, eq).c_str())), argb});
    }
    return pts;
}

std::vector<uint32_t> render_gradient(int w, int h, const std::vector<GradientPoint>& pts, float x1, float y1, float x2, float y2,
                                      const std::string& mode, bool antialias) {
    // Our parsed colors are 0xAARRGGBB already, which is what Wasabi's reverse_colors (BGRATOARGB) turns its
    // parseColorAlpha values into; only the one-point blank skips that swap.
    auto rev = [](uint32_t c) { return (c & 0xff00ff00u) | ((c >> 16) & 0xff) | ((c & 0xff) << 16); };
    // colorLerp: each channel (unsigned)(b * p + a * (1 - p))
    auto lerp = [](uint32_t c1, uint32_t c2, double p) {
        uint32_t out = 0;
        for (int sh = 0; sh < 32; sh += 8)
            out |= (uint32_t(double((c2 >> sh) & 0xff) * p + double((c1 >> sh) & 0xff) * (1. - p)) & 0xff) << sh;
        return out;
    };
    // blanked to magenta; one point: its color as it is stored (not reversed)
    const uint32_t blank = pts.size() == 1 ? rev(pts[0].argb) : 0xffff00ffu;
    std::vector<uint32_t> bits(size_t(w) * h, blank);
    const size_t n = pts.size();
    if (n > 1 && iequals(mode.empty() ? std::string("linear") : mode, "linear")) {
        if (std::fabs(x1 - x2) < 0.0005f) x2 = x1 + 0.0005f; // no vertical lines
        const double px1 = double(x1) * w, py1 = double(y1) * h, px2 = double(x2) * w, py2 = double(y2) * h;
        double m = (py2 - py1) / (px2 - px1);
        m = -1.0 / m; // the scanlines' crossing: perpendicular to the gradient
        std::vector<double> gx(n), gy(n);
        for (size_t i = 0; i < n; ++i) {
            gx[i] = float(px2 * pts[i].pos + px1 * (1. - pts[i].pos));
            gy[i] = float(py2 * pts[i].pos + py1 * (1. - pts[i].pos));
        }
        std::vector<int> pos(n);
        for (int y = 0; y < h; ++y) {
            for (size_t i = 0; i < n; ++i) {
                const double xx = (y - (gy[i] - m * gx[i])) / m;
                const double f = std::floor(xx + 0.5f);
                // a horizontal gradient (no slope to invert) gives no number: x86's conversion of it, INT_MIN
                pos[i] = std::isfinite(f) && f > INT_MIN && f < INT_MAX ? int(f) : INT_MIN;
            }
            uint32_t* row = bits.data() + size_t(y) * w;
            for (size_t i = 0; i + 1 < n; ++i) {
                uint32_t c1 = pts[i].argb, c2 = pts[i + 1].argb;
                int a1 = pos[i], a2 = pos[i + 1];
                if (a1 == a2) continue;
                if (a1 > a2) {
                    std::swap(a1, a2);
                    std::swap(c1, c2);
                }
                float c = 0;
                const float len = float((int64_t(a2) - a1) + 1);
                if (a1 < 0) {
                    c += float(-int64_t(a1));
                    a1 = 0;
                }
                for (int x = a1; x < a2 && x < w; ++x, c += 1.0f) row[x] = lerp(c1, c2, c / len);
            }
        }
    } else if (n > 1 && iequals(mode, "circular")) {
        // getPixelCirc: the distance from (x1, y1) in fractions of the size, against each point's pos times the
        // length of (x1, y1)-(x2, y2); antialias: the four half-pixel corners averaged
        const double tot = std::sqrt(double(x1 - x2) * (x1 - x2) + double(y1 - y2) * (y1 - y2));
        std::vector<double> dist(n);
        for (size_t i = 0; i < n; ++i) dist[i] = pts[i].pos * tot;
        auto at = [&](double fx, double fy) {
            const double d = std::sqrt((fx - x1) * (fx - x1) + (fy - y1) * (fy - y1));
            uint32_t c = 0xff00ff00u;
            if (d <= dist[0]) c = pts[0].argb;
            else if (d >= dist[n - 1]) c = pts[n - 1].argb;
            else
                for (size_t i = 0; i + 1 < n; ++i)
                    if (dist[i] <= d && dist[i + 1] >= d) {
                        const double pp = (d - dist[i]) / (dist[i + 1] - dist[i]);
                        c = pts[i].argb == pts[i + 1].argb ? pts[i].argb : lerp(pts[i].argb, pts[i + 1].argb, pp);
                        break;
                    }
            return c;
        };
        uint32_t* d = bits.data();
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                if (antialias) {
                    const uint32_t ul = at((x - 0.5) / w, (y - 0.5) / h), ur = at((x + 0.5) / w, (y - 0.5) / h);
                    const uint32_t lr = at((x + 0.5) / w, (y + 0.5) / h), ll = at((x - 0.5) / w, (y + 0.5) / h);
                    *d++ = lerp(lerp(ll, lr, 0.5), lerp(ul, ur, 0.5), 0.5);
                } else *d++ = at(double(x) / w, double(y) / h);
            }
    }
    // premultiplyARGB32: >> 8, alpha 255 left as it is
    for (uint32_t& p : bits) {
        const uint32_t al = p >> 24;
        if (al != 255) p = (al << 24) | ((((p >> 16) & 0xff) * al >> 8) << 16) | ((((p >> 8) & 0xff) * al >> 8) << 8) | ((p & 0xff) * al >> 8);
    }
    return bits;
}

} // namespace wsz::modern
