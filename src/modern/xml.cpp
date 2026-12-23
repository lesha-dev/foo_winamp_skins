#include "modern/xml.h"

#include <cstdlib>
#include <cstring>

namespace wsz::modern {

namespace {

bool valid_utf8(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n;) {
        const uint8_t c = p[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || i + len > n) return false;
        for (size_t k = 1; k < len; ++k)
            if ((p[i + k] & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

// CP-1252 0x80..0x9F
constexpr uint16_t cp1252_hi[32] = {0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                    0x2039, 0x0152, 0x8D, 0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};

std::string to_utf8(const std::vector<uint8_t>& data) {
    const uint8_t* p = data.data();
    size_t n = data.size();
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3;
        n -= 3;
    }
    if (valid_utf8(p, n)) return std::string(reinterpret_cast<const char*>(p), n);
    std::string out;
    out.reserve(n + n / 8);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t c = p[i];
        if (c < 0x80) out += char(c);
        else if (c < 0xA0) append_utf8(out, cp1252_hi[c - 0x80]);
        else append_utf8(out, c);
    }
    return out;
}

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string decode_entities(std::string_view s) {
    if (s.find('&') == std::string_view::npos) return std::string(s);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out += s[i];
            continue;
        }
        const size_t semi = s.find(';', i);
        if (semi == std::string_view::npos || semi - i > 10) {
            out += '&';
            continue;
        }
        const std::string_view e = s.substr(i + 1, semi - i - 1);
        if (e == "amp") out += '&';
        else if (e == "lt") out += '<';
        else if (e == "gt") out += '>';
        else if (e == "quot") out += '"';
        else if (e == "apos") out += '\'';
        else if (e.size() > 1 && e[0] == '#') {
            uint32_t cp = 0;
            bool ok = true;
            if (e[1] == 'x' || e[1] == 'X') {
                for (size_t k = 2; k < e.size() && ok; ++k) {
                    const int v = hexval(e[k]);
                    ok = v >= 0;
                    cp = cp * 16 + v;
                }
            } else {
                for (size_t k = 1; k < e.size() && ok; ++k) {
                    ok = e[k] >= '0' && e[k] <= '9';
                    cp = cp * 10 + (e[k] - '0');
                }
            }
            if (!ok || cp > 0x10FFFF) {
                out += '&';
                continue;
            }
            append_utf8(out, cp);
        } else {
            out += '&';
            continue;
        }
        i = semi;
    }
    return out;
}

// XML attribute-value normalization, as Winamp's expat does: each literal tab, CR or LF (a CRLF as one) is a space;
// &#9; and other character references stay (decoded after). H2O_Liquid's config text lines its columns up with
// spaces where tabs are typed.
std::string normalize_attr_space(std::string s) {
    if (s.find_first_of("\t\r\n") == std::string::npos) return s;
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue; // the CRLF's LF makes its space
        out += c == '\t' || c == '\r' || c == '\n' ? ' ' : c;
    }
    return out;
}

// Wasabi URL-decodes attribute values: valid %XX sequences, and %% as one % (Url::decode).
std::string url_decode(std::string s) {
    if (s.find('%') == std::string::npos) return s;
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int a = hexval(s[i + 1]), b = hexval(s[i + 2]);
            if (a >= 0 && b >= 0) {
                out += char(a * 16 + b);
                i += 2;
                continue;
            }
        }
        if (s[i] == '%' && i + 1 < s.size() && s[i + 1] == '%') ++i;
        out += s[i];
    }
    return out;
}

// Leaf tags: never containers, so an unclosed one doesn't swallow its following siblings.
bool is_void_tag(const std::string& t) {
    static const char* const tags[] = {"bitmap", "color", "bitmapfont", "truetypefont", "font", "elementalias", "include",
                                       "layer", "animatedlayer", "button", "togglebutton", "nstatesbutton", "slider",
                                       "vis", "status", "grid", "progressgrid", "script", "sendparams", "hideobject",
                                       "snappoint", "accelerator", "cursor", "gammagroup", "eqvis", "albumart",
                                       "browser", "component", "windowholder", "layoutstatus", "rect", "gradient", "br"};
    for (const char* v : tags)
        if (t == v) return true;
    return false;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool is_name_end(char c) { return is_space(c) || c == '/' || c == '>' || c == '=' || c == '<'; }

class Parser {
public:
    Parser(const std::string& text, const std::string& dir) : s(text), m_dir(dir) {}

    std::unique_ptr<XmlNode> run() {
        auto root = std::make_unique<XmlNode>();
        root->tag = "#document";
        root->dir = m_dir;
        std::vector<XmlNode*> stack{root.get()};
        while (i < s.size()) {
            if (s[i] != '<') {
                const size_t lt = s.find('<', i);
                const size_t end = lt == std::string::npos ? s.size() : lt;
                if (stack.size() > 1) stack.back()->text += decode_entities(std::string_view(s).substr(i, end - i));
                i = end;
                continue;
            }
            if (s.compare(i, 4, "<!--") == 0) {
                const size_t e = s.find("-->", i + 4);
                i = e == std::string::npos ? s.size() : e + 3;
                continue;
            }
            if (s.compare(i, 9, "<![CDATA[") == 0) {
                const size_t e = s.find("]]>", i + 9);
                const size_t end = e == std::string::npos ? s.size() : e;
                if (stack.size() > 1) stack.back()->text += s.substr(i + 9, end - i - 9);
                i = e == std::string::npos ? s.size() : e + 3;
                continue;
            }
            if (s.compare(i, 2, "<?") == 0) {
                const size_t e = s.find("?>", i + 2);
                i = e == std::string::npos ? s.size() : e + 2;
                continue;
            }
            if (s.compare(i, 2, "<!") == 0) {
                skip_declaration();
                continue;
            }
            if (s.compare(i, 2, "</") == 0) {
                i += 2;
                const size_t start = i;
                while (i < s.size() && !is_name_end(s[i])) ++i;
                const std::string name = to_lower(s.substr(start, i - start));
                const size_t gt = s.find('>', i);
                i = gt == std::string::npos ? s.size() : gt + 1;
                for (size_t k = stack.size(); k-- > 1;) {
                    if (stack[k]->tag == name) {
                        stack.resize(k);
                        break;
                    }
                }
                continue;
            }
            // start tag
            ++i;
            const size_t start = i;
            while (i < s.size() && !is_name_end(s[i])) ++i;
            if (i == start) { // stray '<'
                if (stack.size() > 1) stack.back()->text += '<';
                continue;
            }
            auto node = std::make_unique<XmlNode>();
            node->tag = to_lower(s.substr(start, i - start));
            node->dir = m_dir;
            bool self_close = parse_attrs(*node);
            XmlNode* raw = node.get();
            stack.back()->children.push_back(std::move(node));
            if (!self_close && !is_void_tag(raw->tag) && stack.size() < 256) stack.push_back(raw);
            // Wasabi's SkinParser keeps an inElements flag, not a tree: <elements/> written for </elements> ends the
            // open <elements> as its end tag would (Quadelic's configuration.xml: the container after it is one)
            if (self_close && raw->tag == "elements")
                for (size_t k = stack.size(); k-- > 1;)
                    if (stack[k]->tag == "elements") {
                        stack.resize(k);
                        break;
                    }
        }
        return root;
    }

private:
    void skip_declaration() {
        // <!DOCTYPE ... [ ... ]>
        int depth = 0;
        for (i += 2; i < s.size(); ++i) {
            if (s[i] == '[') ++depth;
            else if (s[i] == ']') --depth;
            else if (s[i] == '>' && depth <= 0) {
                ++i;
                return;
            }
        }
    }

    // Returns true for "/>".
    bool parse_attrs(XmlNode& n) {
        for (;;) {
            while (i < s.size() && is_space(s[i])) ++i;
            if (i >= s.size()) return true;
            if (s[i] == '>') {
                ++i;
                return false;
            }
            if (s[i] == '/') {
                ++i;
                if (i < s.size() && s[i] == '>') {
                    ++i;
                    return true;
                }
                continue;
            }
            if (s[i] == '<') return false; // unterminated tag
            const size_t start = i;
            while (i < s.size() && !is_name_end(s[i])) ++i;
            if (i == start) { // '=' without a name
                ++i;
                continue;
            }
            const std::string raw = s.substr(start, i - start);
            std::string name = to_lower(raw);
            if (raw != name && n.raw_name(name) == name) n.raw_names.emplace_back(name, raw);
            while (i < s.size() && is_space(s[i])) ++i;
            std::string value;
            if (i < s.size() && s[i] == '=') {
                ++i;
                while (i < s.size() && is_space(s[i])) ++i;
                if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
                    const char q = s[i++];
                    const size_t e = s.find(q, i);
                    const size_t end = e == std::string::npos ? s.size() : e;
                    value = s.substr(i, end - i);
                    i = e == std::string::npos ? s.size() : e + 1;
                } else {
                    const size_t vs = i;
                    while (i < s.size() && !is_space(s[i]) && s[i] != '>' && !(s[i] == '/' && i + 1 < s.size() && s[i + 1] == '>')) ++i;
                    value = s.substr(vs, i - vs);
                }
            }
            n.set(name, url_decode(decode_entities(normalize_attr_space(value))));
        }
    }

    const std::string& s;
    std::string m_dir;
    size_t i = 0;
};

} // namespace

const std::string* XmlNode::attr(std::string_view name) const {
    for (const auto& [k, v] : attrs)
        if (k == name) return &v;
    return nullptr;
}

std::string XmlNode::get(std::string_view name, std::string_view def) const {
    const std::string* v = attr(name);
    return v ? *v : std::string(def);
}

int XmlNode::get_int(std::string_view name, int def) const {
    const std::string* v = attr(name);
    return v ? parse_int(*v, def) : def;
}

void XmlNode::set(std::string_view name, std::string value) {
    for (auto& [k, v] : attrs) {
        if (k == name) {
            v = std::move(value);
            return;
        }
    }
    attrs.emplace_back(std::string(name), std::move(value));
}

std::unique_ptr<XmlNode> XmlNode::clone() const {
    auto n = std::make_unique<XmlNode>();
    n->tag = tag;
    n->attrs = attrs;
    n->raw_names = raw_names;
    n->text = text;
    n->dir = dir;
    n->children.reserve(children.size());
    for (const auto& c : children) n->children.push_back(c->clone());
    return n;
}

std::unique_ptr<XmlNode> parse_xml(const std::vector<uint8_t>& data, const std::string& dir) {
    const std::string text = to_utf8(data);
    return Parser(text, dir).run();
}

std::string to_lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && is_space(s[a])) ++a;
    while (b > a && is_space(s[b - 1])) --b;
    return std::string(s.substr(a, b - a));
}

int parse_int(std::string_view s, int def) {
    const std::string t = trim(s);
    if (t.empty()) return def;
    char* end = nullptr;
    const long v = std::strtol(t.c_str(), &end, 10);
    if (end == t.c_str()) {
        // Winamp's atoi: non-numeric -> 0
        return def;
    }
    return static_cast<int>(v);
}

double parse_double(std::string_view s, double def) {
    const std::string t = trim(s);
    if (t.empty()) return def;
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    return end == t.c_str() ? def : v;
}

bool parse_bool(std::string_view s, bool def) {
    const std::string t = to_lower(trim(s));
    if (t.empty()) return def;
    if (t == "true" || t == "yes" || t == "on") return true;
    if (t == "false" || t == "no" || t == "off") return false;
    return parse_int(t, 0) != 0;
}

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        const size_t p = s.find(sep, start);
        out.emplace_back(s.substr(start, p == std::string_view::npos ? std::string_view::npos : p - start));
        if (p == std::string_view::npos) break;
        start = p + 1;
    }
    return out;
}

} // namespace wsz::modern
