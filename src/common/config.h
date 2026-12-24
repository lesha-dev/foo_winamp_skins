#pragma once

#include <functional>

#include "common/vis_options.h"

namespace wsz::config {
extern cfg_int window_x;
extern cfg_int window_y;
extern cfg_string skin_path;
extern cfg_string fallback_skin_path; // classic skin whose art stands in for parts a skin lacks (Winamp's built-in art); empty = none
extern cfg_bool random_skin;          // load a random skin from the skins folder...
extern cfg_bool random_skin_on_play;  // ...on each new track (else on startup)
extern cfg_string skins_folder;       // custom skins folder (classic and modern skins); empty = <profile>\winamp-skins
extern cfg_bool modern_engine;        // the modern engine runs (the skin in cfg_modern_skin_path), else the classic one (skin_path)
// Modern skins: what opens for Winamp's own Media Library, Video and AVS windows (skin buttons, Thinger):
// a UI element / Columns UI panel GUID, "" for nothing, or "default" (Album List, nothing, Spectrum).
extern cfg_string modern_window_library;
extern cfg_string modern_window_video;
extern cfg_string modern_window_vis;
// What the skin's album art (<albumart> objects) shows: as modern_window_*, "default" being Album Art.
extern cfg_string modern_window_albumart;
extern cfg_string modern_window_playlists; // <PlaylistDirectory>: the element shown in it ("default": Playlist Manager)
// Modern skins' window scale (prefs Modern > Scale): one for every window (Winamp's "Link all windows in all
// skins"), in thousandths, else each window's own (Engine::scale).
extern cfg_bool modern_scale_link;
extern cfg_bool modern_alt_fonts;            // Winamp's "Use the alternate fonts if the skin defines them" (altfont=)
extern cfg_bool modern_alt_fonts_keep_7bit;  // ..."Keep primary font in strings that contain only 7-bit characters"
extern cfg_int modern_scale;
// Modern skins' window opacity (prefs Modern > Opacity, the window menu's Opacity): one for every window (Winamp's
// "Link all windows in all skins"), in percent (10..100), else each window's own (Engine::opacity).
extern cfg_bool modern_opacity_link;
extern cfg_int modern_opacity;
// Modern skins' tooltips (prefs Modern > Tooltips style): 0 the skin's (wasabi.tooltip.group, Winamp's GroupTips; Windows'
// for skins without one), 1 Windows' (system). Shown at all only with the "tooltips" option.
extern cfg_int modern_tooltip_style;
extern cfg_bool time_remaining;
extern cfg_bool autoscroll;           // main window song title scrolls by itself
extern cfg_bool double_size;
extern cfg_bool shade;
extern cfg_float balance;            // use wsz::balance, which caches it for the audio thread
extern cfg_bool balance_dsp;          // use wsz::balance::set_enabled()
extern cfg_bool dim_titlebars;        // inactive windows show the dimmed titlebar
extern cfg_bool clutterbar;           // always show the clutterbar (else only while pressed)
extern cfg_bool oldschool_pl_buttons; // playlist menus: hold, pick on release (else click to open, click to pick)
extern cfg_bool tooltips;             // tooltips on the skinned windows
extern cfg_bool title_bitmap_font;    // main window title in the skin's text.bmp font (else playlist font)
extern cfg_bool title_font_alt;       // double size: draw the font title at full resolution
// Title formatting scripts (foobar2000 syntax). $num(%list_index%,0) is Winamp's unpadded position.
constexpr const char default_format_main[] = "[$num(%list_index%,0). ][%artist% - ]%title%[ '('%length%')']'  ***  '";
constexpr const char default_format_playlist[] = "$num(%list_index%,0). [%artist% - ]%title%";
constexpr const char default_format_playlist_shade[] = "$num(%list_index%,0). [%artist% - ]%title%"; // Winamp: the entry as listed
extern cfg_string format_main;           // main window song title
extern cfg_string format_playlist;       // playlist editor rows (track length stays right-aligned)
extern cfg_string format_playlist_shade; // playlist editor in windowshade mode
extern cfg_bool lock_ui;              // dragging any skinned window moves everything docked to it
extern cfg_bool playlist_view_skin_font; // hosted Playlist View uses the skin's playlist font
extern cfg_int pl_font_size;          // playlist font size (Winamp's "Font size"); rows are 3px taller
extern cfg_bool pl_skin_font;         // playlist font from the skin's pledit.txt, else pl_font
extern cfg_string pl_font;            // playlist font face when not the skin's
extern cfg_bool pl_font_smooth;       // playlist font antialiased (system smoothing), else crisp pixels
constexpr int pl_font_size_default = 10, pl_font_size_min = 5, pl_font_size_max = 40;
extern cfg_bool skin_cursors;         // mouse cursors from the skin's *.cur files
extern cfg_bool snap;                 // dock windows to each other / screen edges (Shift inverts while dragging)
extern cfg_int snap_distance;         // px
extern cfg_bool smooth_resize;        // playlist resizes per pixel instead of 25x29 steps
extern cfg_bool title_easter_egg;      // main window: titlebar.bmp's easter egg title bar, when the skin has one
extern cfg_bool double_size_all;      // Double size toggles all windows at once (else only the one it was used on)
extern cfg_bool eq_double;             // equalizer is double size
extern cfg_bool pl_double;             // playlist editor is double size
extern cfg_int balance_snap;          // percent around centre that snaps to 0
extern cfg_int vis_mode;
// Winamp classic vis options (Winamp defaults): analyzer style 0 normal / 1 fire / 2 line; scope style
// 0 dots / 1 lines / 2 solid; refresh = draw every Nth cycle (1..4); falloffs 0 slowest .. 4 fastest.
extern cfg_int vis_analyzer;
extern cfg_bool vis_thin_bands;
extern cfg_bool vis_peaks;
extern cfg_int vis_scope;
extern cfg_int vis_refresh;
extern cfg_int vis_falloff;
extern cfg_int vis_peak_falloff;
VisOptions vis_options();
void set_vis_options(const VisOptions& o);

extern cfg_bool eq_visible;
extern cfg_int eq_x, eq_y;
extern cfg_bool eq_shade;
extern cfg_bool eq_on;
extern cfg_bool eq_auto;
extern cfg_string eq_values;          // "preamp,b1..b10" slider values 0..100 (50 = 0 dB); use wsz::eq

extern cfg_bool pl_visible;
extern cfg_int pl_x, pl_y;
extern cfg_int pl_w, pl_h;            // legacy: size steps beyond the 275x116 minimum (25 / 29 px each)
extern cfg_int pl_width, pl_height;   // px beyond the 275x116 minimum; -1 = take the legacy steps
extern cfg_bool pl_shade;             // VisMode
extern cfg_bool pl_use_view;          // list area shows a playlist view element
extern cfg_blob pl_view_config;       // its configuration
extern cfg_guid pl_view_guid;         // a Columns UI playlist view; null: Default UI's Playlist View

extern cfg_blob element_windows;      // UI element windows: placement + element configuration (see MainWindow)

// Preferences pages applied: listeners (the modern UI) refresh what depends on the options.
void add_options_listener(const void* key, std::function<void()> fn);
void remove_options_listener(const void* key);
void notify_options_changed();
}
