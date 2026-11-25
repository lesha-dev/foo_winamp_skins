#pragma once
// Parsed modern skin: includes expanded, element tables (bitmaps, fonts, colors), group definitions,
// containers and skin-level scripts.

#include "modern/archive.h"
#include "modern/surface.h"
#include "modern/xml.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace wsz::modern {

struct BitmapDef {
    std::string file; // resolved archive path
    int x = -1, y = -1, w = -1, h = -1;
    std::string gammagroup;
};

struct FontDef {
    bool bitmap = false;
    std::string file; // resolved archive path
    std::string element; // bitmapfont: file= as written (a bitmap element id when no such file)
    int charwidth = 0, charheight = 0, hspacing = 0, vspacing = 0;
};

struct CursorDef {
    std::string bitmap; // bitmap element id or file
    std::string dir;    // XML file's directory, for a file name
    int hotspot_x = 0, hotspot_y = 0;
};

struct ColorDef {
    COLORREF color = 0;
    std::string gammagroup;
};

struct GammaGroup {
    int r = 0, g = 0, b = 0; // -4096..4096, like Winamp's color themes
    int gray = 0; // 1: max channel, 2: average
    bool boost = false;
};

struct GammaSet {
    std::string id;
    std::map<std::string, GammaGroup> groups; // lowercase id
};

struct SkinInfo {
    std::string name, version, comment, author, email, homepage, screenshot;
    // Name and version, "by" author, e-mail, homepage, then the comment; \n line breaks.
    std::string text() const;
};

class SkinData {
public:
    // Loads and parses the skin. Throws std::runtime_error when skin.xml is missing or unreadable.
    static std::unique_ptr<SkinData> load(const std::wstring& path);

    const SkinInfo& info() const { return m_info; }
    // Skin file/folder name without extension (Winamp's getSkinName()).
    const std::wstring& file_name() const { return m_file_name; }
    // <WinampAbstractionLayer version=...> of skin.xml (Winamp's skin_getVersion()); 0 when absent.
    double format_version() const { return m_format_version; }
    const std::vector<std::string>& warnings() const { return m_warnings; }
    void warn(std::string w);
    // Definitions we don't apply ("param unknown: tag.attr", "param value: tag.attr=value"), merged into
    // the engine's report.
    const std::set<std::string>& gaps() const { return m_gaps; }

    // File by path relative to an XML file's directory, falling back to the skin root.
    const std::vector<uint8_t>* file(const std::string& path, const std::string& dir = {}) const;

    // Elements; ids case-insensitive, aliases followed.
    const BitmapDef* bitmap_def(const std::string& id) const;
    // A bitmap element, or a file name used directly as image. Empty ref if unknown.
    BitmapRef bitmap(const std::string& id_or_file, const std::string& dir = {}) const;
    const FontDef* font(const std::string& id) const;
    const CursorDef* cursor(const std::string& id) const;
    // A color element or a literal "r,g,b"; false if neither.
    bool color(const std::string& id_or_rgb, COLORREF& out) const;
    // A color through the active color theme's gamma group (plus its general group), as Winamp filters colors.
    COLORREF filter_color(COLORREF c, const std::string& gammagroup) const;
    GammaGroup gamma_for(const std::string& gammagroup) const;
    // Applies the active color theme's gamma group to an image of our own (as to the skin's bitmaps).
    void apply_theme(Bitmap& b, const std::string& gammagroup) const;
    // A skin color through the color theme: the color's own gammagroup, else default_group.
    bool themed_color(const std::string& id, COLORREF& out, const std::string& default_group) const;
    // A list's background through the color theme: an explicit list color, else the average of the
    // list background bitmap Winamp tiles ("Display Backgrounds"), else def in that group.
    COLORREF list_background(COLORREF def) const;
    // Button text: the skin's button text color through the theme, or a light one when that wouldn't
    // read on the face (e.g. the darker pressed face).
    COLORREF button_text() const; // Wasabi's button label color (wasabi.button.text)
    // Average opaque color of a skin bitmap (as themed); false when it has none.
    bool bitmap_average(const std::string& id, COLORREF& out) const;

    // The skin defines that bitmap itself (bitmap() also gives ours for Winamp's own window texture).
    bool defines_bitmap(const std::string& id) const { return bitmap_def(id) != nullptr; }
    const XmlNode* groupdef(const std::string& id) const;
    // The definition of that id as the parser had it at a point of the document (Wasabi builds a static
    // container's layout at its </layout>: GuiTree::getGroupDef then knows the groupdefs read so far): the last
    // one starting before `pos` (a doc_end()); none yet: nullptr.
    const XmlNode* groupdef_before(const std::string& id, size_t pos) const;
    // The skin's previous groupdef of def's id (Wasabi's GuiTree::getGroupDefAncestor), or null.
    const XmlNode* groupdef_ancestor(const XmlNode& def) const;
    // The loaded images made from the fallback skin (provide_default_font, provide_title_font: fonts Winamp has
    // as its own art), for Engine::fallback_texture_area.
    std::vector<std::shared_ptr<Bitmap>> fallback_images() const;
    // A node's end in document order (includes expanded): after all its descendants.
    size_t doc_end(const XmlNode& n) const;
    // GuiTree::enumGroupDefOfType: the groupdefs declaring windowtype=<type>, in definition order, each as its
    // latest definition of that id.
    std::vector<const XmlNode*> groupdefs_of_type(const std::string& type) const;
    // Registers a group definition made by the engine (kept alive by the skin).
    void add_groupdef(std::unique_ptr<XmlNode> def);
    // Groupdef id for a custom XUI tag (<groupdef xuitag="..."/>), or empty.
    std::string xui_group(const std::string& tag) const;
    const std::vector<const XmlNode*>& containers() const { return m_containers; }
    const std::vector<const XmlNode*>& scripts() const { return m_scripts; }

    const std::vector<GammaSet>& gamma_sets() const { return m_gamma_sets; }
    // Active color theme; empty = the first set.
    void set_gamma_set(const std::string& id);
    // Winamp's system skin defines the bitmap font wasabi.font.default (fonts/default-font.png: the top 155x18 of
    // its classic text.bmp, white glyphs on transparent). A skin that doesn't define it gets it from the fallback
    // classic skin's text.bmp (its raw file); without one, or without its text.bmp, it stays the TrueType default.
    void provide_default_font(const std::vector<uint8_t>* text_bmp);
    // Winamp's studio.component.title (its system skin's fonts/titlebar-font.png: 10x11 cells, hspacing -3), when
    // the skin doesn't define it: the fallback classic skin's gen.bmp title letters (gen_bmp: its raw file), A-Z
    // only (other characters blank); without one it stays the TrueType default.
    void provide_title_font(const std::vector<uint8_t>* gen_bmp);
    const std::string& gamma_set() const { return m_gamma; }

private:
    SkinData() = default;
    void expand(XmlNode& node, int depth);
    void collect(const XmlNode& node, bool top, bool in_container = false);
    // Winamp's own default skin is addressed as "@default/<path>" (@DEFAULTSKINPATH@, ../default/): not available.
    const std::vector<uint8_t>* raw(const std::string& path) const;
    void read_elements(const XmlNode& node);
    std::string substitute(const std::string& s) const;
    std::string resolve(const std::string& file, const std::string& dir) const;
    const Bitmap* image(const std::string& path, const std::string& gammagroup) const;

    std::unique_ptr<Archive> m_archive;
    std::set<std::string> m_gaps;
    std::set<std::string> m_unsupported_tags;
    std::wstring m_file_name;
    std::unique_ptr<XmlNode> m_doc;
    SkinInfo m_info;
    std::vector<std::string> m_warnings;
    std::map<std::string, BitmapDef> m_bitmaps;
    std::map<std::string, FontDef> m_fonts;
    std::map<std::string, ColorDef> m_colors;
    std::map<std::string, CursorDef> m_cursors;
    std::map<std::string, std::string> m_aliases;
    double m_format_version = 0;
    std::map<std::string, const XmlNode*> m_groupdefs;
    std::map<std::string, std::vector<std::pair<size_t, const XmlNode*>>> m_groupdef_history; // every definition, by start
    std::map<const XmlNode*, std::pair<size_t, size_t>> m_doc_pos; // start, end in document order
    std::vector<const XmlNode*> m_typed_groupdefs; // with a windowtype, in definition order
    std::vector<std::unique_ptr<XmlNode>> m_added; // add_groupdef
    std::map<std::string, std::string> m_xuitags;
    std::vector<const XmlNode*> m_containers;
    std::vector<const XmlNode*> m_scripts;
    std::vector<GammaSet> m_gamma_sets;
    std::string m_gamma;
    // image cache: path|gammagroup -> decoded (gamma applied)
    mutable std::map<std::string, std::shared_ptr<Bitmap>> m_images;
    std::map<std::string, Bitmap> m_generated; // "$fallback#..." images (provide_default_font)
};

} // namespace wsz::modern
