#pragma once
// Lenient XML reader for skin files: tolerates unescaped '&', unquoted attributes and unclosed tags, like
// Winamp's parser. Tag and attribute names are lowercased; text is UTF-8 (non-UTF-8 input is read as CP-1252).

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace wsz::modern {

struct XmlNode {
    std::string tag; // lowercase
    std::vector<std::pair<std::string, std::string>> attrs; // name lowercase, in document order
    std::vector<std::unique_ptr<XmlNode>> children;
    std::string text; // concatenated character data
    std::string dir;  // directory of the file this node came from (archive-relative, "xml/")
    // attribute names as written, where that isn't lowercase (a group's scripts get them so in onSetXuiParam:
    // Minus's GlowButton compares param == "xImage", case-sensitive as Wasabi's string ==)
    std::vector<std::pair<std::string, std::string>> raw_names;
    std::string raw_name(const std::string& lower) const {
        for (const auto& [k, v] : raw_names)
            if (k == lower) return v;
        return lower;
    }

    const std::string* attr(std::string_view name) const;
    std::string get(std::string_view name, std::string_view def = {}) const;
    int get_int(std::string_view name, int def = 0) const;
    bool has(std::string_view name) const { return attr(name) != nullptr; }
    void set(std::string_view name, std::string value);
    std::unique_ptr<XmlNode> clone() const;
};

// Parses a document; the result is a synthetic root ("#document") holding the top-level elements.
std::unique_ptr<XmlNode> parse_xml(const std::vector<uint8_t>& data, const std::string& dir);

// Utilities shared by the engine.
std::string to_lower(std::string s);
bool iequals(std::string_view a, std::string_view b);
std::string trim(std::string_view s);
int parse_int(std::string_view s, int def = 0);
double parse_double(std::string_view s, double def = 0);
bool parse_bool(std::string_view s, bool def = false);
std::vector<std::string> split(std::string_view s, char sep);

} // namespace wsz::modern
