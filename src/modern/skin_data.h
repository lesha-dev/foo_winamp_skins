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
    // Our <truetypefont> attributes (the system skin's, parts/skin.xml), not Wasabi's:
    bool system = false; // defined by the system skin (a stand-in for one of Winamp's own fonts); file is in it
    std::wstring face;   // face=: a Windows font by name instead of file=
    // size=: drawn through GDI at this many pixels (em), whatever the Text asks for; 0: the Text's fontsize
    int px = 0;
    int width = 0;        // width=: the characters' average width in pixels (GDI's lfWidth); 0: the font's own
    int antialias = -1;   // antialias=0/1: smoothing whatever the Text asks for; -1: the Text's
    bool faux_bold = false; // fauxbold=1: the regular font smeared 1 px to the right (Engine::draw_text's)
    int spacing = 0;      // spacing=: extra pixels between characters
    // charwidth= (the field above): every character advances this many pixels, its glyph centred in the cell (a
    // stand-in for one of Winamp's fixed-cell bitmap fonts); 0: the font's own advances
    int cap = 0;          // capheight=: its capitals' height: placed as a bitmap font's cell of cap + 1 rows
    // charheight= (the field above) and captop=: that cell's height and the row its capitals start on, as the
    // Winamp bitmap font it stands in for has them (titlebar-font.png: 11 rows, capitals from row 2)
    int cap_top = 0;
    bool uppercase = false; // uppercase=1: lowercase drawn as capitals (as Winamp's capitals-only bitmap fonts)
    // glyphcolor= / glyphgamma=: a stand-in for one of Winamp's bitmap fonts, whose glyphs keep their own color
    // (BitmapFont ignores the Text's color) through the bitmapfont's gammagroup only
    bool glyph_color_set = false;
    COLORREF glyph_color = RGB(255, 255, 255);
    std::string glyph_gamma;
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
    int gray = 0; // 1: max channel, 2: average, others none (as Winamp)
    bool boost = false;
};

struct GammaSet {
    std::string id;
    std::map<std::string, GammaGroup> groups; // lowercase id
    std::vector<std::string> order;           // the groups' ids in the skin's order, "general" (the set's general group) left out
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
    // Warnings that only tell what Winamp does too (a tag it doesn't make either): Host::log_debug's kind.
    const std::vector<std::string>& debug_warnings() const { return m_debug_warnings; }
    void warn_debug(std::string w) {
        if (m_debug_warnings.size() < 500) m_debug_warnings.push_back(std::move(w));
    }
    void warn(std::string w);
    // Definitions we don't apply ("param unknown: tag.attr", "param value: tag.attr=value"), merged into
    // the engine's report.
    const std::set<std::string>& gaps() const { return m_gaps; }

    // File by path relative to an XML file's directory, falling back to the skin root.
    const std::vector<uint8_t>* file(const std::string& path, const std::string& dir = {}) const;

    // Elements; ids case-insensitive, aliases followed.
    // limit: a document position (doc_end) - an id defined more than once takes its last definition before it
    // (a static layout's objects, built at </layout>: PaletteManager::getBitmapElement finds the last one read).
    const BitmapDef* bitmap_def(const std::string& id, size_t limit = SIZE_MAX) const;
    // The skin defines the element but its file doesn't load: Winamp shows its "bitmap not found" image instead
    // (wnd/bitmap.cpp: wasabi.bitmapnotfound, else xml/wasabi/window/error.png, 64x64).
    bool bitmap_missing(const std::string& id) const;
    // A bitmap element, or a file name used directly as image. Empty ref if unknown. themed false: as the file has
    // it, without the color theme (Wasabi's uncached SkinBitmap: requestSkinBitmap returns it before
    // applySkinFilters), for script Maps (SMap::loadMap)
    BitmapRef bitmap(const std::string& id_or_file, const std::string& dir = {}, size_t limit = SIZE_MAX,
                     bool themed = true) const;
    // Every image loaded so far (Engine::fallback_texture_area repaints the system skin's to find where they show).
    std::vector<Bitmap*> loaded_images() const {
        std::vector<Bitmap*> v;
        for (const auto& [k, img] : m_images)
            if (img) v.push_back(img.get());
        return v;
    }
    // This skin's themed copies of the system skin's bitmaps (bitmap(): our art through the skin's color theme);
    // file: only those of that system file
    std::vector<Bitmap*> themed_system_images(const std::string& file = {}) const {
        std::vector<Bitmap*> v;
        const std::string pre = "$system#" + file;
        for (const auto& [k, img] : m_images)
            if (img && k.rfind(pre, 0) == 0 && (!file.empty() ? k.compare(pre.size(), 1, "|") == 0 : true)) v.push_back(img.get());
        return v;
    }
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
    // def is one of the skin's groupdefs (not the system skin's, not made by the engine).
    bool owns_groupdef(const XmlNode& def) const;
    // Our system skin (parts/skin.xml in the repository; parts.h parts_path()), loaded once: what Winamp's own
    // system skin defines (its colors, fonts, the frame texture) and our own art (wsz.thinger.*), for skins that lack them.
    // bitmap(), font() and the colors fall back to it; defines_bitmap() and bitmap_def() are the skin's alone. Null without it.
    static const SkinData* system();
    // A font's file: from the system skin for its fonts.
    const std::vector<uint8_t>* font_file(const FontDef& d) const;
    // A node's end in document order (includes expanded): after all its descendants.
    size_t doc_end(const XmlNode& n) const;
    size_t doc_start(const XmlNode& n) const; // where its start tag is read (SIZE_MAX: not the skin's document)
    // GuiTree::enumGroupDefOfType: the groupdefs declaring windowtype=<type>, in definition order, each as its
    // latest definition of that id.
    std::vector<const XmlNode*> groupdefs_of_type(const std::string& type) const;
    // Registers a group definition made by the engine (kept alive by the skin).
    void add_groupdef(std::unique_ptr<XmlNode> def);
    // Groupdef id for a custom XUI tag (<groupdef xuitag="..."/>), or empty.
    std::string xui_group(const std::string& tag) const;
    // <accelerators section="..."><accelerator bind="Alt+F" action="..."/>: the action bound to a key string (Wasabi's
    // Keyboard names, "alt+f") in a section (LocalesManager::translateAccelerator, no case); null if none
    const std::string* accelerator(const std::string& section, const std::string& key) const;
    const std::vector<const XmlNode*>& containers() const { return m_containers; }
    // Containers nested in a dynamic one: no windows of their own, but a script can make them (Engine::new_container)
    const std::vector<const XmlNode*>& nested_containers() const { return m_nested_containers; }
    const std::vector<const XmlNode*>& scripts() const { return m_scripts; }
    // The skin's .maki files its XML loads somewhere, at startup or later (dev tools: Engine::check_script).
    // false: the other ones, leftovers nothing loads.
    std::vector<std::string> script_files(bool used_ones = true) const;

    const std::vector<GammaSet>& gamma_sets() const { return m_gamma_sets; }
    // Active color theme; empty = the first set.
    void set_gamma_set(const std::string& id);
    const std::string& gamma_set() const { return m_gamma; }
    // For the scripts' GammaSet / GammaGroup objects (GammaManagerAPI): a set's group by name ("general": its general
    // group, made when missing), null without the set or group; the n-th in the skin's order, the general group's id
    // for any n out of range; the number of groups (the general one aside).
    GammaGroup* gamma_group(const std::string& set, const std::string& group);
    std::string gamma_group_id(const std::string& set, int n) const;
    int gamma_group_count(const std::string& set) const;
    bool has_gamma_set(const std::string& set) const;
    void gamma_changed(); // a group's values set: the images filtered again

private:
    SkinData() = default;
    void expand(XmlNode& node, int depth);
    void collect(const XmlNode& node, bool top, bool in_container = false);
    // Winamp's own default skin is addressed as "@default/<path>" (@DEFAULTSKINPATH@, ../default/): not available.
    const std::vector<uint8_t>* raw(const std::string& path) const;
    void read_elements(const XmlNode& node);
    void read_groupdef(const XmlNode& def);
    std::string substitute(const std::string& s) const;
    std::string resolve(const std::string& file, const std::string& dir) const;
    const Bitmap* image(const std::string& path, const std::string& gammagroup) const;

    std::unique_ptr<Archive> m_archive;
    // @SKINSPATH@ (Winamp's skins folder): the folder this skin was loaded from, and the other skins opened there for
    // a file of theirs ("@skins/<name>/<path>"; null when that skin isn't there)
    std::wstring m_skins_dir;
    mutable std::map<std::string, std::unique_ptr<Archive>> m_other_skins;
    std::set<std::string> m_gaps;
    std::set<std::string> m_unsupported_tags;
    struct Accelerator {
        std::string section, bind, action; // section and bind lowercase
    };
    std::vector<Accelerator> m_accelerators;
    std::wstring m_file_name;
    std::unique_ptr<XmlNode> m_doc;
    SkinInfo m_info;
    std::vector<std::string> m_warnings, m_debug_warnings;
    std::map<std::string, BitmapDef> m_bitmaps;
    // ids defined more than once: every definition, with its node (start position in m_doc_pos)
    std::map<std::string, std::vector<std::pair<const XmlNode*, BitmapDef>>> m_bitmap_history;
    std::map<std::string, FontDef> m_fonts;
    std::map<std::string, ColorDef> m_colors;
    // A color element by lowercase id: the skin's, else the system skin's.
    const ColorDef* color_def(const std::string& key) const;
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
    std::vector<const XmlNode*> m_nested_containers;
    std::vector<const XmlNode*> m_scripts;
    std::vector<GammaSet> m_gamma_sets;
    std::string m_gamma;
    // image cache: path|gammagroup -> decoded (gamma applied)
    mutable std::map<std::string, std::shared_ptr<Bitmap>> m_images;
    mutable std::map<std::string, std::vector<std::string>> m_image_groups; // per file: its gamma groups in load order
    const SkinData* m_system = nullptr; // system(), for a skin; null in the system skin itself
    static std::unique_ptr<SkinData> load_archive(const std::wstring& path);
};

// Wasabi's Gradient (bfc/draw/gradient.cpp), shared by the Gradient object and the $gradient image generator.
struct GradientPoint {
    float pos;
    uint32_t argb; // straight (not premultiplied) 0xAARRGGBB, as parsed
};
// Gradient::setPoints: "pos=color;...", each color as SkinParser::parseColorAlpha
std::vector<GradientPoint> parse_gradient_points(const std::string& v);
// Gradient::renderGradient (reverse_colors set, as both users do): w x h premultiplied pixels from the points
// (already sorted and filtered), "linear" or "circular" (any other mode: only the blank fill).
std::vector<uint32_t> render_gradient(int w, int h, const std::vector<GradientPoint>& pts, float x1, float y1, float x2, float y2,
                                      const std::string& mode, bool antialias);

} // namespace wsz::modern
