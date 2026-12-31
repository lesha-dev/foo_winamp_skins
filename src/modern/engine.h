#pragma once
// Modern skin runtime: instantiates containers/layouts from the parsed skin, runs scripts, timers and
// animations. Platform windows are the host's business.

#include "modern/gui.h"
#include "modern/host.h"
#include "modern/script.h"
#include "modern/skin_data.h"

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace wsz::modern {

// The font id of an edit box's text: the stock ANSI_VAR_FONT that Wasabi's EditWnd gives its edit control, drawn
// with GDI whatever renderer the skin's texts use (EditBox::paint)
inline constexpr const char* kEditStockFont = "\x01ansi_var_font";

class Timer;

// Winamp's own windows as TOGGLE parameters ("pl", "guid:ml", "{6B0EDF80-...}", ...): "pledit", "eq",
// "library", "vis", "video", "preferences" or "about"; empty for anything else (a container id).
std::string window_alias(std::string param);
// gen_ff's GUID of one of Winamp's own windows (window_alias "pledit", "library", "vis", "video") as Wasabi passes it to
// scripts (nsGUID::toChar, "{F0816D7B-...}"); empty for any other.
std::string component_guid(const std::string& alias);

class Engine {
public:
    Engine(Host& host, std::unique_ptr<SkinData> skin);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Builds containers and runs the scripts' onScriptLoaded; shows default-visible containers.
    void start();
    // Wasabi's SkinParser::centerSkin on a skin's first load (the UI's center_skin): the shift that centres the box
    // around every container at its default position (getSkinRect; its current layout sized by size_of, a negative
    // size leaves it out) in the work area wa.
    POINT center_shift(const RECT& wa, const std::function<SIZE(const Layout&)>& size_of) const;
    // A window's scale (Wasabi's render ratio; Layout.setScale, the window menu's Scaling, a scale grip): it's drawn
    // at it times Windows' display scaling. Linked (Host::scale_linked): one for every window, the host's. Else each
    // container's own, its layouts sharing it (Winamp's "WindowShade scale follows Normal Window Scale", on by
    // default), saved per skin, the linked one until set. Null: the linked one.
    double scale(const Layout* l) const;
    void set_scale(Layout* l, double s, bool script = false);
    // Host::scale_linked changed: unlinking keeps every window at the linked scale (as Winamp's layouts keep
    // their ratio).
    void scale_link_changed();
    // A window's opacity, as Wasabi's AlphaMgr: a noparent=1 window its own alpha (alpha=, a script's setAlpha: the
    // notifier's fade); any other the user's opacity (0..255), linked (Host::opacity_linked: one for every window,
    // the host's) or the layout's own (Winamp's Layout setAlpha from the window menu, saved per skin, container and
    // layout; the linked one until set). opacity_pct: that user opacity in percent (10..100). Null: the linked one.
    int opacity(const Layout* l) const;
    int opacity_pct(const Layout* l) const;
    void set_opacity(Layout* l, int pct);
    // Host::opacity_linked changed: unlinking keeps every window at the linked opacity (as Scale's).
    void opacity_link_changed();
    // Host::alt_fonts* changed: texts sized and drawn again.
    void fonts_changed();
    // Screen coordinates between the screen's pixels and the scripts' (divided by Windows' display scaling).
    int to_script(int screen) const { return int(std::lround(screen / m_host.dpi_scale())); }
    int from_script(int v) const { return int(std::lround(v * m_host.dpi_scale())); }
    // onScriptUnloading, windows hidden, objects released.
    void stop();

    Host& host() { return m_host; }
    SkinData& skin() { return *m_skin; }
    const std::vector<Ref<Container>>& containers() const { return m_containers; }
    Container* find_container(const std::string& id) const;
    Container* new_container(const std::string& id);
    // Wasabi's GroupTips (the skinned tooltip): the skin's wasabi.tooltip.group as a window of its own above the mouse
    // (screen point), its tooltip.text set to the text; false when the skin has no such group (then Windows' tooltip).
    bool has_tooltip_group() const;
    // System.newGroupAsLayout: a groupdef made a layout of its own (in a container of its own), hidden until shown;
    // the script may delete it. Null without that groupdef.
    Layout* new_group_layout(const std::string& group);
    // A layout's lockto= / owner= target ("<container>,<layout>"), if it exists (and isn't the layout itself).
    Layout* locked_to(const Layout& l) const;
    // The scripts' say when one of Winamp's own windows (component_guid) is toggled (SkinEmbedder::toggle): a script
    // cancels the show or the hide (System.onGetCancelComponent, ScriptObjectManager::checkAbortShowHideWindow), or
    // names the WindowHolder to show it in (System.onLookForComponent, getSuitableWindowHolderFromScript: its layout
    // shown, the holder then showing that window, claimed_alias). is_open: the window is open now (one a script took
    // counts as open too, and its hide closes that holder's container, not the main one).
    enum class ComponentHook { none, cancelled, hosted, closed };
    ComponentHook hook_component_toggle(const std::string& alias, bool is_open);
    // One of Winamp's windows (window_alias: pledit, vis, video, library...) shown: in a visible WindowHolder of a
    // shown layout (hold= / param=, or a script's onLookForComponent one), or as a shown window of its own.
    bool component_visible(const std::string& alias) const;
    // Container::containerCallback (CONT_CB_VISIBLE / HIDDEN) to every Button (Button::onShowWindow /
    // onHideWindow): one whose param= is the container's id, or the GUID of a component in it, activated or not
    // (setActivatedButton: on a change redrawn and onActivate). Nothing when a button is made: -MfS3-'s LEDs.
    void notify_window_toggled(Container& c, bool shown);
    // Hides it: its holders (as a script's hide()) and its own window.
    void hide_component(const std::string& alias);
    // Winamp's playlist shown in one of the skin's WindowHolders (one in view, in a shown layout): open there, as
    // Winamp's in the holder it went to (Tuneup_v1's InlinePL; its PL button then closes it).
    bool playlist_in_holder() const;
    // The window a script's onLookForComponent gave this holder (an alias), else empty.
    std::string claimed_alias(const GuiObject* holder) const;
    Layout* owner_of(const Layout& l) const;
    bool open_tooltip(const std::wstring& text, POINT mouse);
    void close_tooltip();
    Layout* tooltip_layout() const { return m_tooltip && !m_tooltip->layouts.empty() ? m_tooltip->layouts.front().get() : nullptr; }
    // Container::close of a dynamic container (SkinEmbedder::destroyContainer, deferred): hidden now, its windows
    // and objects gone at the next tick
    void destroy_container(Container* c);
    // A groupdef as the object being built sees it: while a static container's layout is built, as Wasabi had it
    // at that </layout> (SkinData::groupdef_before), else its latest definition.
    const XmlNode* groupdef(const std::string& id) const;
    // A window for a host component (a foobar2000 UI element): a new copy of the skin's generic container
    // (hold="@all@", "resizable_status" preferred, as Winamp picks it), or else a standard frame around a
    // WindowHolder built here. Hidden; an existing one with that id is returned as is.
    // status: with the frame's status bar (Winamp's "resizable_status", e.g. for the playlist's buttons),
    // else without one.
    Container* open_component(const std::string& id, const std::wstring& name, bool status = false);

    // Seconds since start (monotonic).
    double now() const;
    // Tests: a simulated clock that only moves with advance_clock() (negative = the real clock). It also fixes
    // what scripts read as the time of day, date, tick count and random numbers, so renders are repeatable.
    void use_simulated_clock();
    // With the simulated clock: the time of day at its start (12:00 by default), e.g. a Winamp capture's.
    void set_simulated_start(int time_of_day_ms) { m_sim_start_ms = time_of_day_ms; }
    // System.getTimeOfDay (ms since midnight), getDate (Unix seconds), getTickCount: the real ones, or on the
    // simulated clock 2026-01-01 12:00:00 local plus the simulated time.
    int time_of_day_ms() const;
    // vcpu_getTimeOfDay's statics (time_of_day_ms)
    mutable int m_tod_lastv = 0, m_tod_total = 0;
    mutable uint32_t m_tod_lasttc = 0;
    int unix_time() const;
    // System.getDate*'s fields of a getDate time (Wasabi: localtime). The simulated and set clocks' getDate holds
    // their time of day as UTC, so theirs are read in UTC (the clock's hour, not shifted by the time zone).
    tm date_fields(int t) const;
    int tick_count() const;
    // Maki's System.random: Winamp's is the C runtime's rand() (seeded with the time at Wasabi's start); this is the
    // same generator (214013 / 2531011, 15 bits), seeded with the time, or 1 on a test clock (the simulated one, or
    // use_virtual_time), where the test Winamp's gen_skintest seeds gen_ff's rand with 1 too.
    int random();
    // Tests in the real UI: the time of day starts at time_of_day_ms now and runs on (2026-01-01 as the date); on
    // the virtual time (use_virtual_time) with it, standing still where it does, as a skin's clock does in the
    // test Winamp (it redraws on a timer, and the timers stand still there).
    void set_wall_clock(int time_of_day_ms) {
        m_wall_ms = time_of_day_ms;
        m_wall_at = m_virt ? now() : real_now();
    }
    // Tests in the real UI ("/winamp_skin_time:", as the test Winamp's gen_skintest virtual clock): timers,
    // animations, tickers and getTickCount on a virtual time that stands at 0 from here (the skin loads and its
    // scripts start at 0) until advance_virtual_time; the time of day stays real (set_wall_clock).
    void use_virtual_time();
    // From the virtual time now on at the real pace up to to_seconds, and standing still there (< 0: on and on).
    void advance_virtual_time(double to_seconds);
    bool virtual_time() const { return m_virt; }
    void advance_clock(double seconds) { if (m_sim_now >= 0) m_sim_now += seconds; }
    // Timers, animations, tickers; call often (~every 10-20 ms). Returns the earliest next deadline.
    void tick();

    // Draws a layout (premultiplied ARGB, layout size; at most max_w x max_h when given, its top left part).
    void render(Layout& l, Surface& s, int max_w = 0, int max_h = 0);
    // Draws again only the area (layout coordinates) of a surface render last drew of the layout at its size: the
    // same pixels there as a whole render. False (nothing drawn) when the surface isn't at the layout's size.
    bool render_area(Layout& l, Surface& s, const RECT& area);
    // An object's own area to draw again (its rect: what it draws stays inside it), not the whole window: for
    // objects redrawn many times a second (visualizers, a seeker's thumb). See Host::invalidate_area.
    void invalidate_area(GuiObject* o);
    // For the skin tests: where our stand-ins for Winamp's own art show in the layout: the frame texture
    // (the system skin's wasabi.frame.basetexture, for a skin without one) and the system skin's fonts
    // (text drawn with them, as its box), as rectangles (rows of equal runs merged). Rendered with those
    // images and texts all black and all white (each render then passed to `after`, e.g. what the UI paints over it): the
    // pixels that differ.
    // all_parts: where any of our system skin's art shows (stand-ins for Winamp's own art), not only its frame texture
    std::vector<RECT> fallback_texture_area(Layout& l, const std::function<void(Surface&)>& after = {}, bool all_parts = false);
    uint32_t own_art_fill() const { return m_own_art_fill; }
    // Draws a groupdef on its own at w x h over opaque black, scripts not run (the skin's about page, skin.about.group).
    // False when the skin has no such group.
    bool render_group(const std::string& id, int w, int h, Surface& s);
    // The skin's about page live, as Winamp's Preferences > Skins > Current skin hosts it: skin.about.group built on
    // its own at w x h, its scripts started, ticked with the windows (timers, fades, vis, sliders) until
    // close_about (another size: resized). False when the skin has no such group.
    bool open_about(int w, int h);
    // Draws it over opaque black, as render_group; false when it isn't open.
    bool render_about(Surface& s);
    void close_about();

    // Player notifications from the host.
    void on_play_status_changed();
    // force: sent even for the title last sent (song_text_shown's title put back); title: the one to send (taken when
    // it changed: the host's posted check, as Winamp's IPC_CB_MISC_TITLE), else the host's now
    void on_title_changed(bool force = false, const std::wstring* title = nullptr);
    // A volume or balance set (a script's, a slider's): Winamp shows it in its classic song name and puts the title
    // back 1000 ms later (draw_songname's timer 40), whose update brings System.onTitleChange (Abducted's notifier
    // fades in from it: its script sets the volume at load). Each set starts the wait again (KillTimer / SetTimer).
    void song_text_shown() { m_title_back_ms = std::llround(now() * 1000.0) + 1000; }
    // System.onShowNotification (Winamp's "Show notification" global hotkey): true if a script took it
    bool show_notification();
    void on_info_changed(); // System.onInfoChange when the bit rate, sample rate or channels changed
    // from a play start to the next tick: the track's info not known yet (getSongInfoText empty), as in Winamp, where
    // onPlay comes before the input plug-in sets it (gen_ff's IPC_CB_MISC_INFO, later)
    bool info_pending() const { return m_info_pending; }
    void on_volume_changed();
    // A seek the skin makes (seeker, System.seekTo): as gen_ff's Core::setPosition, the only seeks that send
    // System.onSeek (foobar2000's own or other seeks don't).
    void seek(int ms);
    void on_eq_changed();
    // The now-playing art loaded (Host::album_art_state): AlbumArtLayer.onAlbumArtLoaded where gen_ff's AlbumArt sends it
    void on_album_art_loaded();
    // AlbumArtLayer.refresh: a load of the now-playing art, its onAlbumArtLoaded when the art is there
    void refresh_album_art(Layer& l);
    // System.setEqBand / setEqPreAmp: Winamp's Core sends the change callback on every call, changed or not.
    void script_set_eq_band(int band, int value);
    void script_set_eq_preamp(int value);
    int script_eq_preamp();

    // Script support.
    void log(const std::string& msg);
    void log_debug(const std::string& msg); // Host::log_debug
    // A gap line: log_debug when Winamp 5 does nothing with it either (winamp_inert_script), else log.
    void log_gap(const std::string& key, const std::string& msg);
    Value call(Script* s, ScriptObject* self, ClassId declared, const std::string& lname, const MethodSig* sig,
               const Value* args, int nargs);
    ScriptObject* instantiate(ClassId c, Script* owner);
    void destroy_instance(ScriptObject* o);
    // Fires an event at an object in every script; returns the last handler result.
    Value fire(ScriptObject* obj, std::string_view lname, const Value* args, int nargs);
    // Whether a live script handles the event at the object (nothing run).
    bool handles(ScriptObject* obj, std::string_view lname) const;
    // Whether the last fire() ran at least one handler.
    bool last_fire_handled = false;
    bool last_fire_complete = false; // a handler of the last fire() ran "complete" (Wasabi's VCPU::getComplete)
    int script_menus = 0;            // PopupMenus a script has shown (counted)
    std::map<std::string, int> winamp_config; // WinampConfigGroup.setBool's values ("group/item"), for this session
    int ui_lock = 0;                 // System.lockUI's count (SkinApi::skin_setLockUI): the windows hold their input
    bool any_disabled = false; // a script has disabled an object: GuiObject::is_enabled has to look
    bool fx_inited = false; // Layer::fx_setEnabled's static: fx_onInit fired once
    // System events (onPlay, onStop, ...) to every script's System object.
    void fire_system(std::string_view lname, std::initializer_list<Value> args = {});
    // A key pressed in a layout's window (Wasabi's Keyboard::onForwardOnKeyDown): key is Wasabi's string of the keys
    // held, "alt+f". The skin's accelerator for it in the layout's section (its id), else in "general", goes to
    // System.onAccelerator(action, section, key); if no handler returns non-zero, the action runs as a button's would.
    // Without an accelerator, System.onKeyDown(key) in every script until one completes. True when an accelerator
    // took the key or a script completed it (Winamp: trapped; it goes no further).
    bool key_down(Layout& l, const std::string& key);
    // Applies a color theme (gamma set) to every window and remembers it for the skin.
    // force: applied again even when it's the current one (GammaSet.apply after its groups were set)
    void set_color_theme(const std::string& id, bool force = false);
    // The script objects of a class (NEW'd and the scripts' predeclared ones): ColorMgr's events go to them.
    void fire_instances(ClassId c, std::string_view lname, std::initializer_list<Value> args = {});
    // A button's action: to its action_target object when that handles it, else to the host.
    void run_action(GuiObject& from, const std::string& action, const std::string& param);
    // Wasabi's onAction at an object (GuiObject.sendAction, a button's action_target): the object's own
    // handling (on_action), then the scripts' onAction(action, param, x, y, p1, p2, source). Returns 1 as Wasabi.
    int send_action(GuiObject& target, const std::string& action, const std::string& param, int x, int y, int p1, int p2,
                    GuiObject* source);
    Script* current_script() const { return m_current; }

    // Coverage: XML parameters the skin uses that the engine doesn't support, for the harness's report.
    // One line each: "param unknown: <tag>.<name>", "param value: <tag>.<name>=<value>" (a value not
    // handled) or "param ignored: <tag>.<name> (<reason>)" (skipped by decision).
    void note_param_gap(const char* kind, const GuiObject& o, const std::string& name, const std::string& value = {},
                        const char* reason = nullptr);
    const std::set<std::string>& param_gaps() const { return m_param_gaps; }
    // Toggle buttons (action="TOGGLE") whose window doesn't exist here: neither a container of the skin
    // nor one of Winamp's own windows we stand in for (window_alias). Reported as param value gaps.
    void note_toggle_gaps();
    // Batch report: cfgattrib= items and script config attributes (Config.getItem) of Winamp's that
    // we don't have; call after the scripts ran.
    void note_cfg_gaps();
    // A stubbed script function was called (it does nothing, or returns a made-up value).
    void note_noop(const ScriptObject& self, const char* lname);
    // Config items ("{guid};name", lowercase) for cfgattrib= and the script config API: foobar2000's
    // (Host::cfg_attrib) or ones the skin's scripts declared (newAttribute). Unknown: false / ignored.
    bool cfg_known(const std::string& key);
    bool cfg_get(const std::string& key, int& value);
    void cfg_set(const std::string& key, int value);
    // String config values (guiobject_getCfgString / setCfgString: a dropdown's cfgattrib): the skin's own attributes
    bool cfg_get_string(const std::string& key, std::wstring& value);
    void cfg_set_string(const std::string& key, const std::wstring& value);
    // A Vis clicked to its next mode: stored as the global mode without the other Vis objects following (SAWnd);
    // a change from elsewhere (our menus, preferences) still reaches them all.
    void set_sa_mode_from_vis(int mode) {
        m_sa_mode_seen = mode;
        cfg_set(cfg_sa_mode, mode);
    }
    void sync_cfg_objects(); // buttons and checkboxes show their cfgattrib values
    // The sliders with cfgattrib=key take its value (Wasabi's attribute viewers, told before the scripts'
    // onDataChanged: InterPolinfoAMPv141's notifier.m reads the slide time slider there)
    void sync_cfg_sliders(const std::string& key);
    // Every Vis set to mode, its own (mode="", setMode, a click's) too: the test Winamp's gen_skintest setMode on each one.
    void set_every_vis_mode(int mode);
    // Tests: every layout's Layout.setScale(s) (the test Winamp's gen_skintest after the skin's start).
    void set_every_scale(double s);

    // Builds an object (and its subtree) from XML into `parent`. Null for unknown tags.
    GuiObject* create_object(const XmlNode& node, Group* parent);
    // Fills a group from a groupdef (children + scripts). Scripts are loaded but not started.
    void fill_group(Group& g, const XmlNode& def, int depth = 0);
    // a <sendparams> / <hideobject> of g on its targets; returns false when one wasn't found
    // last_try false: retried later (pending_actuators) when a target is missing
    bool apply_actuator(Group& g, const XmlNode& c, bool last_try = true);
    Group* actuator_group(Group& g, const XmlNode& c);
    void perform_actuator(GuiObject& o, const XmlNode& c);
    // the pending ones of g and its groups, once init() has attached g
    void run_actuators(Group& g);
    // Winamp's group inheritance (SkinParser::parseGroup): the definition a groupdef inherits from (its inherit_group,
    // else the previous groupdef of its id: the skin's earlier one, else the system skin's, as Winamp reads its own
    // first) and in flags what it takes from it (GROUP_INHERIT_*: 1 objects, 2 scripts, 4 params). Null: none.
    const XmlNode* groupdef_prior(const XmlNode& def, int& flags, bool* by_inherit_group = nullptr) const;
    // The objects and scripts a groupdef's group gets, in order: its ancestors' first (each filtered by the flags of
    // the definition inheriting it), then its own (filtered by `flags`).
    void groupdef_content(const XmlNode& def, std::vector<const XmlNode*>& out, int flags = 7, int depth = 0) const;
    // The params the group of that id gives its object `object_id` (the object's attributes, then the sendparams that
    // reach it), for native XUI objects that stand for Winamp's group (Wasabi:Text's wasabi.text.group).
    std::vector<std::pair<std::string, std::string>> groupdef_object_params(const std::string& group_id, const std::string& object_id) const;
    // A groupdef's param as fillGroup applies it: the farthest ancestor's that has it wins.
    std::string groupdef_param(const XmlNode& def, const std::string& key, const std::string& dflt = {}) const;
    // A groupdef instantiated as a child group of parent (as System.newGroup, attached): its attributes, content
    // and scripts (started with the layout's).
    Group* add_group(const XmlNode& def, Group& parent);
    // Wasabi:StandardFrame:* behaviour: content group inside the frame, shade on titlebar double-click.
    // `content`: the content groupdef when not given as the frame's "content" XUI parameter.
    void setup_standard_frame(Group& frame, const char* margins, const std::string& content_id = {});
    // Loads and starts scripts of a freshly created subtree (onScriptLoaded).
    void start_scripts(Group& g);
    void set_self_null_ours(bool v) { m_self_null_ours = v; }
    // The script calling the running method: Script::walks_playlist (which playlist its PlEdit is)
    void set_walks_playlist(bool v) { m_walks_playlist = v; }
    bool walks_playlist() const { return m_walks_playlist; }
    bool started() const { return m_started; } // start() ran: the static windows' scripts are live
    void stop_scripts(Group& g);

    void register_timer(Timer* t);
    void unregister_timer(Timer* t);
    void invalidate(GuiObject* o);
    void layout_changed(Layout* l); // geometry
    void show(Layout* l);
    // while a layout being shown tells its children (show's notify_children_visible)
    bool showing_layout() const { return m_showing_layout; }
    bool switching_layout = false; // Container::switch_to showing the new layout of a shown container
    void hide(Layout* l);

    // Text rendering helpers (fonts.cpp).
    // skin_text: a skin's <text> object, placed as Winamp's Text places TrueType text (see draw_text).
    void draw_text(Surface& s, const RECT& r, const std::wstring& text, const Text& style, int alpha, int offset_x, bool skin_text = false);
    // the style's text goes through Wasabi's Win32 TrueType renderer (format 1.3+, not a bitmap font)
    bool win32_truetype(const Text& style);
    int measure_text(const std::wstring& text, const Text& style);
    // Canvas::textOutEllipsed: a text wider than w shortened at its end with "..." (DrawTextW's DT_END_ELLIPSIS for
    // GDI fonts, FreeTypeFont's rule for the others)
    std::wstring ellipsize(const std::wstring& text, const Text& style, int w);
    // What Wasabi adds to a text width it measures itself (getTextWidth): the Win32 renderer's VERTICAL_RPADDING, 2 px,
    // for a skin's TrueType text through GDI (format 1.3+); 0 for bitmap fonts, FreeType and our fixed-size fonts.
    int wasabi_width_pad(const Text& style);
    // Wasabi's Canvas::getTextHeight for one line: FreeType's "Mg" height + 2, or the GDI cell + 2.
    int text_height(const Text& style);
    bool uses_freetype(const Text& style); // drawn by our FreeType renderer (Winamp's, for the skin's format)
    int win32_width_pad(const Text& style); // what Winamp's Win32 renderer adds to a measured width (2), else 0

    // Mouse state for the window being handled.
    GuiObject* captured = nullptr;
    // The layout (or script-attached group) whose scripts are starting: Wasabi starts a group's scripts in its
    // onInit (Group::reloadDefaults), before the layout's first resize places anything, so its objects are still
    // at 0,0 with no size (BaseWnd rx/ry, client rect) - see unplaced().
    Group* starting = nullptr;
    // An object of the group whose scripts are starting: getLeft/getTop/getWidth/getHeight read 0 (KidsWB's
    // volume.maki offsets its region by -getTop() in onScriptLoaded).
    bool unplaced(const GuiObject& o) const;
    // The group whose own scripts are starting (start_group_scripts). Wasabi's Group::onInit creates its children
    // and starts its scripts before the groups after it exist, so findObject / getObject don't find those then
    // (Center_Fresh: the EQ drawer's drawer.maki, in a group before the toggle buttons, never gets their ebutton).
    Group* init_group = nullptr;
    // An object in a group placed after init_group's subtree (fillGroup made that group, its own init fills it):
    // not created yet in Wasabi.
    bool not_created_yet(const GuiObject& o) const;
    GuiObject* hovered = nullptr;

    // Skin-wide ConfigItems (Config.newItem / getItem).
    std::map<std::wstring, Ref<ScriptObject>> config_items;

    // Dev tools: parses a script file of the skin (archive path) without running it, logging its gaps (handlers of
    // events we don't fire, imported methods we lack), as when a layout loads it. False when it can't be read.
    bool check_script(const std::string& file);

private:
    // render's drawing of the pixels in bounds (render_area's area, also the clip; else the whole surface)
    void paint_layout(Layout& l, Surface& s, const RECT& bounds);
    // gen_ff's core callbacks update the song texts at once (Text::onTextChanged during the callback, with the player
    // status of that moment), not at the next timer tick
    void notify_texts();
    std::unique_ptr<Script> load_script(const XmlNode& node, Group* group);
    void start_script(Script& s);
    void collect_scripts(Group& g, std::vector<Script*>& out);
    void start_group_scripts(Group& g);
public:
    void group_unknown_param(Group& g, const std::string& name, const std::string& value);
private:
    void send_notifies(GuiObject& o);
    Ref<Container> build_container(const XmlNode& cn);
    size_t m_groupdef_limit = SIZE_MAX; // groupdef(): the document position a layout is built at
    const Group* m_static_layout = nullptr; // the static container's layout whose own XML is being read (create_object)
public:
    size_t build_limit() const { return m_groupdef_limit; }
    size_t set_build_limit(size_t l) { return std::exchange(m_groupdef_limit, l); }
    // counts objects made and killed: Layout::desktop_alpha_on caches its walk until this changes
    unsigned long long object_changes = 0;
private:
    const XmlNode& generic_container(bool status);
    std::unique_ptr<XmlNode> m_generic[2]; // open_component's own containers: without, with a status bar
    void tick_object(GuiObject& o, double now);
    void tick_hidden_animations(Group& g, double now);
    bool step_targets(double now); // true when a move took a step

    Host& m_host;
    double m_sim_now = -1;
    int m_sim_start_ms = 12 * 3600 * 1000; // set_simulated_start
    int m_wall_ms = -1; // set_wall_clock
    double m_wall_at = 0;
    bool m_exact_ticks = false; // use_exact_timer_ticks
    long long m_exact_done = -1; // on exact ticks: the last tick run with its own time (tick)
    void tick_at(double t);
    bool m_virt = false; // use_virtual_time: now() = m_virt_from + the real time since m_virt_real_at, up to m_virt_to
    double m_virt_from = 0, m_virt_real_at = 0, m_virt_to = 0;
    DWORD m_virt_tick0 = 0; // GetTickCount when it started: getTickCount's base
    unsigned m_rand = unsigned(GetTickCount()); // random()'s state
    double real_now() const; // seconds since start, real
    double wall_now() const { return m_virt ? now() : real_now(); } // what set_wall_clock's time runs on
    std::unique_ptr<SkinData> m_skin;
    std::vector<Ref<Container>> m_containers;
    std::map<std::string, Ref<GuiObject>> m_component_holders; // hook_component_toggle's, by alias
    std::vector<Ref<Container>> m_doomed; // destroy_container's, until the next tick
    std::vector<Ref<Layer>> m_art_due;    // refresh_album_art's with the art already loaded: sent at the next tick
    Ref<Layout> m_about; // open_about
    std::vector<std::unique_ptr<Script>> m_skin_scripts;
    // The running scripts in the order they started (Script::live_seq): an event reaches them in that order, as
    // Wasabi's VCPU runs it for the variables holding the object in the order they were assigned (roughly the
    // scripts' load order). By address it changed between builds (Center_Fresh's two drawer.maki).
    struct LiveOrder { bool operator()(const Script* a, const Script* b) const; };
    std::set<Script*, LiveOrder> m_live_scripts;
    unsigned long long m_live_seq = 0;
    std::vector<Timer*> m_timers;
    long long m_timer_tick = -1; // the last multiplexer tick run
    long long m_low_res_runs = 0; // low precision timer runs so far (the harness's settle measure)
public:
    long long low_res_timer_runs() const { return m_low_res_runs; }
private:
public:
    // Wasabi's timer multiplexer: ticks every DEFAULT_TIMERRESOLUTION ms (gen_ff: 33), a wheel of
    // MAX_TIMER_DELAY / resolution slices; delays of MAX_TIMER_DELAY or more are low precision, checked when
    // the slice number is a multiple of slices / LOW_RES_DIV.
    static constexpr int timer_resolution_ms = 33, timer_max_delay_ms = 1000, timer_low_res_div = 4;
    static constexpr int timer_slices = timer_max_delay_ms / timer_resolution_ms;
    // The multiplexer's SetTimer(resolution) as Windows runs it: rounded up to its 15.625 ms clock tick
    // (64 Hz), so a tick every 46.875 ms while the slices still count 33 ms (measured on Winamp: 3Sat's
    // fade, a step per tick, loses ~64 alpha a second).
    static constexpr double timer_tick_ms = 15.625 * ((timer_resolution_ms * 64 + 999) / 1000);
    // The tick period in use: timer_tick_ms, or the resolution itself on exact ticks (the test Winamp's virtual
    // clock, gen_skintest, calls the multiplexer's proc once per resolution of virtual time).
    double tick_ms() const { return m_exact_ticks ? double(timer_resolution_ms) : timer_tick_ms; }
    long long timer_tick_at(double t) const { return static_cast<long long>(std::floor(t * 1000.0 / tick_ms())); }
    // Tests: ticks every resolution exactly (use_virtual_time sets it; the harness for a Winamp start captured on
    // the virtual clock).
    void use_exact_timer_ticks() { m_exact_ticks = true; }
    // The multiplexer tick whose timer callbacks run now (-1: none), for first_run_tick; set with DispatchTick.
    long long dispatch_tick() const { return m_dispatch_tick; }
    // gotoTarget's order: its target timer joins the multiplexer's list at the end (step_targets)
    long long next_target_seq() { return ++m_target_seq; }
    // The callbacks running are a low precision timer's (runLowPrecisionTimers, after the tick's slice ran)
    bool dispatch_low_res() const { return m_dispatch_tick >= 0 && m_dispatch_low_res; }
    // The tick a timer of slice 0 set now first runs at: from a low precision timer's callback the wheel's running
    // slice has been run (runCurSlice's loop is over), so the timer waits for that slice's next turn, a whole wheel
    // on (Nebular's drawer: its 1000 ms timer's gotoTarget moves a second later); else the next tick
    long long slice0_after_dispatch() const { return m_dispatch_tick + (m_dispatch_low_res ? timer_slices : 1); }
    struct DispatchTick {
        Engine& e;
        long long saved;
        bool saved_low;
        DispatchTick(Engine& en, long long n, bool low_res = false)
            : e(en), saved(en.m_dispatch_tick), saved_low(en.m_dispatch_low_res) {
            e.m_dispatch_tick = n;
            e.m_dispatch_low_res = low_res;
        }
        ~DispatchTick() {
            e.m_dispatch_tick = saved;
            e.m_dispatch_low_res = saved_low;
        }
    };
    long long m_dispatch_tick = -1;
    long long m_target_seq = 0;
    bool m_dispatch_low_res = false;
    // The simulated clock as a script reads it (time of day, date, tick count): on exact ticks, during a timer's
    // dispatch, that tick's own time (Winamp's handler runs then; our simulated clock may still stand before it)
    double clock_sim_now() const {
        return m_exact_ticks && m_dispatch_tick >= 0 ? std::max(m_sim_now, (double(m_dispatch_tick) + 0.5) * tick_ms() / 1000.0) : m_sim_now;
    }
    // The tick a multiplexed timer set at t first runs at, k slices on (TimerMultiplexer::distribute: slice k after
    // the next one to run). On exact ticks, in tick 0 (the virtual time stands at 0 while the skin loads; the
    // multiplexer's first event comes then, after the load: it sets the wheel up and runs slice 0 at once), slice
    // k is tick k: a timer set while the skin loads runs a tick earlier.
    long long first_run_tick(double t, int k) const {
        // set from a multiplexed timer's callback (onTimer, an AnimatedLayer's onStop...): the wheel still stands at
        // the running slice (curslice moves on after runCurSlice), so slice k from it, the next tick for k = 1
        // (The_Official_Slither_Winamp5_Skin restarts its slugs in their onStop: a tick later, a frame behind).
        // k = 0 would run again in the same tick (runCurSlice's loop): the next one here; from a low precision
        // timer's callback a whole wheel on (slice0_after_dispatch).
        if (m_dispatch_tick >= 0) return k == 0 ? slice0_after_dispatch() : m_dispatch_tick + k;
        const long long n = timer_tick_at(t);
        return (m_exact_ticks && n <= 0 ? 0 : n + 1) + k;
    }
private:
    Ref<Container> m_tooltip; // open_tooltip's window
    std::vector<Ref<ScriptObject>> m_instances; // NEW'd objects
    Script* m_current = nullptr;
    LARGE_INTEGER m_freq{}, m_t0{};
    std::set<std::string> m_unknown_logged;
    void warn_stub(const std::string& tag);
    std::set<std::string> m_skipped_ids; // ids (lowercase) of the skin's XML objects we don't make
    bool m_walks_playlist = false;
    bool m_self_null_ours = false;       // the object of the call being made: a null of ours (Value::null_ours)
    std::set<std::string> m_param_gaps;
    // Last EQ values seen, for onEqBandChanged / onEqPreAmpChanged / onEqChanged (bands 0..9, then preamp).
    int m_eq_seen[11] = {};
    bool m_showing_layout = false;
    bool m_eq_preamp_set = false; // a script set the preamp (m_eq_seen[10] holds it before the first poll)
    int m_eq_on_seen = -1;
    int m_sa_mode_seen = 1; // Wasabi's "Spectrum analyzer mode" as the Vis objects last took it
    void poll_eq();
    bool m_started = false;
    long long m_title_back_ms = -1; // song_text_shown's: when on now()'s clock, -1 none
    // a System.onTitleChange sent: gen_ff's Core sends one only for a title other than its last (wa2core.cpp
    // gotCallback), and the last it has is from before the skin's scripts (its constructor's): the title put back
    // brings one only until the first
    bool m_title_sent = false;
    // the title System.onTitleChange last sent: another only for a different one (gen_ff's m_lasttitle, case ignored)
    std::optional<std::wstring> m_last_title;
    std::optional<std::wstring> m_last_url; // the current file onUrlChange last sent
    mutable std::map<std::string, double> m_scales; // unlinked: by lowercase container id (loaded on use)
    mutable std::map<std::string, int> m_opacities; // unlinked: by lowercase "container/layout" id (loaded on use)
    int m_last_status = 0;
    int m_last_info[3] = {}; // bit rate, sample rate, channels as onInfoChange last reported them
    bool m_info_pending = false; // info_pending()

public:
    struct FontCache;
    struct FontCacheDeleter {
        void operator()(FontCache* f) const;
    };

private:
    std::unique_ptr<FontCache, FontCacheDeleter> m_fonts;
    uint32_t m_own_font_fill = 0; // fallback_texture_area: text in our fonts drawn as its box in this colour
    uint32_t m_own_art_fill = 0;  // fallback_texture_area (all_parts): our drawn stand-ins (default buttons) in this colour
};

} // namespace wsz::modern
