#pragma once
// What the modern skin engine needs from the application: player state and actions, settings storage,
// windows. The foobar2000 UI and the test harness implement it.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace wsz::modern {

class Container;
class Layout;
class GuiObject;
class Menu;

class Host {
public:
    virtual ~Host() = default;

    // Player
    virtual int play_status() { return 0; } // 1 playing, -1 paused, 0 stopped
    // The now-playing track's album art (AlbumArtLayer): 1 loaded, 0 none, -1 still loading
    virtual int album_art_state() { return 0; }
    virtual int position_ms() { return 0; }
    virtual int length_ms() { return -1; }
    virtual std::wstring title() { return {}; }
    // System.getPlayItemString (gen_ff core_getCurrent): the current item's playstring, its file path or URL
    virtual std::wstring play_item_string() { return {}; }
    // System.getDecoderName (gen_ff core_getDecoderName): the name of the decoder that plays "hi.<arg>" (an extension
    // or a file name); empty when none does
    virtual std::wstring decoder_name(const std::wstring& /*ext_or_file*/) { return {}; }
    // System.getCurrentTrackRating / setCurrentTrackRating (Winamp's IPC_GETRATING / IPC_SETRATING): the current
    // track's rating, 0 (none) to 5
    virtual int track_rating() { return 0; }
    virtual void set_track_rating(int) {}
    // The application's name and version (gen_ff's main_getVersionString: a SongTicker with no current entry).
    virtual std::wstring version_string() { return L"Winamp 5.9.2 Build 10042"; }
    // System.switchSkin (gen_ff: IPC_SETSKINW with the name): the skin of that name in the skins folder replaces this
    // one, after the script returns; nothing when there's none
    virtual void switch_skin_named(const std::wstring& /*name*/) {}
    virtual std::wstring song_info() { return {}; } // "128kbps stereo 44.1kHz"
    virtual int bitrate() { return 0; }    // kbps
    virtual int samplerate() { return 0; } // Hz
    virtual int channels() { return 0; }
    virtual std::wstring metadata(const std::wstring& /*field*/) { return {}; }
    // Winamp's "PE_Info" text feed (Text display="PE_Info"): the playlist's selected/total length, "0:20/1:26"
    virtual std::wstring playlist_info() { return {}; }
    virtual int volume() { return 255; } // 0..255
    virtual void set_volume(int) {}
    virtual int balance() { return 0; } // -127..127
    virtual void set_balance(int) {}
    virtual void seek_ms(int) {}
    virtual bool shuffle() { return false; }
    virtual void set_shuffle(bool) {}
    virtual int repeat() { return 0; } // 0 off, 1 all, -1 track
    virtual void set_repeat(int) {}
    // Wasabi config items (cfgattrib="{guid};name", lowercase): false when not ours (cfg_attrib_supported).
    virtual bool cfg_attrib(const std::string& /*key*/, int& /*value*/) { return false; }
    virtual void set_cfg_attrib(const std::string& /*key*/, int /*value*/) {}
    virtual bool eq_enabled() { return false; }
    virtual void set_eq_enabled(bool) {}
    virtual int eq_band(int /*band 0..9*/) { return 0; } // -127..127
    virtual void set_eq_band(int, int) {}
    virtual int eq_preamp() { return 0; }
    virtual void set_eq_preamp(int) {}
    virtual int playlist_index() { return 0; }
    virtual int playlist_length() { return 0; }
    virtual std::wstring playlist_item_title(int) { return {}; }
    virtual int playlist_item_length_ms(int) { return -1; }
    virtual std::wstring playlist_item_file(int) { return {}; } // the entry's path (a file system path for local files)
    // PlEdit of a script that walks the playlist (PlEdit.getNumTracks: a search box, a playlist of the skin's own): the
    // displayed playlist, the one its rows, moves and removals must match. Winamp has just one; the others above are
    // the playing one's. Out of range: nothing.
    virtual int pledit_count() { return 0; }
    virtual int pledit_index() { return 0; } // -1: the playing track is in another playlist
    virtual std::wstring pledit_title(int) { return {}; }
    virtual std::wstring pledit_file(int) { return {}; }
    // PlEdit.getMetaData: a field of the entry's file, as System.getMetadataString's (metadata())
    virtual std::wstring pledit_metadata(int, const std::wstring& /*field*/) { return {}; }
    virtual void pledit_play(int) {}
    virtual void pledit_show(int) {}
    virtual void pledit_remove(int) {}
    virtual void pledit_move(int /*from*/, int /*to*/) {}
    virtual void pledit_enqueue(const std::wstring& /*location*/) {} // added at the end, at once (Winamp's enqueueFile)
    virtual void clear_playlist() {}
    // The player's playlists (gen_ff's PlDir lists Winamp's): name, item count, total length in seconds.
    struct PlaylistEntry {
        std::wstring name;
        int items = 0, seconds = 0;
    };
    virtual std::vector<PlaylistEntry> playlists() { return {}; }
    // Changes whenever playlists() would give something else.
    virtual int playlists_revision() { return 0; }
    virtual int active_playlist() { return -1; }
    virtual void activate_playlist(int) {}
    // gen_ff's PlDir: playItem / a double-click (Winamp's playFile of the playlist: it becomes the current list and
    // plays from its start), enqueueItem (enqueueFile: its entries added to the current list), renameItem
    virtual void play_playlist(int) {}
    virtual void enqueue_playlist(int) {}
    virtual void rename_playlist(int, const std::wstring&) {}
    // Spectrum (75 bands, 0..1) and waveform (576 samples, -1..1); false when not playing.
    // Winamp's analyser data (export_sa_get): 75 spectrum values 0..255 plus the first scope value again
    // (spec[75]), and 75 scope values (-16..16). False (all 0) while stopped.
    virtual bool sa_data(int* /*spec76*/, int* /*scope75*/) { return false; }
    virtual int vu_meter(bool /*right*/) { return 0; } // 0..255

    // Winamp-style actions from buttons and scripts: PLAY, PAUSE, STOP, PREV, NEXT, EJECT, CLOSE,
    // MINIMIZE, TOGGLE (param: window), MENU, PREFS, ... `param` as given in the skin.
    virtual void action(const std::string& /*action*/, const std::string& /*param*/, Layout* /*from*/) {}
    // PE_Add/Rem/Sel/Misc/List (gen_ff's playlist editor button menus): menu 0..4 at the button, `at` in
    // layout coordinates of `from`.
    virtual void playlist_menu(int /*menu*/, Layout* /*from*/, const RECT& /*at*/) {}
    // The layout's snap_adjust changed.
    virtual void snap_adjust_changed(Layout& /*l*/) {}
    // Layout.beforeRedock / redock: the windows docked to the layout follow its snap edges' change in between.
    // target: the layout's own gotoTarget record (GuiObjectI::redock: before at gotoTarget, redock after
    // onTargetReached or at cancelTarget), apart from the script's (Layout::redock).
    // Wasabi's Menu objects (XuiMenu::spawnMenu): the player menu m.menu names, under m, once the click that asked
    // for it is done; close_menu closes the open one; menu_step (Menu.nextMenu / previousMenu: +1 / -1) moves the
    // open menu to its next= / prev= Menu.
    // A container switched from old to now (Container::switchToLayout's WindowTracker::layoutChanged): the windows
    // docked to the old layout follow the new one's edges, as a redock from one to the other
    virtual void layout_switched(Layout& /*old*/, Layout& /*now*/) {}
    virtual void open_menu(Menu& /*m*/) {}
    // PE_ListOfLists: the playlists to switch to, in a menu at r's top left (layout coordinates)
    virtual void playlists_popup(Layout& /*l*/, const RECT& /*r*/) {}
    // A button's MENU:WA5:* action: that menu (menu_supported's name) under r (layout coordinates)
    virtual void player_menu(const std::string& /*menu*/, Layout& /*l*/, const RECT& /*r*/) {}
    virtual void close_menu() {}
    virtual void menu_step(int /*dir*/) {}
    virtual void before_redock(Layout& /*l*/, bool /*target*/) {}
    virtual void redock(Layout& /*l*/, bool /*target*/) {}
    // LayoutStatus.callme(name): its command button of that name pushed (StatusBar::fakeButtonPush), if it has one.
    virtual void status_command(GuiObject& /*status*/, const std::wstring& /*name*/) {}
    // The widths of the command button bars the UI puts in a LayoutStatus at its left and right (StatusBar's
    // bbleft / bbright): its background (wasabi.statusbar) lies between them.
    virtual std::pair<int, int> status_button_widths(const GuiObject& /*status*/) { return {0, 0}; }

    // Persistent script storage (getPrivateString/Int and friends).
    virtual std::wstring get_private(const std::wstring&, const std::wstring&, const std::wstring& def) { return def; }
    virtual void set_private(const std::wstring&, const std::wstring&, const std::wstring&) {}

    // Windows: one per visible layout.
    virtual void show_layout(Layout*) {}
    virtual void hide_layout(Layout*) {}
    // The layout's container is destroyed (Engine::destroy_container): its window goes for good.
    virtual void forget_layout(Layout*) {}
    // Whether a container opens when the skin starts: its saved state, else the skin's default_visible.
    virtual bool initial_visible(const std::string& /*container_id*/, bool def) { return def; }
    // The layout a window showed last time (Wasabi keeps it per container); empty: the first one.
    virtual std::string initial_layout(const std::string& /*container_id*/) { return {}; }
    // Where a layout opens (its saved place, else its container's default), set before the scripts start, as
    // Wasabi's Layout::loadSavedState: GC's script places its playlist at the main window's getLeft() + 70.
    virtual void initial_place(Layout&) {}
    // The size a layout reopens at (saved), applied at its first show before its first onResize, as Wasabi's
    // Layout::loadSavedState sizes the window before it's shown: Winamp_Modern's drawer script reads the open state
    // of its video/vis drawer from that first onResize (taller than 280: open). False: its own size.
    virtual bool saved_size(Layout&, int& /*w*/, int& /*h*/) { return false; }
    virtual void invalidate(Layout*) {}
    // Only that area of the layout (its coordinates) to draw again (Engine::invalidate_area, Engine::render_area);
    // a host that draws whole layouts takes it as the layout.
    virtual void invalidate_area(Layout* l, const RECT&) { invalidate(l); }
    // Whether the layout's window is the active one (Wasabi's BaseWnd::isActive): its objects then paint with
    // their active alpha, else with their inactive one (inactiveAlpha=).
    virtual bool layout_active(const Layout&) { return true; }
    // A script's setFocus on a layout (BaseWnd::setFocus: SetFocus on its window, which activates and raises it).
    virtual void focus_layout(Layout&) {}
    virtual void layout_geometry_changed(Layout*) {} // position or size changed by the skin
    virtual void color_theme_changed() {} // after the skin's windows were recolored
    virtual bool autoscroll_title() { return true; } // the song title scrolls by itself
    virtual int balance_snap() { return 0; }         // % around center a dragged balance snaps to it
    virtual POINT cursor_pos() { return {0, 0}; }
    virtual RECT viewport() { return {0, 0, 1920, 1080}; }
    // the primary screen's size (System.getMonitorWidth/Height: GetSystemMetrics in Wasabi)
    virtual SIZE screen_size() { return {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)}; }
    virtual RECT viewport_at(POINT) { return viewport(); } // the work area of the monitor at (nearest to) a point
    // the whole monitor at (nearest to) a point (Wasabi::Std::getViewport with full=1)
    virtual RECT monitor_at(POINT) { return viewport(); }
    // the monitor of a layout's window (nearest to it), its work area or (full) the whole monitor; no layout: the
    // monitor at 0,0 (System.getViewport*/getMonitor*FromGuiObject)
    virtual RECT screen_of(const Layout* /*l*/, bool /*full*/) { return viewport(); }
    // Windows' display scaling (1.0 at 100%, 1.5 at 150%): the windows are drawn that much larger, and the
    // scripts see screen coordinates divided by it, as Winamp sees them when Windows enlarges it.
    virtual double dpi_scale() { return 1.0; }
    // Window scales (Engine::scale): whether all windows share one (prefs Modern > Scale, "Link all windows",
    // as Winamp's "Link all windows in all skins"), and that one (saved for every skin).
    virtual bool scale_linked() { return true; }
    virtual double linked_scale() { return 1.0; }
    virtual void set_linked_scale(double) {}
    // Window opacity (Engine::opacity): whether all windows share one (prefs Modern > Opacity, "Link all windows"), and
    // that one in percent (10..100, saved for every skin).
    virtual bool opacity_linked() { return true; }
    virtual int linked_opacity() { return 100; }
    virtual void set_linked_opacity(int) {}
    // An opacity changed (Engine::set_opacity): the shown windows presented again.
    virtual void opacity_changed() {}
    // A scale changed (Engine::set_scale): redraw and resize the windows of `c`, or every window (null).
    virtual void scale_changed(Container* /*c*/) {}
    virtual void navigate_url(const std::wstring&) {}
    virtual void set_clipboard_text(const std::wstring&) {} // the harness leaves the desktop's clipboard alone
    // Winamp's font options: "Use the alternate fonts if the skin defines them" (texts' altfont=, ...) and "Keep primary
    // font in strings that contain only 7-bit characters".
    virtual bool alt_fonts() { return false; }
    virtual bool alt_fonts_keep_7bit() { return true; }
    // System.playFile: clears the playlist, adds the location (a URL or a file path) and plays it.
    virtual void play_file(const std::wstring& /*location*/) {}
    // System.playFile of a file inside the skin (path relative to the skin root): written out, then as play_file.
    virtual void play_skin_file(const std::string& /*rel_path*/, const std::vector<uint8_t>& /*data*/) {}
    // System.enqueueFile of a file inside the skin: written out the same way, then added to the playlist (pledit_enqueue)
    virtual void enqueue_skin_file(const std::string& /*rel_path*/, const std::vector<uint8_t>& /*data*/) {}
    // System.messageBox: flags are Wasabi's MSGBOX_* buttons (OK 1, Cancel 2, Yes 4, No 8, All 16, Next 32,
    // Previous 64; 0 = OK); ask_not_anymore adds "Do not show this message anymore", not_anymore tells if it was
    // ticked. Returns the button pressed, 0 (MSGBOX_ABORTED) when closed or not shown.
    virtual int message_box(const std::wstring& /*text*/, const std::wstring& /*title*/, int /*flags*/, bool /*ask_not_anymore*/,
                            bool& /*not_anymore*/) { return 0; }
    virtual bool is_minimized() { return false; }
    // System.isAppActive (Winamp: the foreground window is its main window or one of the skin's windows)
    virtual bool is_app_active() { return true; }
    // System.restoreApplication / activateApplication (Winamp: SW_RESTORE / SetForegroundWindow on its main window)
    virtual void restore_application() {}
    // System.minimizeApplication (Winamp: SW_MINIMIZE on its main window: the MINIMIZE button's)
    virtual void minimize_application() {}
    virtual void activate_application() {}

    // ComponentBucket (Winamp's Thinger): the windows it offers. id names the icon (the skin's
    // winamp.thinger.<id>[.hilited/.selected] bitmaps, else our own); name is the hover text;
    // active = the window is open.
    struct BucketItem {
        std::string id;
        std::wstring name;
        bool active = false;
    };
    virtual std::vector<BucketItem> bucket_items() { return {}; }
    virtual void bucket_click(const std::string& /*id*/) {}

    virtual void log(const std::string&) {}
    // What only explains Winamp's own behaviour (a gap skipped by decision, a null Winamp's scripts get too, a tag or
    // function Winamp 5 has nothing for either): no use in a release build's console; the harness reports it
    // (skins_report.py: ignored, inert, typo in UNSUPPORTED.txt).
    virtual void log_debug(const std::string&) {}
};

} // namespace wsz::modern
