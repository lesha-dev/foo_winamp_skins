#pragma once
// Skin GUI objects (XML-instantiated, scriptable).

#include "modern/host.h"
#include "modern/maki_classes.h"
#include "modern/skin_data.h"
#include "modern/surface.h"

#include <array>
#include <climits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wsz::modern {

class Container;
class Group;
class Layout;
class Script;
struct XmlNode;

enum class MouseButton { left, right };

class GuiObject : public ScriptObject {
public:
    GuiObject(Engine* e, ClassId c, Group* parent);
    ~GuiObject() override;
    // The document position its layout was built at (Engine::build_limit; SIZE_MAX: all): its images take the
    // bitmap definitions read so far (CLS-JO's main.vol.*, redefined later for the Equalizer's shade).
    const size_t bmp_limit;

    void kill() override;
    std::wstring script_id() const override { return widen(id); }

    std::string id;
    std::string tag; // xml tag it was created from
    // a NEW'd object a script attached with init(group): Winamp paints it with its parent groups' alpha twice
    // (Group::paint_children)
    bool script_attached = false;
    // Engine::tick_object's: what kind of object it ticks as (its type, found once; -1: not yet)
    signed char tick_kind = -1;
    bool tick_layer = false, tick_group = false;
    Group* parent() const { return m_parent; }
    // onSetVisible(v) to the visible children (and theirs), as Wasabi's windows pass it on (GuiObject::set_visible)
    void notify_children_visible(bool v);
    Layout* layout() const;

    // XML parameters. set_param applies and records; returns false if unknown to the object.
    bool set_param(const std::string& name, const std::string& value);
    // Only recorded, for getXmlParam (XmlObjectI's last value): what a caller has applied itself (a layout's x / y,
    // its window moved)
    void record_param(const std::string& name, const std::string& value);
    std::string get_param(const std::string& name) const;
    // Applied after all initial params (images resolved, etc.).
    virtual void on_init() {}
    // Shown or hidden (its onSetVisible): by set_visible, or with its layout or a parent.
    virtual void on_shown(bool) {}

    // Geometry: x/y/w/h with Winamp's relat modes (0 absolute, 1 from the far edge, 2 percent).
    int x = 0, y = 0, w = 0, h = 0;
    int rx = 0, ry = 0, rw = 0, rh = 0;
    bool w_set = false, h_set = false;
    virtual int auto_width() const { return 0; }
    virtual int auto_height() const { return 0; }
    // Computes m_rect from the parent's client rect (layout coordinates); groups recurse.
    virtual void update_rect(const RECT& parent);
    bool m_window_moved = false;   // resize(): placed at m_moved (in its parent) while the parent keeps its size
    RECT m_moved{};
    SIZE m_moved_parent{};
    const RECT& rect() const { return m_rect; }
    int width() const { return m_rect.right - m_rect.left; }
    int height() const { return m_rect.bottom - m_rect.top; }
    // script resize(): as Wasabi's GuiObject_ScriptMethods::resize, the window only (absolute values in its parent);
    // the GUI position (x/y/w/h, relat) stays, and the object goes back to it when its parent is resized, its
    // position is set, or a target animation starts from it (InterPolinfoAMPv141's notifier: coverandbutton resized
    // to 0,0, then animated from its XML place 30,38)
    void resize(int x, int y, int w, int h);
    void drop_window_move() { m_window_moved = false; }
    void invalidate();
    // only the object's own rect to draw again (Engine::invalidate_area): for what changes there alone, often
    void invalidate_area();

    bool visible = true;
    bool ghost = false;  // ignores the mouse
    bool move = false;   // dragging moves the window
    bool no_left_click = false; // noleftclick="1": see mouse_down
    std::string cfgattrib; // Wasabi config item it shows/sets, lowercase "{guid};name"
    // notify / notify0..9 values: sent to the object's onNotify(value, "", 0, 0) at startup (Engine::start_scripts)
    std::vector<std::string> notify_list;
    bool no_move = false; // move="0": never drags the window (Wasabi's layers otherwise do)
    // A press on it drags the window (Wasabi's guiobject_getMover): move="1" / setMover, else layers (animated
    // ones too), titles and what's in a titlebar; other objects (rects, texts, groups, buttons) never.
    bool is_mover() const;
    int alpha = 255;          // Wasabi's active alpha (alpha= and activeAlpha=)
    int inactive_alpha = 255; // while its layout's window isn't the active one (alpha= and inactiveAlpha=)
    // BaseWnd::getPaintingAlpha: the active or inactive alpha, by its layout's window being active.
    int painting_alpha() const;
    std::wstring tooltip;
    std::string cursor; // cursor element id or a Windows IDC_* name
    std::string resize_mode; // layer resize="bottomright"...: drag resizes the layout
    std::string scale_mode;  // layer scale="bottomright"...: drag scales the skin (Alt+drag when it resizes too)
    bool rectrgn = false; // clicked over its whole rect (Wasabi's rectrgn; Layer: on until a region op)
    bool sysregion_off = false;
    bool region_subtract = false; // sysregion="-1"/"-2": its opaque pixels are cut out of the window
    int regionop = 0; // sysregion value as given (Wasabi's region op); 1: its shape adds to its parent group's
    bool regionop_given = false; // sysregion / regionop set in the XML
    // The region op Wasabi uses: the given one; a Group without one takes OR from its children (region_op below).
    // A real child window has none: BaseWnd::computeComposedRegion only takes virtual children's (NewAmp's
    // ColorThemes:List, sysregion="1" past the base texture: shown only where its drawer's region is).
    virtual int region_op() const { return breaks_desktop_alpha() ? 0 : regionop; }
    std::string dblclick_action, dblclick_param;
    std::vector<uint8_t> region_mask; // per-pixel drawing clip (setRegion / setRegionFromMap), empty = none

    bool is_visible() const; // this and every parent
    // BaseWnd::setEnabled (scripts only: Winamp reads no enabled= parameter). Disabled, or in a disabled group: drawn
    // at 60% (painting_alpha), and the mouse goes to the layout instead (Layout::hit_child).
    bool enabled = true;
    bool is_enabled() const; // this and every parent
    void set_enabled(bool on);
    void set_visible(bool v);

    // Rendering into the layout surface. Visibility and alpha are applied by the caller.
    virtual void paint(Surface&, int) {}
    // Wasabi creates some objects as real child windows (setVirtual(0), e.g. every LabelWnd): Windows draws
    // them above all of the layout's virtual objects, whatever their XML order (Engine::render).
    virtual bool own_window() const { return false; }
    // A real child window in Wasabi (BaseWnd::handleDesktopAlpha: isVirtual): in a layout, even hidden, it keeps
    // desktop alpha off (Group::isDesktopAlphaSafe). Edit (EditWnd), List/Tree (ListWnd, TreeWnd) are LabelWnds.
    bool breaks_desktop_alpha() const;
    int effective_alpha() const;

    // Hit testing in layout coordinates.
    virtual bool hit(POINT p) const;
    // A mouse move reaching it (hovered, or just left: Wasabi's ClickWnd keeps the mouse captured), before it's hit
    // again: Wasabi's ButtonWnd::checkState, the region for its state as the last event left it (Button)
    virtual void check_state() {}
    virtual GuiObject* hit_child(POINT p) { return hit(p) ? this : nullptr; }
    // The object a script gets when it assigns this one to a variable of a class it isn't (Group::script_cast,
    // EmbeddedXuiScriptController::cast): an embed_xui group's or an EmbeddedXuiObject's embedded object; else none.
    virtual GuiObject* embedded_object() { return nullptr; }

    // Mouse (layout coordinates). Return true when the object handles the press itself (no window drag).
    virtual bool on_mouse_down(POINT p, MouseButton b);
    virtual void on_mouse_up(POINT p, MouseButton b);
    // The press / release as a window delivers it (callers use these, not on_mouse_*): with noleftclick="1"
    // (Wasabi's wantLeftClicks) the object still takes the left button, so nothing under it gets it and the window
    // doesn't drag, but its handlers and script events don't run (a Vis keeps its mode).
    bool mouse_down(POINT p, MouseButton b) { return b == MouseButton::left && no_left_click ? true : on_mouse_down(p, b); }
    // pointer_off: the pointer is no longer over it (Wasabi's ClickWnd::onButtonUp checks the real cursor): it's left
    // after the press is handled and before the script's onLeft/RightButtonUp (GuiObjectWnd::onLeftButtonUp runs
    // ClickWnd's first): Inducer's module buttons show their hover image in onLeftButtonUp, kept after the click
    void mouse_up(POINT p, MouseButton b, bool pointer_off = false) {
        pointer_off = pointer_off && !stays_entered_on_release();
        release_off = pointer_off;
        if (!(b == MouseButton::left && no_left_click)) on_mouse_up(p, b);
        release_off = false;
        if (pointer_off && alive() && hovered) on_mouse_leave(); // an override not reaching GuiObject's
    }
    bool release_off = false; // during mouse_up: pointer_off
    // Not left at the release with the pointer off it (mouse_up's pointer_off): only a later mouse move off it
    // leaves it. Wasabi's SliderWnd isn't a ClickWnd: its onLeftButtonUp ends the capture and nothing else, its
    // hilite (and the script's area) kept until an onMouseMove finds the pointer elsewhere (X-Theme's EQ and volume
    // overlays, shown by onEnterArea, stay after a click with the pointer parked away).
    virtual bool stays_entered_on_release() const { return false; }
    // entered by a press even if no move entered it (a slider: X-Theme's EQ sliders under the Main Window); a
    // button isn't (GrayZ's EQ button keeps its normal image after the click)
    virtual bool enters_on_press() const { return false; }
    virtual void on_mouse_move(POINT p);
    virtual void on_mouse_enter();
    virtual void on_mouse_leave();
    virtual void on_dblclick(POINT p);
    virtual bool on_wheel(POINT /*p*/, int /*delta*/) { return false; } // true when handled
    virtual bool wants_hand_cursor(POINT /*p*/) const { return false; } // a link under the mouse
    virtual bool wants_capture() const { return false; }
    // A size cursor over a split frame's divider: 1 east-west, 2 north-south, 0 none (Frame)
    virtual int size_cursor(POINT /*p*/) const { return 0; }
    // A button's action sent to this object through action_target; true when handled.
    virtual bool on_action(const std::string& /*action*/, const std::string& /*param*/) { return false; }
    // Resolves the image parameters again (after a color theme change).
    virtual void reload_images();
    bool hovered = false;
    bool pressed = false;

    // Animation targets (setTargetX/Y/W/H/A + gotoTarget).
    struct Target {
        bool active = false;
        int x0, y0, w0, h0, a0;
        int x1, y1, w1, h1, a1;
        bool has_x = false, has_y = false, has_w = false, has_h = false, has_a = false;
        // GuiObjectI (guiobj.cpp): setTargetSpeed(s) keeps int(s * 4), in 250 ms units (4: 1 s by default); the
        // move runs on a 20 ms timer, i.e. every multiplexer tick, timed from its first run.
        int speed = 4;
        long long next_tick = 0; // the multiplexer tick of its next step
        double t0 = -1;          // the first step's time (s), -1 before it
        long long seq = 0;       // the gotoTarget's order (Engine::step_targets)
        // reverseTarget(1): a layout grows/shrinks toward its top-left, its bottom-right edge staying (kept until
        // reverseTarget(0), as GuiObjectI's reversetarget)
        bool reverse = false;
    } target;
    void goto_target();
    bool step_target(double now); // true while animating
    void cancel_target();

    // Fires an event to all scripts.
    Value fire(std::string_view lname, std::initializer_list<Value> args = {});

protected:
    // Applies a parameter; false when the object doesn't know it (reported as unknown, see Engine::note_param_gap).
    virtual bool apply_param(const std::string& name, const std::string& value);
    // Whether unknown parameters are reported: not for stand-ins whose whole object is already reported
    // as unsupported (Placeholder) or groups whose parameters go to the skin's own XUI scripts.
    virtual bool reports_params() const { return true; }
    // A parameter skipped by decision: recorded with the reason, and accepted.
    bool ignored(const std::string& name, const char* reason);
    // Why Winamp ignores an unknown parameter of a tag (reported as ignored, not unknown), or null.
    static const char* winamp_ignores(const std::string& tag, const std::string& name);
    // A known parameter with a value the engine doesn't handle.
    void unsupported_value(const std::string& name, const std::string& value);

    Group* m_parent;
    RECT m_rect{};
    std::vector<std::pair<std::string, std::string>> m_params;
};

class Group : public GuiObject {
public:
    Group(Engine* e, ClassId c, Group* parent) : GuiObject(e, c, parent) {}
    ~Group() override;
    // Group::invalidateWindowRegion (autoregionop): without a sysregion of its own, a group (not a layout) is
    // OR when any of its objects has a region op, else none.
    int region_op() const override;
    void kill() override;

    std::vector<Ref<GuiObject>> children;
    std::vector<std::unique_ptr<Script>> scripts;
    std::string groupdef_id;
    std::string embed_xui; // its groupdef's embed_xui: the object other params and script casts go to
    std::string instance_id; // instanceid=: its object id (findObject), the groupdef still id='s (Group::setXuiParam)
    GuiObject* embedded_object() override { return embed_xui.empty() ? nullptr : find_object(embed_xui); }
    std::string background; // image id
    BitmapRef background_bmp;
    // Wasabi's drawbackground: background= turns it on, drawbackground= sets it (in attribute order); off,
    // the background still shapes the group (region, hit test) but isn't painted (Group::onPaint).
    bool draw_background = false;
    // A stand-in for a group of Winamp's own drawn with our system skin's art instead of Winamp's (its built-in
    // wasabi.titlebar's streaks; empty without our parts): Engine::fallback_texture_area reports its rect for the
    // skin tests.
    bool winamp_art_standin = false;
    // What is drawn as the background (and sizes and shapes it): Wasabi's getBaseTexture.
    virtual const BitmapRef& base_texture() const { return background_bmp; }
    int default_w = 0, default_h = 0; // from groupdef w/h
    int min_w = 0, min_h = 0, max_w = 0, max_h = 0; // minimum_w/h, maximum_w/h (0: none)
    bool lock_minmax = false; // lockminmax=1: min and max are its own size (Wasabi's Group::getPreferences)
    std::map<std::string, std::string> xui_params; // params passed to a custom XUI object
    // Attributes the group doesn't know, set before its scripts run: they get them as onSetXuiParam
    // (Wasabi's Group::onUnknownXuiParam; later ones go straight to the running scripts).
    std::vector<std::pair<std::string, std::string>> unknown_params;
    // its XML attributes' names as written (XmlNode::raw_names), for onSetXuiParam
    std::vector<std::pair<std::string, std::string>> raw_param_names;

    // Without w/h: the size based on autowidthsource/autoheightsource's child, else default_w/h, else the
    // background's size, else BaseWnd's suggested 320x200 (Group::getPreferences ends at EmbeddedXuiObject's
    // BaseWnd::getPreferences)
    int auto_width() const override;
    int auto_height() const override;
    // autowidthsource / autoheightsource: the child whose size gives the group's (Wasabi's Group::getWidthBasedOn /
    // getHeightBasedOn; the first result is kept, as Wasabi's lastget*basedon)
    std::string auto_w_source, auto_h_source;
    mutable int based_w = INT_MIN, based_h = INT_MIN;
    int size_based_on(bool horz) const;
    // Wasabi's Group::childNotify(AUTOWHCHANGED): a child's own size changed (a Text's text); the groups sizing
    // themselves from it (autowidthsource / autoheightsource) measure again and lay out anew
    static void child_auto_size_changed(GuiObject& child);
    bool default_w_given = false, default_h_given = false;
    // No w/h anywhere (XML, groupdef, background): Wasabi leaves the size unset and still draws and hits
    // the children, so the empty rect doesn't clip them.
    bool unsized() const { return !w_set && !h_set && default_w <= 0 && default_h <= 0 && !base_texture(); }
    void update_rect(const RECT& parent) override;
    void paint(Surface& s, int alpha) override;
    GuiObject* hit_child(POINT p) override;
    void on_init() override;

    // Child lookup by id (case-insensitive); find searches nested groups too.
    GuiObject* get_object(const std::string& id) const;
    GuiObject* find_object(const std::string& id) const;
    // BaseWnd::findWindowChain (an ObjectActuator's target: sendparams, hideobject): this group's objects, then up
    // the tree, each ancestor and its other branches in turn
    GuiObject* find_object_chain(const std::string& id) const;
    // sendparams / hideobject whose target wasn't found while this group had no parent (a script's newGroup):
    // Wasabi's ObjectActuator acts at its init, so they run when init() attaches the group (Engine::run_actuators)
    std::vector<const XmlNode*> pending_actuators;
    // sendparams / hideobject made while the layout was built: ObjectActuator acts at its own init, after the
    // objects before it in the group inited (a group's scripts start then), so they wait for start_group_scripts
    // to reach their place (at: the number of children made before them). The targets are those found then.
    struct DeferredActuator {
        size_t at = 0;
        const XmlNode* node = nullptr;
        std::vector<Ref<GuiObject>> targets;
    };
    std::vector<DeferredActuator> deferred_actuators;
    bool scripts_started = false; // start_group_scripts reached it

    void paint_children(Surface& s, int alpha);
    // Wasabi (Group::setBaseTexture): a group with a background is shaped by the background's opaque pixels
    // (scaled to the group), widened by the shapes of children with sysregion="1"; it draws its children
    // only inside that shape. Adds the shape to mask (area-sized, area in layout coordinates).
    // paint_clip: BaseWnd::paintTree's clip for a virtual group, its own region united with the composed one
    // ("and" children narrow only the composed one: Anexa's clock hands, sysregion="AND", rotate past their shapes).
    void add_shape(std::vector<uint8_t>& mask, const RECT& area, int min_alpha = 1, bool paint_clip = false);
    bool background_has_holes();
    // Its background's region (RegionI: the pixels with alpha) is empty: Wasabi's Group::getBaseTextureWindow then
    // passes to the parent's.
    bool background_region_empty();
    const Bitmap* m_empty_img = nullptr;
    RECT m_empty_src{};
    bool m_empty = false;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
    bool reports_params() const override { return xui_params.empty(); }

private:
    const Bitmap* m_holes_img = nullptr;
    RECT m_holes_src{};
    bool m_holes = false;
};

// Winamp's built-in Wasabi:TitleBar (group "wasabi.titlebar"), as the system skin defines it (parts/skin.xml): the
// title text "window.titlebar.title" centred on the layout's width, the streak groups "wasabi.titlebar.streak.left"
// and ".right" filling the rest on either side (Winamp's titlebar.maki, done here). padtitleleft / padtitleright:
// space kept free at either end.
class TitleBar : public Group {
public:
    using Group::Group;
    void update_rect(const RECT& parent) override;
    bool apply_param(const std::string& name, const std::string& value) override;
    int pad_left = 0, pad_right = 0;
};

class Layout : public Group {
public:
    Layout(Engine* e, Container* c);
    // BaseWnd::handleVirtualChildMsg: a disabled object takes nothing, and nothing under it does: the layout itself
    GuiObject* hit_child(POINT p) override;
    Container* container = nullptr;

    bool resizable = true;
    bool scalable = true; // scalable=0: its scale grips do nothing (Wasabi's default 1)
    // Wasabi's desktop alpha (off unless desktopalpha= or alphabackground= turns it on): on, the window has
    // per-pixel alpha; off, it is cut to the background's fully opaque pixels and drawn opaque (Engine::render).
    bool desktop_alpha = false;
    // What Wasabi uses (Layout::isDesktopAlphaSafe): desktop_alpha, unless an object of the layout is a real window
    // (GuiObject::breaks_desktop_alpha). Then the layout is drawn as without desktop alpha.
    bool desktop_alpha_on() const;
    // A web page among its objects, shown or not (Browser): Winamp's real child window turns desktop alpha off there
    // (Group::isDesktopAlphaSafe) and draws the layout opaque in its window region. We keep desktop alpha (by decision)
    // but cut the window to that region (Engine::render).
    bool has_web_page() const;
    // alphabackground=: Wasabi's Layout::getBaseTexture draws it instead of background while desktop alpha is on.
    std::string alpha_background;
    BitmapRef alpha_background_bmp;
    const BitmapRef& base_texture() const override {
        return alpha_background_bmp && desktop_alpha_on() ? alpha_background_bmp : background_bmp;
    }
private:
    mutable unsigned long long m_alpha_checked = ~0ull;
    mutable bool m_alpha_safe = true;
    mutable unsigned long long m_web_checked = ~0ull;
    mutable bool m_web_page = false;
public:
    // lockto="<container>,<layout>": kept at its x/y inside that layout, moved and scaled with it (Wasabi's
    // Layout::lockTo / updateLockedLayouts); owner="<container>,<layout>": that layout's window owns this one (stays
    // above it, minimized with it; Layout::getCustomOwner). Engine::locked_to / owner_of resolve them.
    std::string lock_to, owner;
    // its x=/y= (-1: none, Wasabi's AUTOWH): used only where it's locked (a window otherwise opens at the container's
    // or the saved position)
    int lock_x = -1, lock_y = -1;
    // noparent=1: not owned by the main window; only such windows take ontop=1 (as Wasabi's
    // Layout::updateOnTop) instead of following Always on top.
    bool no_parent = false, on_top = false;
    bool no_activation = false; // noactivation=: a click doesn't activate its window (Wasabi's wantActivation)
    bool no_dock = false;       // nodock=: other windows don't snap or dock to it
    bool owner_resize = false;
    // The window's opacity is Engine::opacity: a layout's own alpha= or a script's setAlpha shows only on a
    // noparent=1 window (Pebble's glass alpha="175" and shade alpha="100" show at the user's opacity).

    // Screen position (window) and size; the window code syncs these.
    int screen_x = 0, screen_y = 0;
    bool placed_by_switch = false; // screen_x/y come from the layout it replaced (Container::switch_to)
    bool placed_at_load = false;   // screen_x/y set by Host::initial_place, then maybe moved by the skin's scripts
    // screen_x/y and the size set by a script's resize (or setXmlParam x/y) before its window opened: Wasabi's window exists from the
    // container's init and is moved there, the saved place loaded before (Ebonite_2_1's notifier, a dynamic container
    // resized to the screen's corner, then shown)
    bool placed_by_script = false;
    // moved by a script (resize, setXmlParam x/y, a position target) since the skin loaded: center_skin leaves it
    // where the script put it (Atomic_v1-1's notifier, placed in the work area's corner, was shifted off the screen)
    bool moved_by_script = false;
    // a shown window resized by a script (resize(), setXmlParam w/h, a size target: Winamp_Modern's drawer): its size
    // is saved as a user's (Layout::savePosition always saves the size), so it comes back at it after a restart
    bool sized_by_script = false;
    bool unlinked = false;         // unlinked="1": a layout switch doesn't move it to the old layout's place
    // linkwidth/linkheight="<layout id>": that layout of the container takes this one's width/height when
    // this one is resized (Wasabi's Layout::onResize), unless either is unlinked
    std::string link_width, link_height;
    bool in_link_width = false, in_link_height = false;
    // <snappoint id x y relatx relaty>: windows snap so that points with the same id meet, and move
    // together while they do (Wasabi's SnapPoint). relat 0: x/y from the right/bottom edge.
    struct SnapPoint {
        std::string id;
        int x = 0, y = 0;
        bool from_left = true, from_top = true;
    };
    std::vector<SnapPoint> snap_points;
    // snapadjustleft/top/right/bottom, Layout.snapAdjust(): snapping and docking edges this far inside the window.
    RECT snap_adjust{};
    void set_snap_adjust(const RECT& r);
    void layout_now(); // recompute all rects from w/h
    bool shown = false;
    bool shown_once = false; // Engine::show: its first show resizes it (onResize)
    void* window = nullptr; // platform window, owned by the host

    // clamp: to the layout's own minimum/maximum (not for a script's resize without enforcers: has_size_enforcers)
    void set_size(int nw, int nh, bool clamp = true);
    // Inner groups with size limits (Wasabi's min/max enforcers, propagatesize groups): only then does BaseWnd::resize,
    // a script's resize, hold the window to the limits
    bool has_size_enforcers() const;
    // A visible WindowHolder of the shown layout that takes its window as it shows (autoopen, a component's guid):
    // Wasabi's WindowHolderWnd::onInsert makes it a min/max enforcer of its layout.
    bool holds_window() const;
    // minimum/maximum size limits; user: also the inner groups' limits (plus what's around them), as
    // Wasabi's min/max enforcers, for resizing by the user
    void clamp_size(int& nw, int& nh, bool user = false) const;
    void size_limits(int& mnw, int& mnh, int& mxw, int& mxh) const; // the user limits (0: none)
    // The resize= mode left once axes the user can't resize (not resizable, or min >= max) are dropped.
    std::string user_resize_mode(const std::string& mode) const;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

class Container : public ScriptObject {
public:
    Container(Engine* e);
    ~Container() override;
    std::string id;
    std::wstring name;
    bool named = false; // name= given (else name is the id; Winamp's window title is then empty)
    bool default_visible = true;
    // nomenu="1": not in the Windows menu (gen_ff's wantContainerInMenu); Quinto_5.4's components open through
    // their own config attributes, which their scripts read (the power LED lit on play)
    bool nomenu = false;
    int default_x = -1, default_y = -1;
    bool dynamic = false;
    bool script_made = false; // System.newDynamicContainer's: destroyed when closed (Engine::destroy_container)
    // The skin's Video window (id video/vid, or the video component): never shown, foobar2000 plays no video (its
    // toggles open the Video element chosen in prefs Modern > Default windows instead).
    bool video = false;
    // window_alias of its component= (e.g. "pledit": Barracuda_Winamp's playlist, id "normal")
    std::string component;
    std::vector<Ref<Layout>> layouts;
    Layout* current = nullptr;
    // Wasabi's currentLayout is -1 until the container is first shown or switched: a script's switchToLayout
    // before that (a skin-level script's onScriptLoaded runs while the skin is parsed) is a switch even to the
    // layout current holds, and fires onSwitchToLayout (CCZ_Skateboard keeps its mode from it)
    bool layout_chosen = false;
    std::wstring script_id() const override { return widen(id); }

    Layout* get_layout(const std::string& id) const;
    void switch_to(Layout* l);
    void show();
    void hide();
    bool visible = false;
};

class Layer : public GuiObject {
public:
    Layer(Engine* e, ClassId c, Group* parent) : GuiObject(e, c, parent) { rectrgn = true; } // Layer::Layer: setRectRgn(1)
    std::string image_id;
    BitmapRef image;
    bool tile = false;
    // region="<bitmap>" ("!" inverts): Layer::setRegionFromBitmap, the painting clipped to its pixels
    // (Layer::onPaint's secrgn) at the layer's corner: IMAX_Nascar_3D's rotated needle.
    BitmapRef paint_region;
    bool paint_region_inverted = false;
    std::string inactive_image_id;
    BitmapRef inactive_image;
    // <albumart> (gen_ff AlbumArt): a load asked for (refresh, isLoading) and not done; noautorefresh: no load of
    // its own on a track change while shown, refresh only
    bool art_loading = false;
    bool art_noautorefresh = false;
    // An image whose file doesn't load: SkinBitmap's "bitmap not found" image (wasabi.bitmapnotfound), 64x64, sizes
    // the layer; not drawn (Winamp's art), but its rect takes clicks (Nokia_X6's display.back.line over the Vis)
    bool image_missing = false;
    int auto_width() const override { return image ? image.width() : image_missing ? 64 : 0; }
    int auto_height() const override { return image ? image.height() : image_missing ? 64 : 0; }
    void paint(Surface& s, int alpha) override;
    void paint_layer(Surface& s, int alpha);
    void on_init() override;
    bool hit(POINT p) const override;
    // The image pixel under a layout point (premultiplied ARGB).
    virtual uint32_t pixel_at(POINT p) const;
    void set_image(const std::string& id);
    void reload_images() override;

    // Wasabi's layer effects (Layer::fx_*, FxDynamicMove: AVS's dynamic movement): a grid of source points from
    // the script's fx_onGetPixelR/D (polar) or X/Y (rect) per point, interpolated in 16.16 fixed point over the
    // layer, its image (or, bgfx, what is under it) sampled there; fx_onGetPixelA blends (alphamode).
    struct Fx {
        bool on = false, wrap = false, rect = false, bgfx = false, clear = true, local = true, realtime = false;
        bool bilinear = true, alphamode = false, alphaonce = false;
        int grid_x = 16, grid_y = 16, delay = 35;
        // FxDynamicMove's state: its canvas (kept between paints), the last table (an unchanged one isn't
        // drawn again: with clear, the canvas stays cleared) and the A values (alphaonce: asked once)
        std::vector<uint32_t> canvas;
        int cache_w = 4, cache_h = 4;
        std::vector<int> table, last_table;
        int last_tw = 0, last_th = 0, last_pitch = 0, last_xres = 0, last_yres = 0;
        bool flush = false, need_alpha = true;
        std::vector<double> alpha;
        long long next_tick = -1; // realtime: fx_onFrame every delay ms (FX_TIMER)
    } fx;
    void fx_set_enabled(bool on);
    void fx_set_grid(int x, int y);
    void fx_restart();
    bool fx_tick(double now); // realtime: true when a frame ran (repaint)

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
    // FxDynamicMove::render: out (the canvas, w x h, pitch cache_w) from input (tw x th, pitch); false: cached
    void fx_render(int w, int h, const uint32_t* input, int tw, int th, int pitch);
    void fx_paint(Surface& s, int alpha);
};

class AnimatedLayer : public Layer {
public:
    using Layer::Layer;
    // start_frame / end_frame -1: unset (Wasabi's startframe / endframe; getStartFrame reads 0, getEndFrame the last;
    // play() goes to the raw startframe, so a script's play() without one starts at -1, a step before frame 0)
    int frame = 0, start_frame = -1, end_frame = -1, speed = 200;
    int frame_w = 0, frame_h = 0;
    bool playing = false, autoplay = false;
    int autoreplay = 1; // as Wasabi keeps it: WTOI of autoreplay=, setAutoReplay's int; getAutoReplay returns it
    bool paused = false; // ANIM_PAUSED: pause() again resumes it
    // Its frame timer (speed ms) on Wasabi's multiplexer: the tick of its next run (-1: (re)started at the next
    // tick()), the time of its last run and the runs lost to late ticks (TimerMultiplexer::runTimer's skip).
    long long next_tick = -1;
    double last_run = -1;
    float lost = 0; // a float, as MultiplexedTimer::lost (0.1f ten times is past 1: the skip comes a tick earlier than in double)
    // a speed of MAX_TIMER_DELAY (1000) or more: a low precision timer (TimerMultiplexer::addTimer), due at
    // next_ms (nexttick); next_tick is then the last multiplexer tick looked at
    long long next_ms = 0;
    bool step_frames(int skipped, long long tick, bool low_res); // AnimatedLayer::timerCallback
    void restart_timer(); // play / resume / setSpeed: its timer set again
    int frame_count() const;
    uint32_t pixel_at(POINT p) const override;
    int auto_width() const override;
    int auto_height() const override;
    void paint(Surface& s, int alpha) override;
    void on_init() override;
    bool tick(double now); // true when the frame changed

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// Wasabi's Menu (XuiMenu): a menu bar entry. Its normal=, hover= and down= objects (found from its group) show its
// state; a left click opens the player menu named by menu= ("wa5:file"...) under it (Host::open_menu). While it is
// open, the mouse moving onto another Menu of the same menugroup= switches to that one, and Left / Right go to the
// prev= / next= Menu (the UI's menu loop).
class Menu : public GuiObject {
public:
    Menu(Engine* e, Group* parent);
    std::string menu, menugroup, next, prev; // menu lowercase
    bool spawned() const { return m_spawned; }
    void set_spawned(bool on); // XuiMenu::onOpenMenu / onCloseMenu: the objects, then the script's event
    void spawn();              // opens it (a click, sendAction("open"), spawnMenu)
    Menu* sibling(const std::string& id) const; // next= / prev=: a Menu found from its group
    void update_objects();
    void on_init() override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_enter() override;
    void on_mouse_leave() override;
    bool on_action(const std::string& action, const std::string& param) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    GuiObject* object(const std::string& id) const;
    std::string m_normal, m_hover, m_down;
    bool m_spawned = false, m_in_area = false;
};
// The menus a Menu object opens here (menu=, lowercase): gen_ff's twelve (main window, playlist, library menu bars).
bool menu_supported(const std::string& lower_menu);

// Button actions the engine and the UI handle (keep in step with ModernUI::action and Button's own).
bool is_supported_button_action(const std::string& lower_action);
// An action Winamp has (built in or registered by gen_ff); others do nothing there, so they are no gap here.
bool winamp_knows_action(const std::string& lower_action);
// Actions of declined features, not reported: MB_* (the embedded web browser), VID_* (video: foobar2000 plays none).
bool declined_action(const std::string& lower_action);
class SkinData;
// Nine parts (top-left .. bottom-right) over r as Wasabi's grid: corners as they are, edges and middle tiled.
void paint_grid(Surface& s, const RECT& r, const BitmapRef* parts, int a);
// Wasabi's system button (drawSysObject): the skin's wasabi.button.* (or studio.button.*) parts, the
// pressed ones when down; our own default_button_art when the skin has none.
// standin_fill: instead of our default art, that colour (Engine::fallback_texture_area finding our stand-ins)
void draw_button_art(const SkinData& skin, Surface& s, const RECT& r, bool down, int a, uint32_t standin_fill = 0);
// Our own grey button (instead of Winamp's system-skin art): a translucent dark ring, a black outline, a
// 1px bevel and a shaded face, darker when down; colors through the skin's "Buttons" theme group (none
// without a skin).
void default_button_art(const SkinData* skin, Surface& s, const RECT& r, bool down, int a);
// Winamp's playlist commands in a frame's status bar (LayoutStatus, Wasabi's StatusBar): Add Rem Sel Misc packed
// at its left, List at its right.
extern const wchar_t* const status_command_names[5];
// The status bar a playlist holder's commands go to: the one nearest the holder (in its group, else in the
// nearest ancestor's: Compact's playlist group has its own, its AVS panel another before it); not one for the
// system buttons only (includeonly="{system}"). None: the holder has no status bar.
GuiObject* playlist_status(GuiObject& holder);
// Whether that status bar shows command k: its exclude= and includeonly= lists, ";"-separated names, any case
// (StatusBar::regenerate).
bool status_shows_command(const GuiObject& status, int k);
// Command k's button rect in a bar of that client rect (ButtBar: packed from the edges, no gap, the full
// height, each ButtonWnd::getWidth wide); empty for one the status bar doesn't show.
RECT status_button_rect(Engine& e, const GuiObject& status, const RECT& client, int k);
// The widths the buttons take at the status bar's left and right (StatusBar's bbleft / bbright).
std::pair<int, int> status_button_span(Engine& e, const GuiObject& status);
// cfgattrib= items the UI maps to foobar2000 (Host::cfg_attrib).
bool cfg_attrib_supported(const std::string& lower_key);
// "{guid};name" for a config item and attribute (lowercase); scripts may name Winamp's items instead
// of giving their GUIDs ("Options", "Playlist Editor").
std::string cfg_key(const std::string& item, const std::string& attr);
// Winamp features declined by decision (not reported as unsupported; their controls stay as they are):
// crossfading (foobar2000 has none). Takes any lowercase config key, action, param or report line.
bool declined_feature(const std::string& lower_text);
// Script events and functions left out by decision ("Class.name"): not reported as gaps.
bool declined_script(const std::string& key);
// Script events and functions skipped by decision ("Class.name"): the reason, reported as "ignored"; else null.
const char* ignored_script(const std::string& key);
// Script events and functions Winamp 5 does nothing with either ("Class.name"): their gap lines go to log_debug.
bool winamp_inert_script(const std::string& key);
// An XML tag Winamp 5 doesn't make either (misspelt, a plug-in's): its warning goes to warn_debug.
bool winamp_lacks_tag(const std::string& tag);
constexpr char cfg_always_on_top[] = "{280876cf-48c0-40bc-8e86-73ce6bb462e5};always on top";
// Wasabi's Options "Enable docking" (options.cpp, TRUE): windows snapping to each other and the screen edges, our
// Docking option (config::snap)
constexpr char cfg_docking[] = "{280876cf-48c0-40bc-8e86-73ce6bb462e5};enable docking";
// Wasabi's Options "Find open rect" (options.cpp, FALSE): a window shown later placed off the others. Kept as a
// setting only: gen_ff offers no switch for it and skins only turn it off (Bento's and the notifier scripts' load)
constexpr char cfg_find_open_rect[] = "{280876cf-48c0-40bc-8e86-73ce6bb462e5};find open rect";
constexpr char cfg_repeat[] = "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d};repeat";   // 0 off, 1 all, -1 track
constexpr char cfg_shuffle[] = "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d};shuffle"; // 0/1
// Wasabi's UIOptions: the mode all Vis objects follow (0 off, 1 spectrum, 2 oscilloscope)
constexpr char cfg_sa_mode[] = "{9149c445-3c30-4e04-8433-5a518ed0fdde};spectrum analyzer mode";
// Wasabi's UIOptions "Enable desktop alpha": always on by decision (reads 1; writes are ignored and the controls
// linked to it stay as they are).
constexpr char cfg_desktop_alpha[] = "{9149c445-3c30-4e04-8433-5a518ed0fdde};enable desktop alpha";
// Winamp's text scroll speed (Modern Skins prefs slider): read by skins' own tickers (Ebonite's OneDirectionText:
// 20 / speed ms a step); its default, 1/3, as Wasabi's _float stores it ("%f"). foobar2000 has none: fixed.
constexpr char cfg_text_ticker_speed[] = "{9149c445-3c30-4e04-8433-5a518ed0fdde};text ticker speed";
// Wasabi's UIOptions "Enable tooltips": ours, Winamp Skins > Tooltips (config::tooltips)
constexpr char cfg_tooltips[] = "{9149c445-3c30-4e04-8433-5a518ed0fdde};enable tooltips";

// Button actions whose lit state follows their own setting (EQ on/auto, repeat, shuffle), not a window.
inline bool own_state_action(const std::string& a) {
    return a == "eq_toggle" || a == "eq_auto" || a == "repeat" || a == "toggle_repeat" || a == "shuffle" ||
           a == "toggle_shuffle";
}

class Button : public GuiObject {
public:
    using GuiObject::GuiObject;
    BitmapRef image, hover, down, active;
    std::string action, param;
    std::wstring text;
    bool activated = false;
    bool toggle = false; // ToggleButton
    bool nstates_tag = false; // <NStatesButton> (NStatesTgButton): only it takes nstates, cfgvals, autoelements
    bool autotoggle = true; // ToggleButton's autotoggle=0: a click keeps the state (onToggle still fires)
    bool center_image = false; // center_image="1": the image at its own size, centred (ButtonWnd's center_bitmap)
    // ButtonWnd's borders: the button paint set (BUTTONUP / BUTTONDOWN) under the image, the whole rectangle taking
    // the mouse (setRectRgn). A skin Button has none unless borders="1" (Button's constructor: setBorders(FALSE));
    // Wasabi:Button keeps ButtonWnd's default, on.
    bool borders = false;
    int cfgval = 1;      // ToggleButton: the cfgattrib value when on
    // NStatesButton (nstates > 1): clicks cycle the states; state N shows <image>N, <downimage>N and
    // <hoverimage>N unless autoelements="0"; cfgvals="a;b;..." are the states' cfgattrib values (else N).
    int nstates = 0, state = 0;
    bool one_visual_state = false;
    std::string cfgvals, image_id, down_id, hover_id;
    void set_state(int n);
    int state_cfgval() const;
    void set_cfg_value(int v); // shows a cfgattrib value (Wasabi's setActivatedButton)
    void on_init() override;
    void reload_images() override;
    // the image's size; without one, its text's (ButtonWnd::getWidth / getHeight: Cyborg_Amp's text buttons)
    int auto_width() const override;
    int auto_height() const override;
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    void on_mouse_enter() override;
    void on_mouse_leave() override;
    bool hit(POINT p) const override;
    void check_state() override;
    bool rgn_hover = false; // check_state: hit by the hover image's region
    bool wants_capture() const override { return true; }
    void click();

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// Winamp's Wasabi:Button / Wasabi:ToggleButton when the skin doesn't define them: a Button (ToggleButton) with
// borders="1", clicked over its whole rect (wasabi.button.group): the button art, then the image, then the text.
class WasabiButton : public Button {
public:
    WasabiButton(Engine* e, ClassId c, Group* parent) : Button(e, c, parent) { rectrgn = borders = true; }
    int auto_width() const override { return GuiObject::auto_width(); }
    // no h=: the groupdef's h="21" (wasabi.button.group / wasabi.togglebutton.group; machina's help "switch")
    int auto_height() const override { return 21; }
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

class Slider : public GuiObject {
public:
    using GuiObject::GuiObject;
    // No w=/h=: BaseWnd's suggested 320x200 (SliderWnd doesn't override getPreferences), as Group::updatePos takes
    // it (Official_Hot_Action_Cop_Skin's volume handcuff: a vertical thumb centred in 320 px from x=-142).
    int auto_width() const override { return 320; }
    int auto_height() const override { return 200; }
    bool stays_entered_on_release() const override { return true; } // SliderWnd::onLeftButtonUp
    bool enters_on_press() const override { return true; }
    BitmapRef thumb, thumb_down, thumb_hover, bar_left, bar_middle, bar_right;
    // no thumb= (or an empty one): Wasabi's AutoSkinBitmap has no name, so getBitmap() is NULL and SliderWnd uses
    // its 16x16 default and paints it red. A named thumb that isn't found (Troy's "fake") is an empty bitmap.
    bool no_thumb_name = true;
    bool vertical = false;
    int low = 0, high = 255;
    int position = 0;
    // Wasabi's seeker (SSeeker) runs 0..65535 and shows scripts that / 256 (scriptDivisor): the thumb is
    // placed from this finer value, set from the playback position; -1: from position (set by a script or drag)
    int seek_fine = -1;
    int seen_player = INT_MIN; // the player's volume / pan last seen (sync_from_player)
    std::string action, param;
    int drag_offset = 0;
    // Wasabi's hot position: a drag that ends within hot_range of it snaps there (hotpos=/hotrange=;
    // EQ sliders 0 unless Shift is held). hot_range -1: 7.5% of the slider's length.
    bool has_hot = false;
    int hot_pos = 0, hot_range = -1;
    int snap_hot(int pos) const;
    bool dragging = false;
    // from_user: also sets the player (or the cfgattrib); snap: the pan snaps near the center (a drag, not a script)
    // always: as SliderWnd::onMouseMove, onSetPosition (and the action) even when the position stays
    void set_position(int pos, bool from_user, bool snap = true, bool always = false);
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_enter() override;
    void on_mouse_leave() override;
    bool wants_capture() const override { return true; }
    // Pulls the bound value from the player (volume, seek, ...).
    void sync_from_player();
    void on_init() override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
    RECT thumb_rect() const;
    int pos_from_point(POINT p) const;
};

// Tests: tickers off (ticker="1" ignored): the test Winamp's gen_skintest turns every Text's ticker off, so captures
// show the texts unscrolled ("/winamp_skin_tickers:off", modern_harness --compare).
extern bool g_test_tickers_off;

class Text : public GuiObject {
public:
    using GuiObject::GuiObject;
    std::wstring text;           // explicit text (setText / text param), through parse_text
    // Text::parseText: a typed "\n" (backslash, n) becomes a line break; by decision also Windows (CR LF) and lone
    // CR line breaks, which Winamp draws as boxes (its XML parser makes those in attributes spaces)
    static std::wstring parse_text(const std::wstring& s);
    std::wstring alternate;      // setAlternateText (wins while set, for a second)
    double alternate_until = 0;
    std::string display;         // songname, time, ...
    std::vector<std::string> cbsources; // display="componentbucket": the buckets by id (Text::addCBSource), else its window's
    std::string font = "Arial";
    int font_size = 14;
    COLORREF color = RGB(255, 255, 255);
    COLORREF shadow_color = 0;
    std::string color_param, shadow_color_param; // as given (an RGB value or a skin color's id): Text::paint themes them
    // TextBase's color is a FilteredColor: filtered (the theme's "Text" group) when first fetched (GetFontInfo: a paint,
    // or getTextWidth when the text changes), kept until the skin part iterator moves; an RGB color set after that
    // (setColor) stays as given. The skin's load moves it once its windows are built (Engine::start), so this
    // shows in what's made or changed later: Psonidelic_v2's playlist frame (a dynamic container, its text before
    // its color) keeps #ffffff white.
    bool color_fetched = false, color_raw = false;
    int shadow_x = 0, shadow_y = 0;
    bool shadow = false;
    std::string align = "left", valign = "center";
    bool bold = false, italic = false, antialias = true;
    int bold_strength = 0; // Wasabi's bold is a number: FreeType's faux bold blends its last pass differently at 2
    // Wasabi's TextBase alternate font (altfont=, altfontsize=, altbold=, altitalic=, altantialias=, altcolor=, and Text's
    // altvalign=: valign[1]): drawn
    // instead of the font above while Host::alt_fonts() is on, except for 7-bit text when Host::alt_fonts_keep_7bit().
    // font=, fontsize=, bold=, ... set both. While it's in use (alt_on) the fields above hold it and alt_set the font.
    struct FontSet {
        std::string font = "Arial", color_param, valign = "center";
        int font_size = 14, bold_strength = 0;
        bool bold = false, italic = false, antialias = true;
        COLORREF color = RGB(255, 255, 255);
    };
    FontSet alt_set;
    bool alt_on = false;
    void swap_alt_font();
    // Picks the font for the text as Winamp's Text does for its printed text (paint, sizes).
    void choose_font(const std::wstring& t) const;
    bool ticker = false;
    bool wrap = false;
    // A Wasabi:Text: in Winamp the XUI group wasabi.text.group (h=12) holding a text with relatw=1. Without w/h it
    // is the group's size: BaseWnd's suggested width 320 (the group has no default_w), its h 12 (Triton's corner mode
    // text, cut 320 px from its x), not the text's own.
    bool xui_group_size = false;
    int ticker_offset = 0;
    double ticker_next = 0;
    bool ticker_back = false; // scrolling back to the start
    int ticker_step = 1;      // tickerstep=: px a step
    int offset_x = 0, offset_y = 0;
    int time_colon_w = -1; // timecolonwidth=: the colon's advance in times (-1: its own width)
    bool force_fixed = false; // forcefixed=: times laid out in cells as wide as "0"
    int force_case = 0;       // forceupcase= (1) / forcelocase= (-1): the text drawn in that case
    bool time_remaining = false;
    bool show_len = false;
    std::string timer_off_style;
    std::wstring last_shown;
    // Text::onTextChanged: fires the script event when the printed text changed (case-insensitively) since
    // the last time; display-driven changes too, shown or hidden.
    void notify_text_changed();
    void on_init() override;
    std::wstring last_notified;
    std::wstring shown_text() const;
    // shown_text as drawn and sized (forceupcase / forcelocase); getText still gives shown_text.
    std::wstring drawn_text() const;
    int drawn_width() const; // its width (the ticker scrolls it)
    int scroll_span() const; // how far the ticker scrolls it (<= 0: not at all)
    int pad_layout(int& x) const; // with leftpadding / rightpadding: where it starts, and the ticker's length
    int text_width() const;
    int auto_width() const override;
    int auto_height() const override;
    void paint(Surface& s, int alpha) override;
    void paint_passes(Surface& s, int alpha);
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    bool tick(double now);
    bool nograb = false;
    bool is_song_title() const { return display == "songname" || display == "songtitle" || song_ticker; }
    bool song_ticker = false; // a SongTicker
    std::string rclick_action; // rightclickaction=, lowercase
    bool rclick_ran = false;   // the last right press ran rclick_action (no menu at the release)
    int lpadding = 0, rpadding = 0; // leftpadding= / rightpadding=
    void on_dblclick(POINT p) override;

private:
    // Dragging a scrolling text scrolls it by hand (Winamp's grab); auto-scroll waits meanwhile.
    bool m_grab = false;
    int m_grab_x = 0;

public:

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// gen_ff's SongTicker (<songticker>, wa2songticker.cpp): a TextBase (Text's font, colour, padding, align and click
// parameters, not its others) showing the current entry's title and " (m:ss)", or the player's version while there's
// none, at the top of its box. Too wide for it, it scrolls (ticker=scroll, the default: the title, " *** ", the
// title again, round and round), bounces (ticker=bounce: back and forth, 2 s at each end) or stays (ticker=off); a
// drag moves it. A pixel every 39 ms (Winamp's default Text Ticker Speed 1/3, increment 1). No script class of its own.
class SongTicker : public Text {
public:
    SongTicker(Engine* e, Group* parent);
    enum class Mode { off, scroll, bounce };
    Mode mode = Mode::scroll;
    std::wstring shown() const; // the title (m:ss), or the version
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    bool tick(double now);

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    int width_of(const std::wstring& t) const; // Canvas::getTextWidth
    // where it is (SongTicker::getBufferPaintSource): position kept in range for the text; whether it rotates
    bool place(const std::wstring& disp, int& padded, int& cycle);
    int m_position = 0, m_direction = 1, m_skip = 0;
    double m_last = -1;
    bool m_grabbing = false;
    int m_grab_at = 0;
};

// Wasabi's SAWnd: Winamp's 75 x 16 cell analyser picture (72 x 16 of it shown), stretched onto the object.
class Vis : public GuiObject {
public:
    Vis(Engine* e, ClassId c, Group* parent);
    int mode = 1; // Wasabi's config_sa: 0 off, 2 oscilloscope, anything else the spectrum analyser
    // setRealtime / getRealtime (SAWnd sets 1 at init): Wasabi repaints each frame at once (cascadeRepaint) instead of
    // at the next WM_PAINT; ours presents every changed window in the tick that changed it, so it's only kept
    int realtime = 1;
    // Wasabi's palette, bottom band first. Its defaults are packed from signed chars, which drops 1 from
    // a component followed by one >= 128; colors from the skin are exact.
    COLORREF bands[16] = {RGB(23, 132, 8),  RGB(40, 148, 0),   RGB(48, 156, 8),   RGB(56, 181, 16),
                          RGB(49, 190, 16), RGB(40, 206, 16),  RGB(147, 222, 33), RGB(188, 222, 41),
                          RGB(213, 181, 33), RGB(221, 165, 24), RGB(198, 123, 8),  RGB(214, 115, 0),
                          RGB(214, 102, 0), RGB(214, 90, 0),   RGB(206, 41, 16),  RGB(239, 49, 16)};
    COLORREF peak = RGB(149, 149, 150);
    COLORREF osc[5] = {RGB(254, 254, 255), RGB(213, 213, 222), RGB(180, 188, 189), RGB(159, 169, 175), RGB(147, 155, 165)};
    bool peaks = true;
    int falloff = 2, peak_falloff = 1;
    int coloring = 0;  // 0 normal, 1 fire, 2 line
    bool thin = false; // bandwidth="thin"
    int osc_style = 1; // 0 dots, 1 joined points (oscstyle="solid"), 2 filled from the centre ("lines")
    bool flip_h = false, flip_v = false;
    int speed_ms = 25; // 1000 / fps
    std::string gammagroup = "vis/eq"; // the color theme group its output goes through
    int auto_width() const override { return 76; }
    int auto_height() const override { return 16; }
    bool tick(double now); // runs the analyser's frames; true when the picture changed
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    void frame(const int* spec, const int* osc_data);
    int m_bx[75] = {}, m_peak[75] = {}; // bar height * 16, peak height * 256
    float m_peak_speed[75] = {};
    uint8_t m_cells[16][76] = {};       // palette index per cell (Wasabi's: 2..17 bands top down, 18..22 osc, 23 peak)
    double m_last = 0, m_pending = 0;
};

class Status : public GuiObject {
public:
    using GuiObject::GuiObject;
    BitmapRef playing, paused, stopped;
    // SStatus::getWidth / getHeight: the play bitmap's size, 16 x 16 without one (the stop / pause bitmap
    // stretched to it: Dragon_v3.0's statuses with only a stopBitmap or pauseBitmap)
    int auto_width() const override { return playing ? playing.width() : 16; }
    int auto_height() const override { return playing ? playing.height() : 16; }
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// 3x3 tiled frame (grid / progressgrid).
class Grid : public GuiObject {
public:
    Grid(Engine* e, ClassId c, Group* parent) : GuiObject(e, c, parent) { rectrgn = true; } // Grid::Grid: setRectRgn(1)
    BitmapRef parts[9]; // tl t tr l m r bl b br
    bool progress = false;
    // ProgressGrid's orientation= (pgorientationvalues, any case): the side it grows from; any other value (-1,
    // CoversOnly's "up") matches no case of getGridRect, so the whole grid shows whatever the progress
    enum Orient { o_none = -1, o_left, o_top, o_right, o_bottom } orient = o_right;
    void paint(Surface& s, int alpha) override;
    // A progress grid's drawn rect follows the playback position: true when it moved since the last call
    bool tick();

protected:
    RECT progress_rect() const;
    RECT m_shown_rect{-1, -1, -1, -1};
    bool apply_param(const std::string& name, const std::string& value) override;
};

// Wasabi's old Title (<titlebar>, widgets/title.cpp): its title= in capitals (as written: ":componentname" stays) in
// studio.component.title, centred 4 px clear of two streaks of wasabi.titlebar.*.active (paintset_renderTitle)
class OldTitleBar : public GuiObject {
public:
    using GuiObject::GuiObject;
    std::wstring title;
    bool streaks = true;
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// Wasabi's Edit (edit/wasabi:edit/wasabi:editbox; widgets/edit.cpp over wnd/wndclass/editwnd.cpp): a Win32 EDIT.
// The UI puts a real one over it (an owned popup, as layered windows can't show child windows); this
// object keeps the text and paints the same box for the window surface (the harness, screenshots).
class EditBox : public GuiObject {
public:
    using GuiObject::GuiObject;
    std::wstring text;
    int text_rev = 0;        // bumped when the skin sets the text; the UI copies it into the control
    bool multiline = false, vscroll = false, autohscroll = true, autoenter = false, password = false;
    bool autoselect = false, idle_enabled = true, autourl = false;
    bool select_all = false; // selectAll(): the UI selects the control's text
    bool take_focus = false; // setFocus(): the UI gives the control the keyboard focus
    // Wasabi:EditBox is the group wasabi.edit: the skin's wasabi.objectframe.* grid around the edit, 1 px in.
    bool framed = false;
    RECT box_rect() const { return framed ? RECT{m_rect.left + 1, m_rect.top + 1, m_rect.right - 1, m_rect.bottom - 1} : m_rect; }
    void set_text(const std::wstring& t);
    // Colors as gen_ff's EditWnd (WASABI_EDITWND_LISTCOLORS): the list's colors when the skin has a
    // wasabi.list.background color, else Winamp's black box; the text there is the list text color
    // (Winamp's came out black, unreadable).
    COLORREF background() const;
    COLORREF foreground() const;
    // From the UI's control: typing, Enter, Escape, the idle timer.
    void edited(const std::wstring& t);
    void enter();
    void abort();
    void idle();
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& n, const std::string& v) override;
};

// A LayoutStatus of a skin with its own wasabi.statusbar group: Wasabi's StatusBar, that group its content
// (StatusBar's bg.setContent), between the command button bars (StatusBar::onResize). Without one: a Placeholder,
// painted as Winamp's own group.
class StatusBarGroup : public Group {
public:
    using Group::Group;
    bool reports_params() const override { return false; }
    void update_rect(const RECT& parent) override;
};

// Unsupported windows (browser, component, windowholder...): an inert placeholder.
class Placeholder : public GuiObject {
public:
    using GuiObject::GuiObject;
    bool reports_params() const override { return false; } // the object itself is reported (Engine::warn_stub)
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    bool wants_hand_cursor(POINT p) const override {
        const RECT r = link_rect();
        return PtInRect(&r, p) != FALSE;
    }

private:
    RECT link_rect() const; // Browser: where its url is drawn as a link (layout coordinates)
};

// Wasabi's EQVis (SEQVis): the equalizer's curve, a spline through the ten bands, over a line for the preamp.
class EqVis : public GuiObject {
public:
    using GuiObject::GuiObject;
    void paint(Surface& s, int alpha) override;
    bool tick(); // true when the EQ changed since the last paint

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    std::array<int, 11> values() const; // the ten bands and the preamp, -127..127
    COLORREF m_top = RGB(255, 255, 255), m_middle = RGB(255, 255, 255), m_bottom = RGB(255, 255, 255);
    COLORREF m_preamp = RGB(0x88, 0x88, 0x88);
    std::array<int, 11> m_drawn{};
    bool m_drawn_valid = false;
};

// Wasabi's Images (<images>, Wa2Slider): a filmstrip of frames spacing= px apart in images=, the one for the volume,
// balance or seek position (source=) drawn over the object: NEO's volume and pan bars.
class ImagesSlider : public GuiObject {
public:
    using GuiObject::GuiObject;
    void paint(Surface& s, int alpha) override;
    bool tick(); // true when the frame to show changed since the last paint

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    int frame() const;
    BitmapRef m_bitmap; // images= (Wa2Slider::onInit's SkinBitmap; no preferred size: w= and h= size it)
    int m_spacing = 0;
    int m_source = 0; // 1 volume, 2 balance, 3 seek
    int m_drawn = -1;
};

// Wasabi's Rect: a rectangle in a color, filled or as its edges.
class RectObject : public GuiObject {
public:
    using GuiObject::GuiObject;
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    // ScriptRect's SkinColor: the color element's (or literal "r,g,b") value through the color theme, in the
    // element's own gammagroup, else the rect's gammagroup= ("" by default: the theme's general adjustment only)
    COLORREF color() const;
    std::string m_color_id, m_gammagroup;
    COLORREF m_color = 0;
    bool m_filled = false;
    int m_edges = 15; // left 1, right 2, top 4, bottom 8
    int m_thickness = 1;
};

// Wasabi's Gradient (GradientWnd): a linear gradient through color points (points="pos=r,g,b[,a];..."), along the
// line from (gradient_x1, gradient_y1) to (gradient_x2, gradient_y2) in fractions of its size (0,0 to 1,1 by
// default), each scanline drawn between the points projected onto it. Always opaque where it reaches ("filled" is
// not one of its parameters); pixels no segment reaches stay Wasabi's start color (magenta).
class GradientObject : public GuiObject {
public:
    using GuiObject::GuiObject;
    void paint(Surface& s, int alpha) override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    float m_x1 = 0, m_y1 = 0, m_x2 = 1, m_y2 = 1;
    // Wasabi's default points until points= replaces them
    std::vector<GradientPoint> m_points{{0.0f, 0xff00ff00u}, {0.5f, 0x00ff0000u}, {1.0f, 0xff0000ffu}};
    std::string m_gammagroup;
};

// ComponentBucket (Winamp's Thinger): a scrollable row of buttons for the host's windows. Drawn with the
// skin's winamp.thinger.* bitmaps when it has them (Winamp took them from its own files), else with our
// own icons (the system skin's wsz.thinger.*). CB_PREV/CB_NEXT buttons scroll it while held, CB_PREVPAGE/CB_NEXTPAGE by
// a page.
// ComponentBucket2: wndtype="buck" (the default) holds Winamp's own items (here the host's); any other type the
// skin's groupdefs declaring windowtype=<type>, as child groups in a row (GroupWndCreateSvc).
class ComponentBucket : public Group {
public:
    enum class IconState { normal, hover, selected };
    ComponentBucket(Engine* e, Group* parent);
    void paint(Surface& s, int alpha) override;
    void on_init() override;
    void update_rect(const RECT& parent) override;
    GuiObject* hit_child(POINT p) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_leave() override;
    bool wants_capture() const override { return true; }

    bool tick(double now);     // scrolling and item state; true when it needs repainting
    void scroll_hold(int dir); // a CB_PREV/CB_NEXT button pressed (-1/+1) or released (0)
    void scroll_page(int dir); // CB_PREVPAGE/CB_NEXTPAGE
    int max_extent() const;    // all items plus margins (getMaxWidth/getMaxHeight)
    int scroll() const { return m_scroll; }
    bool is_vertical() const { return m_vertical; }
    void set_scroll(int v);
    int count() const { return int(m_items.size()); }
    std::wstring hover_text() const; // the hovered item's name, for display="componentbucket"
    // What a CB_* button drives: the bucket named by its cbtarget, else every bucket in its container.
    static std::vector<ComponentBucket*> targets(GuiObject& button);
    // A layout's bucket hover text (empty when none is hovered).
    static std::wstring hover_text_in(Layout* l);
    // ComponentBucket2::registerText with ids: each id's first bucket, in any window (getComponentBucket); an id no
    // bucket has: the buckets of the text's own window
    static std::wstring hover_text_of(Engine& e, const std::vector<std::string>& ids, Layout* own);

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    struct Slot {
        RECT r;
        int index;
    };
    std::vector<Slot> slots() const;
    int item_at(POINT p) const;
    SIZE item_size(const Host::BucketItem& it) const;
    int view() const { return m_vertical ? height() : width(); }
    void clamp_scroll();
    void refresh_items();
    BitmapRef skin_bitmap(const Host::BucketItem& it, const char* suffix) const;
    BitmapRef own_icon(const Host::BucketItem& it, IconState st) const;

    SIZE group_size(const Group& g) const; // its suggested size, scaled to the bucket like an icon
    void layout_groups();                   // the skin's item groups at their slots (onResize)
    bool own_items() const { return m_wndtype == "buck"; }

    std::vector<Host::BucketItem> m_items;
    std::string m_wndtype = "buck";
    std::vector<Group*> m_groups; // the skin's items (children), wndtype other than "buck"

public:
    // getNumChildren / enumChildren: the skin's items (ComponentBucket2::enumChildren: an item's window; the
    // components of a "buck" bucket aren't skin objects: null)
    int child_count() const { return m_groups.empty() ? count() : int(m_groups.size()); }
    Group* child_group(int i) const { return i >= 0 && i < int(m_groups.size()) ? m_groups[i] : nullptr; }
    int m_lmargin = 2, m_rmargin = 2, m_spacing = 2;
    bool m_vertical = false;
    int m_scroll = 0;
    int m_dir = 0;
    double m_last = 0;
    double m_page_t0 = -1;
    int m_page_from = 0, m_page_to = 0;
    int m_hover = -1, m_pressed = -1;
    // Our icons through the color theme, for m_themed_set.
    mutable std::map<std::pair<std::string, int>, BitmapRef> m_themed;
    mutable std::string m_themed_set;
};

// Wasabi's ListWnd drawn in the skin: a 12 px row of column headers, the rows, the skin's vertical scrollbar.
// A click selects a row, a double-click activates it.
class ListWnd : public GuiObject {
public:
    ListWnd(Engine* e, Group* parent);
    // ListWnd's own XML params (antialias), under ScriptList's and ColorThemesList's
    bool apply_param(const std::string& n, const std::string& v) override;
    void paint(Surface& s, int alpha) override;
    bool own_window() const override { return true; } // a ListWnd: LabelWnd is never virtual
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    void on_mouse_leave() override;
    void on_mouse_move(POINT p) override;
    bool wants_capture() const override { return true; }
    void on_dblclick(POINT p) override;
    bool on_wheel(POINT p, int delta) override;

protected:
    struct Column {
        std::wstring name;
        int width = 0;        // a fixed column's width
        bool dynamic = false; // shares the width the fixed ones leave (ListColumn's isdynamic)
        bool right = false;   // right-aligned (COL_RIGHTALIGN)
        // ColorThemesList's nohscroll onResize: the client width less 4 (fill_client: with the vertical
        // scrollbar taken off, else the list's whole width)
        bool fill = false;
        bool fill_client = false;
    };
    virtual std::vector<Column> columns() const = 0;
    virtual int row_count() const = 0;
    virtual std::wstring cell(int row, int column) const = 0;
    virtual int current() const { return -1; } // the row shown selected while none is
    virtual bool bold(int) const { return false; }
    virtual void activate(int) {}
    virtual bool show_headers() const { return true; } // ListWnd's showColumnsHeaders
    virtual bool want_hscroll() const { return true; } // ScrlBkgWnd::wantHScroll
    // the list's buffer filled before its background bitmap is drawn: a ColorThemes:List's shows black through its
    // bitmap's clear pixels (Graviton's), a skin's <List> the windows under it (Quinto's CUE list's bolt)
    virtual bool fills_under_bitmap() const { return false; }
    virtual bool row_selected(int row, int sel) const { return row == sel; } // sel: m_sel, else current()
    // a left click on a row (-1: the list below or beside its rows): button down and up
    virtual void row_down(int row);
    virtual void row_up(int) {}
    virtual int row_h() const; // the text height + 2 (14 for the default size)
    int header_h() const;      // getHeaderHeight: none hidden or without columns
    // ListWnd::ensureItemVisible: scrolls pos into view unless it is fully visible already
    void ensure_visible(int pos);
    int m_sel = -1; // -1: none (current() shows)
    int m_scroll = 0;   // pixels (ScrlBkgWnd's scroll y)
    int m_scroll_x = 0; // and x
    int m_text_size = 14; // the items' font size (setFontSize)
    Ref<Text> m_style;
    std::string m_bg_id; // background=: a bitmap of the skin's instead of wasabi.list.background (Quinto_5.4's cue list)
    bool m_bg_tile = true; // tile= (ScrlBkgWnd's wantTileBg): else stretched over the client area
    int client_h() const;
    int max_scroll(int count) const;
    int max_scroll_x() const;

private:
    // Wasabi's list scrollbars from the skin's wasabi.scrollbar.vertical.* / horizontal.* bitmaps; shown when
    // the contents overflow and the skin has them. Lengths and positions run along the bar.
    struct Scrollbar {
        bool vertical = true;
        BitmapRef a[3], b[3], thumb[3]; // up (left), down (right), thumb: normal, hover, pressed
        BitmapRef bg_a, bg_mid, bg_b;   // the track: its start, middle (stretched), end
        RECT rect{};
        int a_len = 0, b_len = 0, thumb_pos = 0, thumb_len = 0, travel = 0;
        int shift_a = 0; // where the thumb's travel starts (calcOverlapping)
        explicit operator bool() const { return rect.right > rect.left && rect.bottom > rect.top; }
    };
    struct Bars {
        Scrollbar v, h;
        int width = 0; // thickness (getScrollbarWidth)
    };
    enum SbPart { sb_none, sb_up, sb_down, sb_thumb, sb_page_up, sb_page_down };
    int items_top() const;
    RECT client(const Bars& b) const; // below the column headers, less the scrollbars
    int contents_w(int client_w) const;
    Bars bars(int count) const;
    Scrollbar make_bar(bool vertical, const RECT& rect, int scroll, int max) const;
    void paint_bar(Surface& s, const Scrollbar& sb, int alpha) const;
    void paint_base_texture(Surface& s, const RECT& r, int alpha) const;
    int sb_part(const Scrollbar& sb, POINT p) const;
    int item_at(POINT p) const;
    // the columns' widths in this width (ListWnd::recalcHeaders)
    std::vector<int> widths(const std::vector<Column>& cols, int client_w) const;
    int m_sb_pressed = sb_none;
    bool m_sb_horizontal = false; // m_sb_pressed is on the horizontal bar
    // ScrollBar's curmouseposition: the button or thumb under the mouse (hover art; pressed while clicked there),
    // kept while the thumb is dragged
    int m_sb_hover = sb_none;
    bool m_sb_hover_horizontal = false;
    void set_sb_hover(int part, bool horizontal);
    bool m_row_down = false;      // the left button went down on the rows (not a scrollbar)
    int m_drag_dy = 0;            // thumb drag: mouse offset in the thumb, along the bar
};

// ColorThemes:List: the skin's color themes (gamma sets), sorted; the current one bold. Double-click or
// the colorthemes_switch action applies the selected one; colorthemes_next/previous step through them.
// Wasabi's GroupXFade (xuigroupxfade.cpp): shows the group named by group= / groupid= over its whole area; a new one
// fades in (alpha to 255 at speed=, 0.25 by default) while the shown one fades out, kept at alpha 0 until the next
// switch destroys it. Winamp_Modern's Options pages (skin.config.target).
class GroupXFade : public Group {
public:
    GroupXFade(Engine* e, Group* parent) : Group(e, cls::GuiObject, parent) {}
    void on_init() override;

protected:
    bool apply_param(const std::string& n, const std::string& v) override;
    bool reports_params() const override { return true; }

private:
    void set_new_group(const std::string& id);
    double m_speed = 0.25;
    std::string m_pending;       // group= given before on_init
    bool m_inited = false;
    Ref<Group> m_child[2];
    std::string m_child_id[2];
    int m_cur = 0;
};

class ThemesList : public ListWnd {
public:
    ThemesList(Engine* e, Group* parent) : ListWnd(e, parent) {}
    bool apply_param(const std::string& name, const std::string& value) override;
    bool on_action(const std::string& action, const std::string& param) override;
    void on_shown(bool v) override;
    void paint(Surface& s, int alpha) override;

protected:
    std::vector<Column> columns() const override { return {{L"Theme", 250, false, false, m_nohscroll, m_fill_client}}; }
    bool show_headers() const override { return m_headers; }
    bool want_hscroll() const override { return !m_nohscroll; }
    bool fills_under_bitmap() const override { return true; }
    int row_count() const override { return int(items().size()); }
    std::wstring cell(int row, int column) const override;
    int current() const override;
    bool bold(int row) const override;
    void activate(int row) override;

private:
    std::vector<std::string> items() const;
    void advance(int n);
    // ColorThemesList's ensure_on_paint: the row scrolled into view at the next paint (-1 none)
    int m_ensure = -1;
    bool m_headers = true;    // ListWnd's nocolheader
    bool m_nohscroll = false; // nohscroll: the column as wide as the client (less 4), no horizontal scrollbar
    // the column sized with the themes loaded (their vertical scrollbar off the client): shown as its window opened
    // (dark_peace_v3's Config, FRIENDS_1_1_1's Skin Colors). Shown in a window already open (Moon_Groove's
    // ColorPage), it keeps the width from before they loaded (the whole list's): the window's resize after it
    // opens comes after the load (onSetVisible's loadThemes), none follows a group shown in it
    bool m_fill_client = false;
};

// ColorThemes:Mgr (NakedColorThemesList over NakedObject): invisible and 0x0 (it hides and shrinks itself when shown);
// a button's colorthemes_next/previous sent to it (action_target) step the color theme through the skin's themes
// sorted by name (_wcsicmp), wrapping; nothing when the current theme isn't one of them.
// gen_ff's PlDir as an object (<PlaylistDirectory>): the UI shows the element chosen for "Playlists" in the Default
// windows options over it (foobar2000's Playlist Manager by default); nothing of its own is drawn.
class PlaylistDirectory : public GuiObject {
public:
    PlaylistDirectory(Engine* e, Group* parent) : GuiObject(e, cls::PlDir, parent) {}
    // its ListWnd params (antialias, background, nocolheader...) style a list the element replaces
    bool reports_params() const override { return false; }
};

class ColorThemesMgr : public GuiObject {
public:
    ColorThemesMgr(Engine* e, Group* parent) : GuiObject(e, cls::GuiObject, parent) {}
    void on_init() override;
    bool on_action(const std::string& action, const std::string& param) override;
    bool hit(POINT) const override { return false; }
    bool reports_params() const override { return false; } // NakedObject reads none of its own: Winamp ignores the rest
};

// PlDir as gen_ff puts it in a playlist sidecar (Wasabi:TabSheet windowtype="plsc"): the player's playlists with
// their item counts and lengths; a double-click switches to one. The active one shows selected until a row is clicked.
class PlaylistsList : public ListWnd {
public:
    PlaylistsList(Engine* e, Group* parent);
    bool tick(); // true when the playlists changed

protected:
    std::vector<Column> columns() const override {
        return {{L"Playlist Title", 0, true}, {L"Items", 40, false, true}, {L"Time", 55, false, true}};
    }
    int row_count() const override { return int(m_rows.size()); }
    std::wstring cell(int row, int column) const override;
    int current() const override;
    void activate(int row) override;

private:
    struct Row {
        std::wstring name;
        int items = 0, seconds = 0;
    };
    std::vector<Row> m_rows;
    int m_revision = -1;
    int m_active = -1;
};

// Wasabi's ScriptList (<list>, GuiList in scripts): rows from its items parameter or scripts, in columns
// (one unnamed, dynamic column unless numcolumns sets them), optionally sorted; selection by position as
// SelItemList keeps it (a sort or an insert doesn't move it), one row only unless multiselect.
class GuiList : public ListWnd {
public:
    GuiList(Engine* e, Group* parent) : ListWnd(e, parent) {}
    struct Item {
        std::wstring label;
        std::map<int, std::wstring> sub; // by column (1+)
        unsigned uid = 0;
    };
    struct Col {
        Column c;
        bool numeric = false;
    };
    void on_init() override;
    int num_items() const { return int(items.size()); }
    int add_item(const std::wstring& label, int pos = -1); // -1: last; its position after the sort
    void set_sub_item(int pos, int col, const std::wstring& t);
    std::wstring sub_text(int pos, int col) const;
    void set_label(int pos, const std::wstring& t);
    bool delete_by_pos(int pos);
    void delete_all();
    void move_item(int from, int to);
    void resort();
    int add_column(const std::wstring& name, int width, bool numeric);
    bool selected(int pos) const { return pos >= 0 && pos < int(m_selected.size()) && m_selected[pos]; }
    void set_selected(int pos, bool v, bool cb = true);
    void select_all(bool cb = true);
    void deselect_all(bool cb = true);
    void invert_selection();
    void toggle_selection(int pos, bool set_focus = true, bool cb = true);
    void selection_start(int pos, bool cb = true);
    void selection_end(int pos);
    int next_selected(int after) const;
    int focused() const;
    void set_focused(int pos, bool ensure);
    void scroll_to_item(int pos);
    void ensure_item_visible(int pos) { ensure_visible(pos), invalidate(); }
    void set_text_size(int size) { if (size >= 0) m_text_size = size; invalidate(); }
    int text_size() const { return m_text_size; }
    int first_visible() const;
    int last_visible() const;
    void scroll_rows(int rows);
    void scroll_x(int x);
    int scroll_x() const { return m_scroll_x; }
    int header_height() const { return header_h(); }

    std::vector<Item> items;
    std::vector<Col> cols;
    bool prevent_multi = true, auto_deselect = true, auto_sort = false;
    int sort_col = 0, sort_dir = 0;
    int last_added = -1; // uid

protected:
    bool apply_param(const std::string& n, const std::string& v) override;
    std::vector<Column> columns() const override;
    int row_count() const override { return int(items.size()); }
    std::wstring cell(int row, int column) const override { return sub_text(row, column); }
    bool show_headers() const override { return m_headers; }
    bool row_selected(int row, int) const override { return selected(row); }
    void row_down(int row) override;
    void row_up(int row) override;
    void activate(int row) override;

private:
    void fill_from_params();
    void set_num_columns();
    void sort_items();
    void item_selection(int pos, bool v);
    std::wstring m_items, m_widths, m_labels;
    int m_xml_columns = -1, m_last_columns = INT_MIN;
    bool m_headers = true;
    bool m_multiselect = false;
    std::vector<char> m_selected; // by position (SelItemList)
    bool m_up_selects = false; // ListWnd's processbup: the click went to an already selected row
    int m_sel_start = -1;
    int m_focus = 0; // uid, 0 none
    unsigned m_next_uid = 1;
};

// Native stand-ins for Winamp's wasabi:* objects when a skin doesn't define them.
class WasabiObject : public GuiObject {
public:
    WasabiObject(Engine* e, ClassId c, Group* parent, std::string kind) : GuiObject(e, c, parent), kind(std::move(kind)) {}
    std::string kind; // tag without "wasabi:"
    std::wstring text;
    bool checked = false;
    std::string action, param;
    // A radio button (CheckBox with radioid=: the Wasabi:RadioGroup of that id switches the others of it off);
    // radioval=: its value in the config item (checked while the item holds it), else the item is 0 / 1.
    std::string radioid, radioval;
    bool use_radioval = false;
    bool checked_by(int cfg_value) const { return use_radioval ? std::to_string(cfg_value) == trim(radioval) : cfg_value != 0; }
    void paint(Surface& s, int alpha) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    bool wants_capture() const override { return true; }
    int auto_height() const override;
    int auto_width() const override;
    bool skinned_checkbox() const;
    RECT checkbox_text_style(Text& style) const;
    void paint_checkbox_text(Surface& s, int a) const;
    void on_init() override;
    bool down_inside = false; // pressed and the mouse still over it: drawn down

protected:
    bool apply_param(const std::string& name, const std::string& value) override;
};

// Native stand-ins for Wasabi:TitleBox (titled frame around a content group) and Wasabi:TabSheet
// (one page group per tab, from children="a;b;c", then the windows of its windowtype=: "plsc", the playlist
// sidecar, is gen_ff's playlists list). type="2" (ButtBar::STACK): instead of tabs, a bar of the skin's
// wasabi.buttonbar.stack group naming the page shown; a click on it offers the pages in a menu.
// Wasabi:DropDownList (widgets/dropdownlist.cpp, an EmbeddedXuiObject): its content is the group
// wasabi.dropdownlist.main.group (the skin's, else ours) holding the Wasabi:Text dropdownlist.text and the
// Wasabi:Button dropdownlist.button; params it doesn't take go to that text (embeddedxui: a notifier's default=).
// Items stay sorted by text (WCSICMP), their ids from a running counter; the selection shows in the text and goes
// to the cfgattrib as a string. A click on the text or the button lists the items in a menu (Winamp: a skinned
// list popup, wasabi.dropdownlist.list.group, which also selects while hovering).
class DropDownListObject : public Group {
public:
    DropDownListObject(Engine* e, Group* parent) : Group(e, cls::DropDownList, parent) {}
    struct Item {
        std::wstring text;
        int id = 0;
    };
    std::vector<Item> items;
    int selected = -1;
    std::wstring noitemtext;
    int list_height = 128, max_items = 0; // kept for the scripts; our menu sizes itself
    void build();
    int add_item(const std::wstring& t);
    void del_item(int id);
    void set_items(const std::wstring& v);
    void delete_all();
    int find_item(const std::wstring& t) const;
    std::wstring item_text(int id) const;
    std::wstring selected_text() const;
    void select_item(int id, bool hover = false);
    void set_no_item_text(const std::wstring& t);
    void reload_config(); // onReloadConfig: the cfgattrib's value selected, if it is an item
    void open_list();
    GuiObject* hit_child(POINT p) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    GuiObject* embedded_object() override { return find_object("dropdownlist.text"); }

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    void update_text();
    std::vector<std::pair<std::string, std::string>> m_forward; // params for the embedded text, until it exists
    bool m_built = false, m_no_cfg_event = false;
};

// <CustomObject groupid="..."/> (XuiCustomObject, a GuiObjectWnd): hosts that group as its content, over its whole
// area (setContent); groupid set again replaces it. findObject finds what's in it (Quadelic's main.infos).
class CustomObject : public Group {
public:
    CustomObject(Engine* e, Group* parent) : Group(e, cls::GuiObject, parent) {}
    std::string group_id;
    void set_content(const std::string& gid);
    void on_init() override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    bool m_inited = false;
};

class WasabiContainer : public Group {
public:
    WasabiContainer(Engine* e, ClassId c, Group* parent, std::string kind) : Group(e, c, parent), kind(std::move(kind)) {}
    std::string kind;
    std::wstring title;
    std::wstring suffix; // TitleBox's suffix=: after the title (Mercury's "Glass Opacity" + ": 50%", set by script)
    std::vector<std::wstring> tab_names;
    std::vector<Group*> pages; // one per tab name, among the children
    int current_tab = 0;
    std::string windowtype;
    int type = -2; // TABSHEET_GROUPS
    Group* stack_bar = nullptr; // type 2: the wasabi.buttonbar.stack group, among the children
    int stack_h = 0;
    static constexpr int tab_h = 25, title_h = 14; // Winamp: 25 px tab buttons, then a 2 px line
    void build(); // creates the content / page groups from the params
    void select_tab(int i);
    void update_stack_label();
    void paint(Surface& s, int alpha) override;
    GuiObject* hit_child(POINT p) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    // A TitleBox without w / h: wasabi.titlebox.main.group's autowidthsource / autoheightsource, its
    // titlebox.content (x=8 y=16 w=-16 h=-23, relative): the content's suggested size + 16 wide, + 23 high
    // (Bubble_Tea's options boxes: 15 + 23, 55 + 23)
    int auto_width() const override;
    int auto_height() const override;
    int content_w = INT_MIN, content_h = INT_MIN; // the content group's suggested size, taken as it's made
    // A TitleBox in a skin defining wasabi.titlebox.left.group or .right.group: Winamp's title groups made for real
    // (TitleBox::onInit: left, center, right, before the content), laid out side by side; else drawn natively.
    Group* title_groups[3] = {nullptr, nullptr, nullptr};
    int title_fixed[3][2] = {}; // their groupdefs' fixed w / h (INT_MIN: their suggested size)

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    void update_title(); // TitleBox::setSubContent / onResize: the label on titlebox.text, the groups placed
};

// Wasabi:Frame (ScriptFrame over FrameWnd): two groups (left= / top=, right= / bottom=) side by side or one above
// the other, split at a position kept from one side (from=) with a divider between them that can be dragged
// (resizable=, default 1). The position is in pixels (width= / height=, Frame.setPosition), within minwidth= /
// maxwidth= (negative or "null": from the far side) while dragging; it is kept in the config under the frame's id.
class Frame : public Group {
public:
    Frame(Engine* e, Group* parent) : Group(e, cls::Frame, parent) {}
    bool vertical = true;  // orientation="v": side by side, the divider upright
    bool from_right = false; // from="r" / "b": the position counts from the right / bottom
    bool resizable = true;
    int pos = 128;         // FrameWnd's pullbarpos
    int min_px = 0, max_px = 0;
    bool no_max = false;   // maxwidth="null"
    std::string left_id, right_id;
    std::string v_bitmap = "wasabi.framewnd.verticaldivider", v_grabber = "wasabi.framewnd.verticalgrabber";
    Group* side[2] = {nullptr, nullptr};
    bool shaded[2] = {false, false}; // dragged below the minimum from the right: that side hidden (windowshade)
    RECT sizer{};
    bool dragging = false;
    int snap_off = 0;
    void build(); // makes the two groups (ScriptFrame::onInit)
    void set_position(int p, bool save); // FrameWnd::setDividerPosNoCfg
    void update_rect(const RECT& parent) override;
    void paint(Surface& s, int alpha) override;
    GuiObject* hit_child(POINT p) override;
    bool on_mouse_down(POINT p, MouseButton b) override;
    void on_mouse_move(POINT p) override;
    void on_mouse_up(POINT p, MouseButton b) override;
    bool wants_capture() const override { return true; }
    int size_cursor(POINT p) const override;

protected:
    bool apply_param(const std::string& name, const std::string& value) override;

private:
    std::wstring config_key() const;
};

} // namespace wsz::modern
