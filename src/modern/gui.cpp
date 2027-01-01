#include "modern/gui.h"
#include "modern/engine.h"

#include <cwctype>
#include <cstring>
#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>

namespace wsz::modern {

namespace {


// with the bitmap definitions its layout was built with (GuiObject::bmp_limit)
BitmapRef load_bmp(const GuiObject* o, const std::string& id) { return o->engine()->skin().bitmap(id, {}, o->bmp_limit); }

int clamp255(int v) { return std::clamp(v, 0, 255); }

} // namespace

// --- GuiObject ---------------------------------------------------------------------------------

GuiObject::GuiObject(Engine* e, ClassId c, Group* parent)
    : ScriptObject(e, c), bmp_limit(e ? e->build_limit() : SIZE_MAX), m_parent(parent) {
    if (e) ++e->object_changes;
}

bool GuiObject::breaks_desktop_alpha() const {
    return own_window() || is_a(cls::Edit) || is_a(cls::GuiList);
}

GuiObject::~GuiObject() = default;

void GuiObject::kill() {
    if (!alive()) return;
    if (m_engine) {
        ++m_engine->object_changes;
        if (m_engine->captured == this) m_engine->captured = nullptr;
        if (m_engine->hovered == this) m_engine->hovered = nullptr;
    }
    ScriptObject::kill();
}

int GuiObject::painting_alpha() const {
    if (!m_engine) return alpha;
    int a = alpha;
    if (inactive_alpha != alpha)
        if (const Layout* l = layout(); l && !m_engine->host().layout_active(*l)) a = inactive_alpha;
    return is_enabled() ? a : int(a * 0.6);
}

bool GuiObject::is_enabled() const {
    if (!m_engine || !m_engine->any_disabled) return true;
    const GuiObject* o = this;
    for (int guard = 0; o && guard < 64; ++guard, o = o->m_parent)
        if (!o->enabled) return false;
    return true;
}

void GuiObject::set_enabled(bool on) {
    if (enabled == on) return;
    enabled = on;
    if (m_engine && !on) m_engine->any_disabled = true;
    invalidate();
    if (m_parent && !m_parent->is_enabled()) return;
    fire("onenable", {Value::of_bool(on)});
}

// Parameters skins give objects that Winamp's don't have (checked in Wasabi's XUI parameter tables): nothing reads them.
// A group or layout passes them to its scripts (Group::onUnknownXuiParam, System.onSetXuiParam), as we do; they're
// only reported as ignored. Null: not one of these.
const char* GuiObject::winamp_ignores(const std::string& tag, const std::string& n) {
    if (tag == "text" && (n == "activeimage" || n == "orientation" || n == "border" || n == "gammagroup" || n == "region"))
        return "not a Text parameter in Winamp";
    if (tag == "button" && n == "gammagroup") return "not a Button parameter in Winamp";
    if (tag == "eqvis" && n == "gammagroup") return "not an EqVis parameter in Winamp (its own is gamma=)";
    if (tag == "animatedlayer" && n == "gammagroup") return "not an AnimatedLayer parameter in Winamp";
    if (tag == "grid" && n == "gammagroup") return "not a Grid parameter in Winamp";
    if (tag == "layer" && n == "alphabackground") return "a Layout parameter in Winamp";
    if ((tag == "layer" || tag == "button") && n == "desktopalpha") return "a Layout parameter in Winamp";
    if (tag == "layer" && n == "gammagroup") return "not a Layer parameter in Winamp";
    if (tag == "layer" && n == "action") return "not a Layer parameter in Winamp (only dblclickaction)";
    if (tag == "group" && (n == "desktopalpha" || n == "alphabackground"))
        return "a Layout parameter in Winamp: only the group's scripts see it";
    if (tag == "group" && (n == "image" || n == "content" || n == "align" || n == "gammagroup" || n == "tile")) return "not a Group parameter in Winamp: only its scripts see it";
    if (tag == "layout" && n == "default_visible") return "a Container parameter in Winamp: only the layout's scripts see it";
    if (tag == "layout" && n == "gammagroup") return "not a Layout parameter in Winamp: only its scripts see it";
    if (tag == "layout" && n == "title") return "not a Layout parameter in Winamp: only its scripts see it";
    return nullptr;
}

Layout* GuiObject::layout() const {
    const GuiObject* o = this;
    for (int guard = 0; o && guard < 64; ++guard) {
        if (o->class_id() == cls::Layout) return static_cast<Layout*>(const_cast<GuiObject*>(o));
        o = o->m_parent;
    }
    return nullptr;
}

void GuiObject::record_param(const std::string& name_in, const std::string& value) {
    const std::string name = to_lower(name_in);
    for (auto& [k, v] : m_params) {
        if (k == name) {
            v = value;
            return;
        }
    }
    m_params.emplace_back(name, value);
}

bool GuiObject::set_param(const std::string& name_in, const std::string& value) {
    const std::string name = to_lower(name_in);
    record_param(name, value);
    const bool known = apply_param(name, value);
    if (!known && m_engine && reports_params()) {
        // named as the report names it: its tag, else its class
        if (const char* why = winamp_ignores(to_lower(tag.empty() ? std::string(class_name()) : tag), name)) m_engine->note_param_gap("ignored", *this, name, {}, why);
        else m_engine->note_param_gap("unknown", *this, name);
    }
    if (!known && m_engine)
        if (auto* g = dynamic_cast<Group*>(this)) {
            // Group::onUnknownXuiParam passes the name as given (the XML's, or a script's setXmlParam)
            std::string raw = name_in;
            if (raw == name)
                for (const auto& [k, v] : g->raw_param_names)
                    if (k == name) raw = v;
            m_engine->group_unknown_param(*g, raw, value);
        }
    return known;
}

bool GuiObject::ignored(const std::string& name, const char* reason) {
    if (m_engine) m_engine->note_param_gap("ignored", *this, name, {}, reason);
    return true;
}

void GuiObject::unsupported_value(const std::string& name, const std::string& value) {
    if (m_engine) m_engine->note_param_gap("value", *this, name, to_lower(value));
}

std::string GuiObject::get_param(const std::string& name) const {
    const std::string n = to_lower(name);
    for (const auto& [k, v] : m_params)
        if (k == n) return v;
    return {};
}

bool GuiObject::apply_param(const std::string& n, const std::string& v) {
    // its GUI position set (guiobject_setGuiPosition): the window goes back to it
    if (n.size() <= 6 && (n == "x" || n == "y" || n == "w" || n == "h" || n.rfind("relat", 0) == 0)) m_window_moved = false;
    if (n == "id") id = v;
    else if (n == "x") x = parse_int(v);
    else if (n == "y") y = parse_int(v);
    else if (n == "w") { w = parse_int(v); w_set = true; }
    else if (n == "h") { h = parse_int(v); h_set = true; }
    // relat*: a value starting with "%" is 2 (percent), as Wasabi's GuiObject (Nitrous_Audio_CTI's vis halves)
    else if (n == "relatx") rx = !v.empty() && v[0] == '%' ? 2 : parse_int(v);
    else if (n == "relaty") ry = !v.empty() && v[0] == '%' ? 2 : parse_int(v);
    else if (n == "relatw") rw = !v.empty() && v[0] == '%' ? 2 : parse_int(v);
    else if (n == "relath") rh = !v.empty() && v[0] == '%' ? 2 : parse_int(v);
    else if (n == "visible") visible = parse_bool(v, true);
    // Wasabi: alpha= sets both alphas, activeAlpha= / inactiveAlpha= one each (BaseWnd::setAlpha: 254 is 255, 1 is
    // 0; a value with a comma, probably a color, is 255).
    else if (n == "alpha") alpha = inactive_alpha = v.find(',') != std::string::npos ? 255 : clamp255(parse_int(v, 255));
    else if (n == "activealpha" || n == "inactivealpha") {
        int a = v.find(',') != std::string::npos ? 255 : clamp255(parse_int(v, 255));
        if (a == 254) a = 255;
        if (a == 1) a = 0;
        (n == "activealpha" ? alpha : inactive_alpha) = a;
    }
    else if (n == "ghost") ghost = parse_bool(v);
    // Wasabi's GUIOBJECT_NOTIFY: every notify, notify0..notify9 adds to the list (GuiObjectI::guiobject_onStartup).
    else if (n == "notify" || (n.size() == 7 && n.rfind("notify", 0) == 0 && n[6] >= '0' && n[6] <= '9')) notify_list.push_back(v);
    // Wasabi's drop type for drags between its own windows ("pldr": Winamp3's playlist); Winamp 5 registers
    // no handler for any, so it does nothing there (file drops reach every window through gen_ff's default).
    else if (n == "droptarget") return ignored(n, "no effect in Winamp 5");
    // BaseWnd::setNoContextMenus: read only for WM_CONTEXTMENU (onContextMenu, which Wasabi's layouts and layers
    // don't handle); their right-click menu is GuiObject's onRightButtonUp (wantAutoContextMenu), which it doesn't stop
    else if (n == "nocontextmenu") return ignored(n, "no effect in Winamp 5: the right-click menu stays (wantAutoContextMenu)");
    // Keyboard focus and Tab order (GUIOBJECT_WANTFOCUS): declined with the skins' other keyboard handling
    // (declined_script), foobar2000's shortcuts do it. autofocus is WindowHolder's only; others ignore it.
    else if (n == "wantfocus" || n == "autofocus") return true;
    // Shown and set by toggle buttons, checkboxes and sliders (Engine::cfg_get/cfg_set); items we
    // don't have leave them as they are. Reported by Engine::note_cfg_gaps (scripts may declare them).
    else if (n == "cfgattrib") cfgattrib = to_lower(trim(v));
    else if (n == "move") {
        move = parse_bool(v);
        no_move = !move;
    }
    else if (n == "noleftclick") no_left_click = parse_int(v) != 0; // WTOI
    else if (n == "tooltip") tooltip = widen(v);
    else if (n == "cursor") cursor = v;
    else if (n == "rectrgn") rectrgn = parse_bool(v);
    else if (n == "sysregion" || n == "regionop") {
        // SkinParser::parseRegionOp: or, and, sub, sub2, else a number
        const std::string k = to_lower(trim(v));
        const int r = k == "or" ? 1 : k == "and" ? 2 : k == "sub" ? -1 : k == "sub2" ? -2 : parse_int(v, 1);
        // Layer::setRegionOp: a layer given a region op is clicked by its image's shape, no longer its rect
        if (!regionop && r && dynamic_cast<Layer*>(this)) rectrgn = false;
        sysregion_off = r == 0;
        region_subtract = r < 0;
        regionop = r;
        regionop_given = true;
        if (r > 2) unsupported_value(n, v);
    }
    else if (n == "dblclickaction") {
        // As Wasabi's Layer/Text: "SWITCH;<layout>", else an action name (param from dblclickparam)
        dblclick_action = v;
        const std::string a = to_lower(trim(v));
        if (winamp_knows_action(a) && !is_supported_button_action(a) && !declined_action(a)) unsupported_value(n, v);
    }
    else if (n == "dblclickparam") dblclick_param = v;
    else if (n == "fitparent") {
        if (parse_bool(v)) {
            x = y = 0;
            w = h = 0;
            rw = rh = 1;
            w_set = h_set = true;
        }
    } else return false;
    if (n == "x" || n == "y" || n == "w" || n == "h" || n.compare(0, 5, "relat") == 0) {
        if (m_parent && m_parent->alive()) {
            update_rect(m_parent->rect());
            invalidate();
        }
    } else if (n == "visible" || n == "alpha" || n == "activealpha" || n == "inactivealpha") {
        invalidate();
    }
    return true;
}

bool GuiObject::is_mover() const {
    if (move) return true;
    if (no_move || !resize_mode.empty() || !scale_mode.empty()) return false; // a grip: Wasabi's setMover(0)
    if (is_a(cls::Layer) || is_a(cls::Title)) return true;
    if (dynamic_cast<const TitleBar*>(this)) return true;
    for (const Group* g = m_parent; g; g = g->parent())
        if (dynamic_cast<const TitleBar*>(g)) return true;
    return false;
}

void GuiObject::update_rect(const RECT& p) {
    const int pw = p.right - p.left, ph = p.bottom - p.top;
    if (m_window_moved) {
        if (pw == m_moved_parent.cx && ph == m_moved_parent.cy) { // moved by resize(): with its parent, not re-placed
            m_rect = {p.left + m_moved.left, p.top + m_moved.top, p.left + m_moved.right, p.top + m_moved.bottom};
            return;
        }
        m_window_moved = false; // the parent resized: Wasabi re-places its children by their GUI position
    }
    const int ow = w_set ? w : auto_width();
    const int oh = h_set ? h : auto_height();
    const int orw = w_set ? rw : 0, orh = h_set ? rh : 0;
    auto calc = [](int mode, int v, int size) {
        if (mode == 1) return size + v;
        if (mode == 2) return int(size * (v / 100.0f));
        return v;
    };
    const int nx = p.left + calc(rx, x, pw);
    const int ny = p.top + calc(ry, y, ph);
    const int nw = std::max(0, calc(orw, ow, pw));
    const int nh = std::max(0, calc(orh, oh, ph));
    const RECT old = m_rect;
    m_rect = {nx, ny, nx + nw, ny + nh};
    if ((old.right - old.left != nw || old.bottom - old.top != nh) && alive() && m_engine && (old.right || old.bottom))
        fire("onresize", {Value::of_int(nx - p.left), Value::of_int(ny - p.top), Value::of_int(nw), Value::of_int(nh)});
}

void GuiObject::resize(int nx, int ny, int nw, int nh) {
    if (!m_parent) return;
    const RECT p = m_parent->rect();
    const RECT old = m_rect;
    invalidate();
    m_window_moved = true;
    m_moved = {nx, ny, nx + std::max(0, nw), ny + std::max(0, nh)};
    m_moved_parent = {p.right - p.left, p.bottom - p.top};
    update_rect(p); // a group's children follow
    if ((old.right - old.left != m_rect.right - m_rect.left || old.bottom - old.top != m_rect.bottom - m_rect.top) && alive() && m_engine)
        fire("onresize", {Value::of_int(nx), Value::of_int(ny), Value::of_int(std::max(0, nw)), Value::of_int(std::max(0, nh))});
    invalidate();
}

void GuiObject::reload_images() {
    static const char* const names[] = {"background", "alphabackground", "image", "inactiveimage", "hoverimage", "downimage", "activeimage",
                                        "thumb", "downthumb", "hoverthumb", "barleft", "barmiddle", "barright",
                                        "playbitmap", "pausebitmap", "stopbitmap", "topleft", "top", "topright",
                                        "left", "middle", "right", "bottomleft", "bottom", "bottomright"};
    for (const auto& [k, v] : std::vector<std::pair<std::string, std::string>>(m_params))
        for (const char* n : names)
            if (k == n) {
                apply_param(k, v);
                break;
            }
    if (auto* g = dynamic_cast<Group*>(this))
        for (const auto& c : std::vector<Ref<GuiObject>>(g->children)) c->reload_images();
    invalidate();
}

void GuiObject::invalidate() {
    if (m_engine) m_engine->invalidate(this);
}

void GuiObject::invalidate_area() {
    if (m_engine) m_engine->invalidate_area(this);
}

bool GuiObject::is_visible() const {
    const GuiObject* o = this;
    for (int guard = 0; o && guard < 64; ++guard) {
        if (!o->visible) return false;
        o = o->m_parent;
    }
    return true;
}

// BaseWnd::onSetVisible: a window's children with their own visible flag set get it first (each its own children
// before itself), then GuiObjectWnd::onSetVisible fires the window's own script event.
void GuiObject::notify_children_visible(bool v) {
    auto* g = dynamic_cast<Group*>(this);
    if (!g) return;
    const std::vector<Ref<GuiObject>> kids = g->children;
    for (const auto& c : kids) {
        if (!c->alive() || !c->visible) continue;
        c->on_shown(v);
        c->notify_children_visible(v);
        if (c->alive()) c->fire("onsetvisible", {Value::of_bool(v)});
    }
}

void GuiObject::set_visible(bool v) {
    if (visible == v) return;
    visible = v;
    invalidate();
    if (m_parent || class_id() != cls::Layout) {
        on_shown(v);
        notify_children_visible(v);
        if (alive()) fire("onsetvisible", {Value::of_bool(v)});
    }
}

int GuiObject::effective_alpha() const { return alpha; }

bool GuiObject::hit(POINT p) const {
    if (ghost || !visible) return false;
    // region_mask (setRegion) clips drawing only, as in Wasabi: clicks still reach the whole object.
    return p.x >= m_rect.left && p.y >= m_rect.top && p.x < m_rect.right && p.y < m_rect.bottom;
}

Value GuiObject::fire(std::string_view lname, std::initializer_list<Value> args) {
    if (!m_engine || !alive()) return Value::of_int(0);
    return m_engine->fire(this, lname, args.begin(), int(args.size()));
}

bool GuiObject::on_mouse_down(POINT p, MouseButton b) {
    if (b == MouseButton::left) fire("onleftbuttondown", {Value::of_int(p.x), Value::of_int(p.y)});
    else fire("onrightbuttondown", {Value::of_int(p.x), Value::of_int(p.y)});
    return false;
}

void GuiObject::on_mouse_up(POINT p, MouseButton b) {
    if (release_off && hovered) {
        release_off = false;
        on_mouse_leave();
        if (!alive()) return;
    }
    if (b == MouseButton::left) fire("onleftbuttonup", {Value::of_int(p.x), Value::of_int(p.y)});
    else fire("onrightbuttonup", {Value::of_int(p.x), Value::of_int(p.y)});
}

void GuiObject::on_mouse_move(POINT p) { fire("onmousemove", {Value::of_int(p.x), Value::of_int(p.y)}); }
void GuiObject::on_mouse_enter() {
    hovered = true;
    fire("onenterarea");
}
void GuiObject::on_mouse_leave() {
    hovered = false;
    fire("onleavearea");
}
void GuiObject::on_dblclick(POINT p) {
    fire("onleftbuttondblclk", {Value::of_int(p.x), Value::of_int(p.y)});
    if (!dblclick_action.empty() && m_engine) {
        // "switch;shade" carries its parameter after ';'
        const size_t semi = dblclick_action.find(';');
        if (semi != std::string::npos)
            m_engine->host().action(dblclick_action.substr(0, semi), dblclick_action.substr(semi + 1), layout());
        else
            m_engine->host().action(dblclick_action, dblclick_param, layout());
    }
}

void GuiObject::goto_target() {
    m_window_moved = false; // guiobject_gotoTarget: from the GUI position (its timer sets the window there)
    if (!target.has_x && !target.has_y && !target.has_w && !target.has_h && !target.has_a) return;
    target.x0 = x;
    target.y0 = y;
    target.w0 = w_set ? w : width();
    target.h0 = h_set ? h : height();
    target.a0 = alpha;
    if (!target.has_x) target.x1 = x;
    if (!target.has_y) target.y1 = y;
    if (!target.has_w) target.w1 = target.w0;
    if (!target.has_h) target.h1 = target.h0;
    if (!target.has_a) target.a1 = alpha;
    // guiobject_gotoTarget: start_time = 0, the target timer (20 ms: slice 0) set: its first run is the next tick;
    // set from a timer's callback, in the running tick (runCurSlice's loop runs the slice again, Engine::tick_at
    // runs it after the tick's timers), whose first run takes its time as start_time without moving (n = 0):
    // Eeyore-toy1's blink, a gotoTarget in onTargetReached; at speed 0 (ttime 0) that run already reaches the
    // target (Kepler_1.1's planets: setTargetSpeed(0.03), a new target every tick of a 30 ms timer).
    // From a low precision timer's callback the slice's next turn, a wheel on (Engine::slice0_after_dispatch).
    target.t0 = -1;
    target.next_tick = m_engine ? m_engine->first_run_tick(m_engine->now(), 0) : 0;
    if (m_engine && m_engine->dispatch_tick() >= 0 && !m_engine->dispatch_low_res()) target.next_tick = m_engine->dispatch_tick();
    target.seq = m_engine ? m_engine->next_target_seq() : 0;
    target.active = true;
}

bool GuiObject::step_target(double now) {
    if (!target.active) return false;
    // GuiObjectI::onTargetTimer, on the multiplexer's ticks: n = elapsed * 256 / (250 * speed) ms (MulDiv,
    // rounded), 0 on the first run, at most 255; a sine ease of n / 255; positions truncated.
    if (m_engine) {
        const long long tick = m_engine->timer_tick_at(now);
        if (tick < target.next_tick) return true; // nothing until its timer runs
        target.next_tick = tick + 1;
        now = double(tick) * m_engine->tick_ms() / 1000.0; // when that tick ran
    }
    const int ttime = std::max(0, 250 * target.speed);
    int n;
    if (target.t0 < 0) {
        n = 0;
        target.t0 = now;
    } else {
        const long long el = std::llround((now - target.t0) * 1000.0);
        n = ttime == 0 ? 255 : int(std::min<long long>(255, (el * 256 + ttime / 2) / ttime));
    }
    if (ttime == 0) n = 255;
    const float s = float(std::sin((float(n) / 255) * 3.14159265358979f - 3.14159265358979f / 2) / 2 + 0.5);
    auto lerp = [s](int a, int b) { return int(float(b - a) * s + float(a)); };
    int nx = lerp(target.x0, target.x1), ny = lerp(target.y0, target.y1);
    const int nw = lerp(target.w0, target.w1), nh = lerp(target.h0, target.h1), na = lerp(target.a0, target.a1);
    if (target.reverse && class_id() == cls::Layout) {
        // GuiObjectI::onTargetTimer with reversetarget: the position moves by the size change (times the render
        // ratio), then down/right until the bottom-right edge is back where it was (Winamp_Modern's drawer opening
        // to the top)
        const double rat = m_engine ? m_engine->scale(static_cast<Layout*>(this)) : 1.0;
        nx = int(float(target.x0) - float(target.w1 - target.w0) * s * float(rat));
        ny = int(float(target.y0) - float(target.h1 - target.h0) * s * float(rat));
        const double right = target.x0 + target.w0 * rat, bottom = target.y0 + target.h0 * rat;
        while (ny + nh * rat < bottom) ++ny;
        while (nx + nw * rat < right) ++nx;
    }
    const double f = n >= 255 ? 1.0 : 0.0;
    if (class_id() == cls::Layout) {
        auto* l = static_cast<Layout*>(this);
        if (target.has_x || target.has_y || target.reverse) { // script coordinates (Engine::to_script)
            l->screen_x = m_engine ? m_engine->from_script(nx) : nx;
            l->screen_y = m_engine ? m_engine->from_script(ny) : ny;
            l->moved_by_script = true;
        }
        // guiobject_setGuiPosition -> BaseWnd::resize: minimum/maximum size only with min/max enforcers (as the script's
        // resize()): Winamp_Modern's drawer animates from 280 although onBeforeOpeningDrawer set minimum_h 380
        if (target.has_w || target.has_h) {
            l->set_size(nw, nh, !l->shown || l->has_size_enforcers());
            if (l->shown) l->sized_by_script = true;
        }
        if (target.has_a) l->alpha = na;
        if (m_engine) m_engine->layout_changed(l);
    } else {
        if (target.has_x) x = nx;
        if (target.has_y) y = ny;
        // guiobject_setGuiPosition(x, y, w, h, NULL...): the relat flags stay (Winamp_Modern's config drawer,
        // relatw="1" w="0": setTargetW(getGuiW()) keeps it the layout's width)
        if (target.has_w) { w = nw; w_set = true; }
        if (target.has_h) { h = nh; h_set = true; }
        // guiobject_setAlpha: BaseWnd::setAlpha(a), the inactive alpha the same (a text faded in from setAlpha(0)
        // shows in an inactive window too: Simple_Skin_V5's about page)
        if (target.has_a) alpha = inactive_alpha = na;
        if (m_parent) update_rect(m_parent->rect());
    }
    if (f >= 1.0) {
        target.active = false;
        target.has_x = target.has_y = target.has_w = target.has_h = target.has_a = false;
        return false;
    }
    return true;
}

void GuiObject::cancel_target() {
    target.active = false;
    target.has_x = target.has_y = target.has_w = target.has_h = target.has_a = false;
}

// --- Group -------------------------------------------------------------------------------------

Group::~Group() = default;

void Group::kill() {
    if (!alive()) return;
    for (auto& c : children) c->kill();
    if (m_engine) m_engine->stop_scripts(*this);
    for (auto& s : scripts) s->disabled = true;
    GuiObject::kill();
}

bool Group::apply_param(const std::string& n, const std::string& v) {
    if (n == "background") {
        background = v;
        background_bmp = load_bmp(this, v);
        draw_background = true; // Wasabi: setBaseTexture + setDrawBackground(1)
        invalidate();
        return true;
    }
    if (n == "drawbackground") {
        draw_background = parse_int(v) != 0; // WTOI
        invalidate();
        return true;
    }
    if (n == "default_w" || (n == "w" && !w_set && class_id() != cls::Layout && false)) {
        default_w = parse_int(v);
        default_w_given = true;
        return true;
    }
    if (n == "default_h") {
        default_h = parse_int(v);
        default_h_given = true;
        return true;
    }
    if (n == "minimum_w") { min_w = parse_int(v); return true; }
    if (n == "minimum_h") { min_h = parse_int(v); return true; }
    if (n == "maximum_w") { max_w = parse_int(v); return true; }
    if (n == "maximum_h") { max_h = parse_int(v); return true; }
    if (n == "lockminmax") { lock_minmax = parse_bool(v); return true; }
    if (n == "autowidthsource") { auto_w_source = v; based_w = INT_MIN; return true; }
    if (n == "autoheightsource") { auto_h_source = v; based_h = INT_MIN; return true; }
    // Wasabi applies a group's limits to its window only with propagatesize=1; ours always (by request).
    if (n == "propagatesize") return true;
    // XUIGROUP_INSTANCEID: the object's id from then on, also over a later id= (Group::setXmlParam); the groupdef
    // was id='s (SimpleSkin_1's title bar streaks: <group id="wasabi.titlebar.streak" instanceid="...left">)
    if (n == "instanceid") {
        instance_id = v;
        id = v;
        return true;
    }
    if (n == "id" && !instance_id.empty()) {
        id = instance_id;
        return true;
    }
    // read by the engine when it builds the group
    if (n == "inherit_group" || n == "inherit_content" || n == "instance_id" || n == "xuitag" || n == "name") return true;
    // its groupdef's (or an inherited one's: WoopieAMP3's wasabi.titlebar takes Winamp's), read when the engine builds it
    if (n == "embed_xui") {
        if (!v.empty()) embed_xui = v;
        return true;
    }
    // notify="content,<groupdef>" on Winamp3 frames: also read by Engine::build_object
    return GuiObject::apply_param(n, v);
}

// Wasabi's Group::getWidthBasedOn / getHeightBasedOn: from the source child's position and its own suggested size p:
// anchored at 0 with a relative size (w="-n" relatw="1"), p - size; anchored at 0 with a fixed size, pos + size;
// else (or no such child) none (INT_MIN).
int Group::size_based_on(bool horz) const {
    int& cached = horz ? based_w : based_h;
    if (cached != INT_MIN) return cached;
    const std::string& id = horz ? auto_w_source : auto_h_source;
    const GuiObject* o = id.empty() ? nullptr : find_object(id);
    if (!o) return INT_MIN;
    const bool set = horz ? o->w_set : o->h_set;
    const int p = horz ? o->auto_width() : o->auto_height();
    const int pos = horz ? o->x : o->y, rpos = horz ? o->rx : o->ry;
    const int size = set ? (horz ? o->w : o->h) : p, rsize = set ? (horz ? o->rw : o->rh) : 0;
    if (rpos == 0 && rsize == 1) cached = p - size;
    else if (rpos == 0 && rsize == 0) cached = horz ? p + pos : size + pos; // as Wasabi: width p + x, height h + y
    return cached;
}

void Group::child_auto_size_changed(GuiObject& child) {
    for (Group* g = child.parent(); g; g = g->parent()) {
        if (g->based_w == INT_MIN && g->based_h == INT_MIN) continue; // not measured yet: nothing to redo
        const bool src = (!g->auto_w_source.empty() && g->find_object(g->auto_w_source) == &child) ||
                         (!g->auto_h_source.empty() && g->find_object(g->auto_h_source) == &child);
        if (!src) continue;
        g->based_w = g->based_h = INT_MIN;
        if (g->parent()) g->update_rect(g->parent()->rect()); // Group::autoResize
        g->invalidate();
    }
}

// Group::getPreferences(SUGGESTED_W/H): the size it would take (its autowidthsource's, else its default), within
// its minimum_* / maximum_* (Rammstein_Reise_Reise's player-normal: no size, 300x300 limits, not 320x200)
static int within_limits(int v, int lo, int hi) {
    if (hi > 0) return lo > 0 ? std::min(hi, std::max(lo, v)) : std::min(hi, v);
    return lo > 0 ? std::max(lo, v) : v;
}

int Group::auto_width() const {
    if (const int b = size_based_on(true); b != INT_MIN) return within_limits(b, min_w, max_w);
    return within_limits(default_w > 0 || default_w_given ? default_w : 320, min_w, max_w);
}

int Group::auto_height() const {
    if (const int b = size_based_on(false); b != INT_MIN) return within_limits(b, min_h, max_h);
    return within_limits(default_h > 0 || default_h_given ? default_h : 200, min_h, max_h);
}

void Group::on_init() {
    // Group::reloadDefaults: the background's size is the suggested one only with neither w nor h given
    // (Resurgence's playlist shade, h="29": BaseWnd's 320, then its normal layout through linkwidth); a size of 0
    // is none (Layout::onInit: the background's size for w or h 0, Ichigo_Mashimaro's w="0" h="0" shades)
    const bool sized = (w_set && w != 0) || (h_set && h != 0);
    if (!sized && default_w == 0 && base_texture()) default_w = base_texture().width();
    if (!sized && default_h == 0 && base_texture()) default_h = base_texture().height();
    // a background whose file is missing: Winamp's "bitmap not found" image (64x64) is its base texture, so it
    // sizes the group (Alfa Romeo's playlist shade, then its normal layout through linkwidth: 275, not 320).
    // Not drawn here: that image is Winamp's art.
    constexpr int not_found_size = 64;
    if (!base_texture() && !background.empty() && m_engine && m_engine->skin().bitmap_missing(background)) {
        if (default_w == 0) default_w = not_found_size;
        if (default_h == 0) default_h = not_found_size;
    }
}

void Group::update_rect(const RECT& p) {
    GuiObject::update_rect(p);
    for (auto& c : children) c->update_rect(m_rect);
}

void StatusBarGroup::update_rect(const RECT& p) {
    GuiObject::update_rect(p);
    // the content group (the only child) between the command button bars
    if (!children.empty() && m_engine) {
        const auto [bl, br] = m_engine->host().status_button_widths(*this);
        GuiObject& bg = *children.front();
        bg.x = bl;
        bg.rx = 0;
        bg.w = -(bl + br);
        bg.rw = 1;
        bg.w_set = true;
    }
    for (auto& c : children) c->update_rect(m_rect);
}

void TitleBar::update_rect(const RECT& p) {
    GuiObject::update_rect(p);
    // titlebar.maki's resizeObjects: the title as wide as its text, centred on the layout; the streaks up to it
    // and from 1 px past it
    if (auto* title = dynamic_cast<Text*>(get_object("window.titlebar.title"))) {
        const int tw = title->auto_width();
        const Layout* l = layout();
        const RECT lr = l ? l->rect() : m_rect;
        const int lx = lr.left + (lr.right - lr.left - tw) / 2 - m_rect.left;
        auto place = [](GuiObject& o, int px, int pw, bool relw) {
            o.x = px;
            o.rx = 0;
            o.w = pw;
            o.rw = relw ? 1 : 0;
            o.w_set = true;
        };
        place(*title, lx, tw, false);
        if (GuiObject* left = get_object("wasabi.titlebar.streak.left")) place(*left, pad_left, lx - pad_left, false);
        if (GuiObject* right = get_object("wasabi.titlebar.streak.right")) place(*right, lx + tw + 1, -(lx + tw + 2 + pad_right), true);
    }
    for (auto& c : children) c->update_rect(m_rect);
}

bool TitleBar::apply_param(const std::string& n, const std::string& v) {
    // titlebar.maki's onSetXuiParam: each one adds to the padding
    if (n == "padtitleleft") pad_left += parse_int(v);
    else if (n == "padtitleright") pad_right += parse_int(v);
    else return Group::apply_param(n, v);
    if (m_parent && m_parent->alive()) update_rect(m_parent->rect());
    return true;
}

static RECT intersect(const RECT& a, const RECT& b) {
    RECT r{};
    IntersectRect(&r, &a, &b);
    return r;
}

void Group::paint_children(Surface& s, int a) {
    for (auto& c : children) {
        // BaseWnd::paintTree paints every visible child whatever its alpha (the widgets' blits draw nothing at
        // alpha 0), and SStatus paints without alpha: a Status with alpha="0" still shows (WinAMPloid's eyelids).
        int ca = c->painting_alpha();
        if (!c->visible || (ca <= 0 && !c->is_a(cls::Status)) || c->own_window()) continue; // those: Engine::render
        // A layer a script made (new Layer) and attached with init(group) shows its parent groups' alpha twice in
        // Winamp, one in XML once (checked with patched Symplicipod captures: its CmTicker letters in an alpha 180
        // group at (180/255)^2, the XML timer digits beside them at 180/255). Not for a newGroup() result: untested.
        if (c->script_attached && !dynamic_cast<Group*>(c.get())) ca = ca * a / 255;
        if (auto* g = dynamic_cast<Group*>(c.get()); g && g->unsized()) {
            // Still a window: BaseWnd::paintTree gives each child its rect ANDed with its parent's update
            // region, so what lies left of or above the group (an off-screen slider at x=-100) is cut.
            const RECT& gr = g->rect();
            if (gr.right <= gr.left || gr.bottom <= gr.top) continue;
            if (const RECT k = intersect(s.clip(), gr); s.area_render && (k.right <= k.left || k.bottom <= k.top)) continue; // as below
            s.push_clip(gr);
            g->paint(s, a * ca / 255);
            s.pop_clip();
            continue;
        }
        const RECT& r = c->rect();
        if (r.right <= r.left || r.bottom <= r.top) continue;
        // outside the area Engine::render_area draws again: a group, whose children are cut to it, or a layer draws
        // nothing (texts may draw past their rect, within their parent's: Engine::draw_text). Whole renders paint
        // everything still: painting has effects a skin's animation shows (Bento's about box credits, off by some px)
        if (const RECT k = intersect(s.clip(), r);
            s.area_render && (k.right <= k.left || k.bottom <= k.top) && (dynamic_cast<Group*>(c.get()) || dynamic_cast<Layer*>(c.get())))
            continue;
        s.push_clip(r);
        if (c->region_mask.empty()) {
            c->paint(s, a * ca / 255);
        } else {
            // setRegion clips the drawing too: put back what was under the pixels outside the region.
            const RECT k = s.clip();
            const int mw = r.right - r.left;
            std::vector<uint32_t> under;
            for (int py = k.top; py < k.bottom; ++py)
                for (int px = k.left; px < k.right; ++px) under.push_back(s.at(px, py));
            c->paint(s, a * ca / 255);
            size_t i = 0;
            for (int py = k.top; py < k.bottom; ++py)
                for (int px = k.left; px < k.right; ++px, ++i) {
                    const size_t m = size_t(py - r.top) * mw + (px - r.left);
                    if (m >= c->region_mask.size() || !c->region_mask[m]) s.data()[size_t(py) * s.width() + px] = under[i];
                }
        }
        s.pop_clip();
    }
}

bool Group::background_has_holes() {
    if (!background_bmp) return false;
    const RECT& sr = background_bmp.src;
    if (m_holes_img != background_bmp.img.get() || !EqualRect(&m_holes_src, &sr)) {
        m_holes_img = background_bmp.img.get();
        m_holes_src = sr;
        m_holes = false;
        for (int py = 0; py < background_bmp.height() && !m_holes; ++py)
            for (int px = 0; px < background_bmp.width(); ++px)
                if (!(background_bmp.pixel(px, py) >> 24)) { m_holes = true; break; }
    }
    return m_holes;
}

// min_alpha: the background's pixels in the shape (Wasabi's RegionI minalpha; 255 for a layout without desktop alpha).
void Group::add_shape(std::vector<uint8_t>& out, const RECT& area, int min_alpha, bool paint_clip) {
    const int aw = area.right - area.left;
    const RECT r = intersect(m_rect, area);
    std::vector<uint8_t> mask(out.size(), 0); // this group's composed shape
    const int gw = width(), gh = height();
    // The region of the background (Group::ensureScaledRegValid): at its own size unless the group's differs
    // by more than 1%, then scaled as RegionI::scale(.., round): each rect's left/top (int)(v * s - 1), its
    // right/bottom (int)(v * s + 0.99999), so 1-pixel gaps close.
    if (const BitmapRef& bg = base_texture(); bg && gw > 0 && gh > 0 && bg.width() > 0 && bg.height() > 0) {
        const int bw = bg.width(), bh = bg.height();
        const float sx = float(gw) / float(bw), sy = float(gh) / float(bh);
        const bool scaled = std::fabs(sx - 1.0f) > 0.01f || std::fabs(sy - 1.0f) > 0.01f;
        if (!scaled) {
            for (int py = r.top; py < r.bottom; ++py) {
                const int by = py - m_rect.top;
                if (by >= bh) break;
                for (int px = r.left; px < std::min<int>(r.right, m_rect.left + bw); ++px)
                    if (int(bg.pixel(px - m_rect.left, by) >> 24) >= min_alpha) mask[size_t(py - area.top) * aw + (px - area.left)] = 1;
            }
        } else {
            // not clipped to the group: the scaled region goes into the parent as it is, so its first row and column
            // reach 1 pixel above and left of it (Nazala_v0.1_Black_Edition's Pledit: the black row over the frame)
            for (int by = 0; by < bh; ++by) {
                const int y0 = std::max<int>(area.top, m_rect.top + int(double(by) * sy - 1));
                const int y1 = std::min<int>(area.bottom, m_rect.top + int(double(by + 1) * sy + 0.99999));
                if (y0 >= y1) continue;
                for (int bx = 0; bx < bw; ++bx) {
                    if (int(bg.pixel(bx, by) >> 24) < min_alpha) continue;
                    const int x0 = std::max<int>(area.left, m_rect.left + int(double(bx) * sx - 1));
                    const int x1 = std::min<int>(area.right, m_rect.left + int(double(bx + 1) * sx + 0.99999));
                    for (int py = y0; py < y1; ++py)
                        for (int px = x0; px < x1; ++px) mask[size_t(py - area.top) * aw + (px - area.left)] = 1;
                }
            }
        }
    }
    // rectrgn="1" (Group::Group has it off): BaseWnd::computeComposedRegion replaces the own region with the group's
    // rect (reg->setRect of getNonClientRect, offset by the parent again: at twice its place, as other rect objects
    // below). CoversOnly's Pledit layout group: its frame stays with the playlist holder's sysregion.
    if (rectrgn && class_id() != cls::Layout) {
        std::fill(mask.begin(), mask.end(), uint8_t(0));
        const RECT dr = intersect(RECT{m_rect.left * 2, m_rect.top * 2, m_rect.right + m_rect.left, m_rect.bottom + m_rect.top}, area);
        for (int py = dr.top; py < dr.bottom; ++py)
            for (int px = dr.left; px < dr.right; ++px) mask[size_t(py - area.top) * aw + (px - area.left)] = 1;
    }
    // BaseWnd::computeComposedRegion: the own region ANDed with the visible "and" children's shapes, then
    // the "or" children's added, then the "sub" (-1) children's cut out of this group's shape only (what a sibling
    // adds stays: Winamp_Modern's config drawer cuts its corners, the player over it keeps its edges); "sub2" (-2)
    // ones cut the whole window (Engine::render).
    auto child_shape = [&](GuiObject& c, std::vector<uint8_t>& m) {
        if (auto* g = dynamic_cast<Group*>(&c)) {
            g->add_shape(m, area);
            return;
        }
        const RECT cr = intersect(c.rect(), area);
        // a skin Button (no borders: no rect region) is its current image's shape at the image's own size
        // (ButtonWnd::getRegion: RegionI of the normal, pushed or hilited bitmap, minalpha 1); without one, nothing
        if (auto* b = dynamic_cast<Button*>(&c); b && !b->borders) {
            const BitmapRef* bm = &b->image;
            if (b->pressed && b->hovered) { if (b->down) bm = &b->down; }
            else if (b->hovered && b->hover) bm = &b->hover;
            if (!*bm) return;
            const RECT& br = c.rect();
            for (int py = cr.top; py < std::min<int>(cr.bottom, br.top + bm->height()); ++py)
                for (int px = cr.left; px < std::min<int>(cr.right, br.left + bm->width()); ++px)
                    if (bm->pixel(px - br.left, py - br.top) >> 24) m[size_t(py - area.top) * aw + (px - area.left)] = 1;
            return;
        }
        // a grid with rectrgn="0": its cells' shapes, each stretched as drawn (Grid::doPaint's region); else its rect
        if (auto* gd = dynamic_cast<Grid*>(&c); gd && !gd->rectrgn) {
            Surface tmp;
            tmp.resize(area.right, area.bottom);
            tmp.clear(0);
            gd->paint(tmp, 255);
            for (int py = cr.top; py < cr.bottom; ++py)
                for (int px = cr.left; px < cr.right; ++px)
                    if (tmp.data()[size_t(py) * tmp.width() + px] >> 24) m[size_t(py - area.top) * aw + (px - area.left)] = 1;
            return;
        }
        auto* l = dynamic_cast<Layer*>(&c);
        // an object that is a group in Winamp (an xuitag groupdef of its system skin: Wasabi:Button, the sliders, ...)
        // but a single object here has no region of its own there (Group: setRectRgn(0)), only its children's with a
        // region op, which these have none of: nothing (Circlo_T_roniC's help: Wasabi:Button sysregion="1")
        static const char* const xui_groups[] = {"wasabi:button", "wasabi:togglebutton", "wasabi:iconbutton", "wasabi:editbox",
                                                 "wasabi:editor", "wasabi:hslider", "wasabi:vslider", "wasabi:text",
                                                 "wasabi:titlebar", "winamp:browser"};
        if (!l && std::any_of(std::begin(xui_groups), std::end(xui_groups), [&](const char* t) { return iequals(c.tag, t); })) return;
        if (!l) {
            // any other object is its rect, as Wasabi has it: BaseWnd::computeComposedRegion sets its region to its rect
            // in the window's coordinates (getNonClientRect), and the parent offsets that by the object's position
            // again, so the shape lands at twice its place (LeopardxTNV's shade: the imageless Volume slider at 15,2
            // adds 30,4-108,16). At 0,0 (frames' sysregion groups) it's where the object is.
            const RECT& o = c.rect();
            const RECT dr = intersect(RECT{o.left * 2, o.top * 2, o.right + o.left, o.bottom + o.top}, area);
            for (int py = dr.top; py < dr.bottom; ++py)
                for (int px = dr.left; px < dr.right; ++px) m[size_t(py - area.top) * aw + (px - area.left)] = 1;
            return;
        }
        // a "bitmap not found" one adds nothing: none of its 64x64 (Tuneup_v1's LCDhighlight, sysregion="1")
        if (l->image_missing) return;
        for (int py = cr.top; py < cr.bottom; ++py)
            for (int px = cr.left; px < cr.right; ++px)
                // a layer with a region op is shaped by its image (Layer::setRegionOp)
                if (!l->image || (l->pixel_at(POINT{px, py}) >> 24)) m[size_t(py - area.top) * aw + (px - area.left)] = 1;
    };
    if (paint_clip)
        for (size_t i = 0; i < mask.size(); ++i)
            if (mask[i]) out[i] = 1;
    std::vector<uint8_t> and_mask;
    for (auto& c : children) {
        if (!c->visible || c->alpha <= 0 || c->region_op() != 2) continue;
        if (and_mask.empty()) and_mask.assign(mask.size(), 0);
        child_shape(*c, and_mask);
    }
    if (!and_mask.empty())
        for (size_t i = 0; i < mask.size(); ++i) mask[i] &= and_mask[i];
    for (auto& c : children)
        if (c->visible && c->alpha > 0 && c->region_op() == 1) child_shape(*c, mask);
    std::vector<uint8_t> sub_mask;
    for (auto& c : children) {
        if (!c->visible || c->alpha <= 0 || c->region_op() != -1) continue;
        if (sub_mask.empty()) sub_mask.assign(mask.size(), 0);
        child_shape(*c, sub_mask);
    }
    for (size_t i = 0; i < sub_mask.size(); ++i)
        if (sub_mask[i]) mask[i] = 0;
    for (size_t i = 0; i < mask.size(); ++i)
        if (mask[i]) out[i] = 1;
}

int Group::region_op() const {
    if (regionop_given || class_id() == cls::Layout) return regionop;
    for (const auto& c : children)
        if (c->region_op() != 0) return 1;
    return 0;
}

bool Group::background_region_empty() {
    const BitmapRef& bg = base_texture();
    if (!bg || !bg.img) return true;
    if (m_empty_img == bg.img.get() && EqualRect(&m_empty_src, &bg.src)) return m_empty;
    m_empty_img = bg.img.get();
    m_empty_src = bg.src;
    m_empty = true;
    for (int y = 0; y < bg.height() && m_empty; ++y)
        for (int x = 0; x < bg.width(); ++x)
            if (bg.pixel(x, y) >> 24) { m_empty = false; break; }
    return m_empty;
}

void Group::paint(Surface& s, int a) {
    // Group::onPaint: RenderBaseTexture, the base texture of getBaseTextureWindow, the group itself while its
    // background's region isn't empty, else the nearest parent's (a layout's: its alphabackground under desktop
    // alpha), stretched over that window and clipped to the group: MERV's drawer group, transparent, draws the
    // layout's shadow again over its area. Without a bitmap of its own (background="": Metal_Gear_Solid_2_Skin's
    // slidegroup, drawbackground still set) it's the parent's too.
    if (const BitmapRef& bg = base_texture(); draw_background) {
        if (bg && (class_id() == cls::Layout || !background_region_empty())) {
            s.draw(bg, m_rect, a);
        } else {
            for (Group* p = parent(); p; p = p->parent()) {
                if (p->class_id() != cls::Layout && p->background_region_empty()) continue;
                if (const BitmapRef& pb = p->base_texture()) {
                    s.push_clip(m_rect);
                    s.draw(pb, p->rect(), a);
                    s.pop_clip();
                }
                break;
            }
        }
    }
    // The layout is a top-level window: Wasabi clips only virtual child groups to their shape (BaseWnd::paintTree).
    if (class_id() == cls::Layout || !background_has_holes()) {
        paint_children(s, a);
        return;
    }
    const RECT k = intersect(s.clip(), m_rect);
    if (k.right <= k.left || k.bottom <= k.top) return;
    const int kw = k.right - k.left;
    std::vector<uint8_t> mask(size_t(kw) * (k.bottom - k.top), 0);
    add_shape(mask, k, 1, true);
    std::vector<uint32_t> under;
    under.reserve(mask.size());
    for (int py = k.top; py < k.bottom; ++py)
        for (int px = k.left; px < k.right; ++px) under.push_back(s.at(px, py));
    paint_children(s, a);
    size_t i = 0;
    for (int py = k.top; py < k.bottom; ++py)
        for (int px = k.left; px < k.right; ++px, ++i)
            if (!mask[i]) s.data()[size_t(py) * s.width() + px] = under[i];
}

GuiObject* Group::hit_child(POINT p) {
    if (!visible) return nullptr;
    // BaseWnd::findRootWndChild enters a group only at points in its rect. A group with no size is AUTOWH (65534)
    // wide and high there: it reaches right and down without end, but not above or left of its origin (PAD's
    // equalizer drawer, parked above its lcd group, isn't clicked through the player's top)
    if (p.x < m_rect.left || p.y < m_rect.top) return nullptr;
    if (!unsized() && (p.x >= m_rect.right || p.y >= m_rect.bottom)) return nullptr;
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        if (!(*it)->visible) continue;
        if (GuiObject* hit = (*it)->hit_child(p)) return hit;
    }
    if (const BitmapRef& bg = base_texture(); !ghost && bg) {
        const uint32_t px = bg.pixel(p.x - m_rect.left, p.y - m_rect.top);
        if (px >> 24) return this;
    }
    return nullptr;
}

GuiObject* Layout::hit_child(POINT p) {
    GuiObject* o = Group::hit_child(p);
    return o && !o->is_enabled() ? this : o;
}

GuiObject* Group::get_object(const std::string& oid) const {
    for (const auto& c : children)
        if (c->alive() && iequals(c->id, oid)) return c.get();
    return nullptr;
}

GuiObject* Group::find_object(const std::string& oid) const {
    if (GuiObject* o = get_object(oid)) return o;
    for (const auto& c : children) {
        if (auto* g = dynamic_cast<Group*>(c.get()))
            if (GuiObject* o = g->find_object(oid)) return o;
    }
    return nullptr;
}

GuiObject* Group::find_object_chain(const std::string& oid) const {
    if (GuiObject* o = find_object(oid)) return o;
    const GuiObject* from = this;
    for (Group* p = parent(); p; from = p, p = p->parent()) {
        if (iequals(p->id, oid)) return p;
        for (const auto& c : p->children)
            if (c.get() != from && c->alive() && iequals(c->id, oid)) return c.get();
        for (const auto& c : p->children)
            if (c.get() != from)
                if (auto* g = dynamic_cast<Group*>(c.get()))
                    if (GuiObject* o = g->find_object(oid)) return o;
    }
    return nullptr;
}

// --- Layout / Container ------------------------------------------------------------------------

Layout::Layout(Engine* e, Container* c) : Group(e, cls::Layout, nullptr), container(c) {}

bool Layout::desktop_alpha_on() const {
    if (!desktop_alpha) return false;
    const unsigned long long gen = m_engine ? m_engine->object_changes : 0;
    if (m_alpha_checked != gen) {
        m_alpha_checked = gen;
        std::function<bool(const Group&)> safe = [&](const Group& g) {
            for (const auto& c : g.children) {
                if (!c->alive()) continue;
                if (c->breaks_desktop_alpha()) return false;
                if (auto* sg = dynamic_cast<const Group*>(c.get()); sg && !safe(*sg)) return false;
            }
            return true;
        };
        m_alpha_safe = safe(*this);
    }
    return m_alpha_safe;
}

bool Layout::has_web_page() const {
    const unsigned long long gen = m_engine ? m_engine->object_changes : 0;
    if (m_web_checked != gen) {
        m_web_checked = gen;
        std::function<bool(const Group&)> any = [&](const Group& g) {
            for (const auto& c : g.children) {
                if (!c->alive()) continue;
                if (c->class_id() == cls::Browser) return true;
                if (auto* sg = dynamic_cast<const Group*>(c.get()); sg && any(*sg)) return true;
            }
            return false;
        };
        m_web_page = any(*this);
    }
    return m_web_page;
}

bool Layout::apply_param(const std::string& n, const std::string& v) {
    if (n == "resizable") resizable = parse_bool(v, true);
    else if (n == "noparent") no_parent = parse_bool(v);
    else if (n == "noactivation") no_activation = parse_int(v) != 0; // Wasabi: WTOI
    else if (n == "nodock") no_dock = parse_int(v) != 0;
    else if (n == "ontop") on_top = parse_bool(v);
    // Wasabi's docked toolbars (AppBarWnd: the window docked to a screen edge as a Windows app bar): declined,
    // superseded by Windows 7's Aero Snap
    else if (n == "forcealpha") return ignored(n, "our windows are always layered (skins only set it to 1)");
    else if (n == "appbar") return ignored(n, "docked toolbars: declined, superseded by Aero Snap");
    else if (n == "scalable") scalable = parse_bool(v);
    else if (n == "desktopalpha") {
        desktop_alpha = parse_int(v) != 0; // as Wasabi: WTOI
        invalidate();
    } else if (n == "alphabackground") {
        desktop_alpha = true; // as Wasabi: setWantDesktopAlpha(1)
        alpha_background = v;
        alpha_background_bmp = load_bmp(this, v);
        draw_background = true; // Wasabi: setDrawBackground(1)
        invalidate();
    }
    else if (n == "lockto") lock_to = v;
    else if (n == "owner") owner = v;
    else if (n == "snapadjustleft" || n == "snapadjusttop" || n == "snapadjustright" || n == "snapadjustbottom") {
        RECT r = snap_adjust;
        (n == "snapadjustleft" ? r.left : n == "snapadjusttop" ? r.top : n == "snapadjustright" ? r.right : r.bottom) = parse_int(v);
        set_snap_adjust(r);
    }
    else if (n == "unlinked") unlinked = parse_int(v) != 0;
    else if (n == "linkwidth") link_width = v;
    else if (n == "linkheight") link_height = v;
    else if (n == "w") { w = default_w = parse_int(v); w_set = true; }
    else if (n == "h") { h = default_h = parse_int(v); h_set = true; }
    else if (n == "x" || n == "y") {
        (n == "x" ? lock_x : lock_y) = parse_int(v); // for lockto= (Layout::updateLockedLayouts)
        return ignored(n, "windows open at the container's or the saved position");
    }
    else return Group::apply_param(n, v);
    return true;
}

void Layout::set_snap_adjust(const RECT& r) {
    snap_adjust = r;
    if (m_engine) m_engine->host().snap_adjust_changed(*this);
    if (alive()) fire("onsnapadjustchanged", {});
}

void Layout::size_limits(int& mnw, int& mnh, int& mxw, int& mxh) const {
    mnw = min_w, mnh = min_h, mxw = max_w, mxh = max_h;
    if (lock_minmax) {
        mnw = mxw = std::max(width(), 1);
        mnh = mxh = std::max(height(), 1);
        return;
    }
    // As BaseWnd::getPreferences with min/max enforcers: an inner group's limits plus the layout's
    // size around it; mins and maxes each take the largest.
    const auto merge = [](int& acc, int v) { if (v > 0) acc = acc > 0 ? std::max(acc, v) : v; };
    std::function<void(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children) {
            auto* sg = dynamic_cast<const Group*>(c.get());
            if (!sg) continue;
            if (sg->lock_minmax && sg->width() > 0 && sg->height() > 0) { // its own size: the window's now
                merge(mnw, width()), merge(mxw, width()), merge(mnh, height()), merge(mxh, height());
            } else if ((sg->min_w | sg->min_h | sg->max_w | sg->max_h) && sg->width() > 0 && sg->height() > 0) {
                const int dx = width() - sg->width(), dy = height() - sg->height();
                if (sg->min_w > 0) merge(mnw, sg->min_w + dx);
                if (sg->min_h > 0) merge(mnh, sg->min_h + dy);
                if (sg->max_w > 0) merge(mxw, sg->max_w + dx);
                if (sg->max_h > 0) merge(mxh, sg->max_h + dy);
            }
            walk(*sg);
        }
    };
    walk(*this);
}

void Layout::clamp_size(int& nw, int& nh, bool user) const {
    int mnw = min_w, mnh = min_h, mxw = max_w, mxh = max_h;
    if (user) {
        size_limits(mnw, mnh, mxw, mxh);
        // An axis that can't be resized keeps its size (inner groups may be squeezed below their limits).
        if (mnw > 0 && mxw > 0 && mnw >= mxw) mnw = mxw = std::max(w_set ? w : default_w, 1);
        if (mnh > 0 && mxh > 0 && mnh >= mxh) mnh = mxh = std::max(h_set ? h : default_h, 1);
    }
    if (mnw > 0) nw = std::max(nw, mnw);
    if (mnh > 0) nh = std::max(nh, mnh);
    if (mxw > 0) nw = std::min(nw, mxw);
    if (mxh > 0) nh = std::min(nh, mxh);
    nw = std::max(nw, 1);
    nh = std::max(nh, 1);
}

std::string Layout::user_resize_mode(const std::string& mode) const {
    if (!resizable || mode.empty()) return {};
    int mnw, mnh, mxw, mxh;
    size_limits(mnw, mnh, mxw, mxh);
    const bool fixed_w = mnw > 0 && mxw > 0 && mnw >= mxw, fixed_h = mnh > 0 && mxh > 0 && mnh >= mxh;
    std::string m = to_lower(mode);
    const auto drop = [&](const char* s) {
        if (auto p = m.find(s); p != std::string::npos) m.erase(p, strlen(s));
    };
    if (fixed_w) { drop("left"); drop("right"); }
    if (fixed_h) { drop("top"); drop("bottom"); }
    return m;
}

bool Layout::holds_window() const {
    if (!shown) return false;
    std::function<bool(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children) {
            if (!c->visible) continue;
            if (auto* sg = dynamic_cast<const Group*>(c.get())) {
                if (walk(*sg)) return true;
                continue;
            }
            if (!dynamic_cast<const Placeholder*>(c.get()) || !c->is_a(cls::WindowHolder) || c->get_param("autoopen") == "0") continue;
            const std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
            if (ref.find("guid:") != std::string::npos || ref.find('{') != std::string::npos) return true;
        }
        return false;
    };
    return walk(*this);
}

bool Layout::has_size_enforcers() const {
    if (holds_window()) return true;
    std::function<bool(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children)
            if (auto* sg = dynamic_cast<const Group*>(c.get())) {
                if (sg->lock_minmax || (sg->min_w | sg->min_h | sg->max_w | sg->max_h)) return true;
                if (walk(*sg)) return true;
            }
        return false;
    };
    return walk(*this);
}

void Layout::set_size(int nw, int nh, bool clamp) {
    if (clamp) clamp_size(nw, nh);
    nw = std::max(nw, 1);
    nh = std::max(nh, 1);
    if (nw == w && nh == h && w_set && h_set) return;
    w = nw;
    h = nh;
    w_set = h_set = true;
    layout_now();
    if (m_engine) m_engine->layout_changed(this);
    // Layout::onResize: the linked layouts follow (each keeps its other dimension)
    auto follow = [&](const std::string& layout_id, bool& busy, bool width) {
        if (layout_id.empty() || busy || !container) return;
        busy = true;
        Layout* o = container->get_layout(layout_id);
        if (o && o != this && !o->unlinked && !unlinked) {
            Ref<ScriptObject> keep(o);
            o->set_size(width ? this->width() : o->width(), width ? o->height() : this->height());
        }
        busy = false;
    };
    Ref<ScriptObject> keep(this);
    follow(link_width, in_link_width, true);
    follow(link_height, in_link_height, false);
}

void Layout::layout_now() {
    const int lw = std::max(w_set ? w : default_w, 1);
    const int lh = std::max(h_set ? h : default_h, 1);
    const RECT old = m_rect;
    m_rect = {0, 0, lw, lh};
    for (auto& c : children) c->update_rect(m_rect);
    if ((old.right != lw || old.bottom != lh) && (old.right || old.bottom))
        fire("onresize", {Value::of_int(0), Value::of_int(0), Value::of_int(lw), Value::of_int(lh)});
    invalidate();
}

Container::Container(Engine* e) : ScriptObject(e, cls::Container) {}
Container::~Container() = default;

Layout* Container::get_layout(const std::string& lid) const {
    for (const auto& l : layouts)
        if (iequals(l->id, lid)) return l.get();
    return nullptr;
}

void Container::switch_to(Layout* l) {
    if (!l || (l == current && layout_chosen)) return;
    const bool same = l == current; // the first choice of the layout current holds: only the events
    if (m_engine) {
        // Container::switchToLayout: onBeforeSwitchToLayout(oldlayout, newlayout) first, before the old layout
        // hides; the first choice has no old one (Wasabi's currentLayout is still -1)
        Ref<ScriptObject> keep(l);
        const Value a[2] = {same || !current ? Value::null_object() : Value::of_object(current), Value::of_object(l)};
        m_engine->fire(this, "onbeforeswitchtolayout", a, 2);
        if (!alive() || !l->alive() || (l == current && layout_chosen)) return; // the event switched or closed it
    }
    layout_chosen = true;
    Layout* old = current;
    current = l;
    if (visible && m_engine && !same) {
        if (old) {
            // As Wasabi's Container::switchToLayout: the new layout opens where the old one was
            // (its top-left), unless either is unlinked.
            if (!l->unlinked && !old->unlinked) {
                l->screen_x = old->screen_x;
                l->screen_y = old->screen_y;
                l->placed_by_switch = true;
            }
            m_engine->hide(old);
        }
        m_engine->switching_layout = true;
        m_engine->show(l);
        m_engine->switching_layout = false;
        if (old && old->alive() && l->alive()) m_engine->host().layout_switched(*old, *l);
    }
    if (m_engine) { // onSwitchToLayout(Layout newlayout): CCZ_Skateboard reads its id to start its EQ flip
        const Value a = Value::of_object(l);
        m_engine->fire(this, "onswitchtolayout", &a, 1);
    }
}

void Container::show() {
    if (video) return;
    if (!current && !layouts.empty()) current = layouts.front().get();
    const bool was = visible;
    visible = true;
    layout_chosen = true;
    if (current && m_engine) m_engine->show(current);
    if (m_engine) {
        Value a = Value::of_bool(true);
        m_engine->fire(this, "onshowlayout", nullptr, 0);
        (void)a;
        if (!was && alive()) m_engine->notify_window_toggled(*this, true);
    }
}

void Container::hide() {
    const bool was = visible;
    visible = false;
    if (current && m_engine) m_engine->hide(current);
    if (was && m_engine && alive()) m_engine->notify_window_toggled(*this, false);
}

// --- Layer -------------------------------------------------------------------------------------

bool Layer::apply_param(const std::string& n, const std::string& v) {
    // <albumart>: the element chosen in Preferences (Default UI's Album Art) draws the art
    if (is_a(cls::AlbumArtLayer) && n == "noautorefresh") {
        art_noautorefresh = parse_bool(v);
        return true;
    }
    if (is_a(cls::AlbumArtLayer) &&
        (n == "notfoundimage" || n == "stretched" || n == "source" || n == "align"))
        return ignored(n, "the Album Art element draws the art");
    if (n == "default") return true; // a Text parameter; Winamp's Layer doesn't read it either
    if (n == "image") {
        set_image(v);
        return true;
    }
    if (n == "inactiveimage") {
        inactive_image_id = v;
        inactive_image = load_bmp(this, v);
        return true;
    }
    if (n == "tile") {
        tile = parse_bool(v);
        return true;
    }
    if (n == "resize" || n == "scale") {
        // Wasabi's Layer::setResize / setScaler: the grip's direction (a grip is never a mover).
        std::string& mode = n == "resize" ? resize_mode : scale_mode;
        mode = to_lower(v);
        if (mode == "0" || mode == "1") mode.clear(); // not a direction
        static const char* const dirs[] = {"left", "right", "top", "bottom", "topleft", "topright", "bottomleft", "bottomright"};
        if (!mode.empty() && std::none_of(std::begin(dirs), std::end(dirs), [&](const char* d) { return mode == d; }))
            unsupported_value(n, v);
        return true;
    }
    if (n == "region") {
        const std::string id = trim(v);
        paint_region_inverted = !id.empty() && id[0] == '!';
        paint_region = id.empty() ? BitmapRef{} : load_bmp(this, paint_region_inverted ? id.substr(1) : id);
        invalidate();
        return true;
    }
    return GuiObject::apply_param(n, v);
}

void Layer::set_image(const std::string& iid) {
    image_id = iid;
    image = load_bmp(this, iid);
    image_missing = !image && m_engine && m_engine->skin().bitmap_missing(iid);
    if (m_parent) update_rect(m_parent->rect());
    invalidate();
}

void Layer::reload_images() {
    GuiObject::reload_images();
    if (!image_id.empty()) set_image(image_id); // also images set without a parameter
}

void Layer::on_init() {}

void Layer::paint(Surface& s, int a) {
    if (!paint_region) {
        paint_layer(s, a);
        return;
    }
    const RECT k = intersect(s.clip(), m_rect);
    if (k.right <= k.left || k.bottom <= k.top) return;
    std::vector<uint32_t> under;
    under.reserve(size_t(k.right - k.left) * (k.bottom - k.top));
    for (int py = k.top; py < k.bottom; ++py)
        for (int px = k.left; px < k.right; ++px) under.push_back(s.at(px, py));
    paint_layer(s, a);
    size_t i = 0;
    for (int py = k.top; py < k.bottom; ++py)
        for (int px = k.left; px < k.right; ++px, ++i) {
            const int rx = px - m_rect.left, ry = py - m_rect.top;
            const bool in = rx < paint_region.width() && ry < paint_region.height() && (paint_region.pixel(rx, ry) >> 24);
            if (in == paint_region_inverted) s.data()[size_t(py) * s.width() + px] = under[i];
        }
}

void Layer::paint_layer(Surface& s, int a) {
    if (fx.on && !tile && (fx.bgfx || image)) { // Layer::onPaint with fx_dmove (not tiled)
        fx_paint(s, a);
        return;
    }
    if (tile) {
        if (image) s.tile(image, m_rect, a);
        return;
    }
    // A zero-height (or -width) image element, e.g. h="0" (3Sat_Digital's component.left): Wasabi's stretch
    // (SkinBitmap::stretchToRectAlpha) widens the empty source a row up, then clamps each source row to
    // [0, height - 1] = -1: the row just above the element, stretched over the layer. Columns alike.
    BitmapRef img = image;
    if (img.img && img.height() == 0 && img.src.top > 0 && img.width() > 0) img.src.bottom = img.src.top--;
    if (img.img && img.width() == 0 && img.src.left > 0 && img.height() > 0) img.src.right = img.src.left--;
    if (img) s.draw(img, m_rect, a);
}

// --- Layer effects (Wasabi's Layer::fx_*, FxDynamicMove) ----------------------------------------------------------

namespace {
// tataki's MMX blenders (Winamp is a 32-bit build with MMX): 8-bit weights, 16-bit products, logical shifts.
inline uint32_t fx_bilinear(const uint32_t* p, int pitch, int xp, int yp) { // BLEND4_MMX: p the upper-left pixel
    const uint32_t fx = (uint32_t(xp) & 0xffff) >> 8, fy = (uint32_t(yp) & 0xffff) >> 8;
    const uint32_t a = p[0], b = p[1], c = p[pitch], d = p[pitch + 1];
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const uint32_t top = (((a >> sh) & 0xff) * (256 - fx) + ((b >> sh) & 0xff) * fx) >> 8;
        const uint32_t bot = (((c >> sh) & 0xff) * (256 - fx) + ((d >> sh) & 0xff) * fx) >> 8;
        out |= std::min<uint32_t>((top * (256 - fy) + bot * fy) >> 8 & 0xffff, 255) << sh;
    }
    return out;
}
inline uint32_t fx_mul(uint32_t a, int v) { // BLEND_MUL_MMX: a * v / 256 (v 0..255)
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) out |= ((((a >> sh) & 0xff) * uint32_t(v)) >> 8) << sh;
    return out;
}
inline uint32_t fx_adj(uint32_t a, uint32_t b, int v) { // BLEND_ADJ1_MMX: (a * (v + 1) + b * (255 - v)) / 256
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8)
        out |= std::min<uint32_t>((((a >> sh) & 0xff) * uint32_t(v + 1) + ((b >> sh) & 0xff) * uint32_t(255 - v)) >> 8, 255) << sh;
    return out;
}
constexpr double kPi = 3.14159265358979323846;
} // namespace

void Layer::fx_set_enabled(bool on) {
    if (fx.on == on) return;
    fx.on = on;
    if (on) {
        // Layer::fx_setEnabled: fx_onInit for the first layer turned on (a function-static flag)
        if (m_engine && !std::exchange(m_engine->fx_inited, true)) fire("fx_oninit");
        fx.canvas.clear();
        fx.cache_w = fx.cache_h = 4;
        fx.table.clear();
        fx.last_table.clear();
        fx.need_alpha = true;
        fx.alpha.assign(size_t(fx.grid_x + 1) * (fx.grid_y + 1), 0.0);
        fx.next_tick = -1;
    }
    invalidate();
}

void Layer::fx_set_grid(int x, int y) {
    fx.grid_x = x;
    fx.grid_y = y;
    if (!fx.on) return;
    fx.alpha.assign(size_t(std::max(x + 1, 0)) * std::max(y + 1, 0), 0.0); // FxDynamicMove::setGridSize
    fx.need_alpha = true;
}

void Layer::fx_restart() {
    fire("fx_oninit");
    std::fill(fx.canvas.begin(), fx.canvas.end(), 0u);
}

bool Layer::fx_tick(double now) {
    if (!fx.on || !fx.realtime || !is_visible()) return false;
    // setTimer(FX_TIMER, delay) on the multiplexer: as AnimatedLayer's, without counting skipped runs
    const int d = std::max(fx.delay, 1);
    const int k = (d / Engine::timer_resolution_ms) % Engine::timer_slices;
    const long long tick = m_engine->timer_tick_at(now);
    if (fx.next_tick < 0) fx.next_tick = m_engine->first_run_tick(now, k);
    if (tick < fx.next_tick) return false;
    fx.next_tick = tick + (k == 0 ? 1 : k);
    fire("fx_onframe");
    return true;
}

void Layer::fx_render(int w, int h, const uint32_t* input, int tw, int th, int pitch) {
    // the canvas: rows of w pixels, as FxDynamicMove writes them (*out++), sized up only (prepareCanvas)
    fx.cache_w = std::max(fx.cache_w, w);
    fx.cache_h = std::max(fx.cache_h, h);
    if (fx.canvas.size() < size_t(fx.cache_w) * fx.cache_h) fx.canvas.resize(size_t(fx.cache_w) * fx.cache_h, 0u);
    int xres = fx.grid_x + 1, yres = fx.grid_y + 1;
    if (xres > w) xres = w;
    if (yres > h) yres = h;
    xres = std::clamp(xres, 2, 256);
    yres = std::clamp(yres, 2, 256);
    bool first = false;
    const size_t tab_size = size_t(xres) * yres * 3 + size_t(xres) * 6 + 6;
    if (fx.flush || fx.last_th != th || fx.last_pitch != pitch || fx.last_tw != tw || fx.table.size() != tab_size ||
        fx.last_xres != xres || fx.last_yres != yres) {
        fx.last_xres = xres;
        fx.last_yres = yres;
        fx.last_tw = tw;
        fx.last_th = th;
        fx.last_pitch = pitch;
        fx.table.assign(tab_size, 0);
        fx.last_table.assign(tab_size, 0);
        first = true;
    }
    fx.flush = false;
    const int blend = fx.alphamode ? (1 | (fx.bgfx ? 2 : 0)) : 0;
    const bool sub = fx.bilinear;
    int w_adj = (tw - (sub ? 2 : 1)) << 16, h_adj = (th - (sub ? 2 : 1)) << 16;
    if (w_adj < 0) w_adj = 0;
    if (h_adj < 0) h_adj = 0;
    // the grid: each point's source position (16.16) and alpha
    {
        auto call = [&](const char* ev, double r, double d, double x, double y, double def) {
            const Value v = fire(ev, {Value::of_double(r), Value::of_double(d), Value::of_double(x), Value::of_double(y)});
            return m_engine && m_engine->last_fire_handled ? v.to_double() : def;
        };
        int* tab = fx.table.data();
        const double xsc = 2.0 / tw, ysc = 2.0 / th;
        const double dw2 = double(tw) * 32768.0, dh2 = double(th) * 32768.0;
        double max_d = std::sqrt(double(tw * tw + th * th)) * 0.5;
        const double div_max_d = 1.0 / max_d;
        max_d *= 65536.0;
        const int xc_dpos = (tw << 16) / (xres - 1), yc_dpos = (th << 16) / (yres - 1);
        int yc_pos = 0;
        for (int y = 0; y < yres; ++y) {
            int xc_pos = 0;
            for (int x = 0; x < xres; ++x) {
                const double xd = (double(xc_pos) - dw2) * (1.0 / 65536.0), yd = (double(yc_pos) - dh2) * (1.0 / 65536.0);
                xc_pos += xc_dpos;
                const double vx = xd * xsc, vy = yd * ysc;
                const double vd = std::sqrt(xd * xd + yd * yd) * div_max_d;
                const double vr = std::atan2(yd, xd) + kPi * 0.5;
                double a = 0.5;
                const size_t ai = size_t(y) * yres + x; // as FxDynamicMove (y * YRES + x)
                if (blend && fx.need_alpha) {
                    a = call("fx_ongetpixela", vr, vd, vx, vy, 0.5);
                    if (ai < fx.alpha.size()) fx.alpha[ai] = a;
                } else if (blend) {
                    a = ai < fx.alpha.size() ? fx.alpha[ai] : 0.0;
                }
                int t1, t2;
                if (!fx.rect) {
                    const double r = call("fx_ongetpixelr", vr, vd, vx, vy, vr);
                    const double d = call("fx_ongetpixeld", vr, vd, vx, vy, vd) * max_d;
                    t1 = int(dw2 + std::cos(r - kPi * 0.5) * d);
                    t2 = int(dh2 + std::sin(r - kPi * 0.5) * d);
                } else {
                    const double px = call("fx_ongetpixelx", vr, vd, vx, vy, vx);
                    const double py = call("fx_ongetpixely", vr, vd, vx, vy, vy);
                    t1 = int((px + 1.0) * dw2);
                    t2 = int((py + 1.0) * dh2);
                }
                if (!fx.wrap) {
                    t1 = std::clamp(t1, 0, w_adj);
                    t2 = std::clamp(t2, 0, h_adj);
                }
                *tab++ = t1;
                *tab++ = t2;
                *tab++ = std::clamp(int(a * 65536.0 * 256.0), 0, 0xff0000);
            }
            yc_pos += yc_dpos;
        }
        if (fx.alphaonce) fx.need_alpha = false;
    }
    // an unchanged table: nothing drawn (can_cache: not for bgfx)
    if (!fx.bgfx && !first && fx.table == fx.last_table) return;
    fx.last_table = fx.table;

    // the fixed-point interpolation over the layer
    int* interp = fx.table.data() + size_t(xres) * yres * 3;
    const int* rd = fx.table.data();
    const uint32_t* in = input;
    const uint32_t* blendin = input;
    uint32_t* out = fx.canvas.data();
    const int xc_dpos = (tw << 16) / (xres - 1), yc_dpos = (th << 16) / (yres - 1);
    int yc_pos = 0, lypos = 0, yl = h;
    auto src = [&](int xp, int yp) { return in + (xp >> 16) + size_t(yp >> 16) * pitch; };
    while (yl > 0) {
        yc_pos += yc_dpos;
        int yseek = (yc_pos >> 16) - lypos;
        if (!yseek) return;
        lypos = yc_pos >> 16;
        int* st = interp;
        const int xr3 = xres * 3;
        for (int l = xres; l--; rd += 3, st += 6) {
            st[0] = rd[0];
            st[1] = rd[1];
            st[2] = (rd[xr3] - rd[0]) / yseek;
            st[3] = (rd[xr3 + 1] - rd[1]) / yseek;
            st[4] = rd[2];
            st[5] = (rd[xr3 + 2] - rd[2]) / yseek;
        }
        if (yseek > yl) yseek = yl;
        yl -= yseek;
        while (yseek-- > 0) {
            int* sk = interp;
            int l = w, lpos = 0, xc_pos = 0;
            while (l > 0) {
                xc_pos += xc_dpos;
                int seek = (xc_pos >> 16) - lpos;
                if (!seek) return;
                lpos = xc_pos >> 16;
                int xp = sk[0], yp = sk[1], ap = sk[4];
                const int d_a = (sk[10] - ap) / seek;
                int d_x = (sk[6] - xp) / seek, d_y = (sk[7] - yp) / seek;
                sk[0] += sk[2];
                sk[1] += sk[3];
                sk[4] += sk[5];
                sk += 6;
                if (seek > l) seek = l;
                l -= seek;
                if (fx.wrap) {
                    xp %= w_adj + 1;
                    yp %= h_adj + 1;
                    if (xp < 0) xp += w_adj;
                    if (yp < 0) yp += h_adj;
                    if (d_x < -w_adj || d_x > w_adj) d_x = 0;
                    if (d_y < -h_adj || d_y > h_adj) d_y = 0;
                }
                while (seek-- > 0) {
                    if (fx.wrap) { // WRAPPING_LOOPS: by the steps' signs
                        if (d_x <= 0) { if (xp < 0) xp += w_adj; } else if (xp >= w_adj) xp -= w_adj;
                        if (d_y <= 0) { if (yp < 0) yp += h_adj; } else if (yp >= h_adj) yp -= h_adj;
                    }
                    uint32_t px = sub ? fx_bilinear(src(xp, yp), pitch, xp, yp) : *src(xp, yp);
                    if (blend & 2) px = fx_adj(px, *blendin++, ap >> 16);
                    else if (blend) px = fx_mul(px, ap >> 16);
                    if (blend) ap += d_a;
                    *out++ = px;
                    xp += d_x;
                    yp += d_y;
                }
            }
            blendin += pitch - w;
            sk[0] += sk[2]; // the rightmost point
            sk[1] += sk[3];
            sk[4] += sk[5];
        }
    }
}

void Layer::fx_paint(Surface& s, int a) {
    const int w = width(), h = height();
    if (w <= 0 || h <= 0) return;
    if (fx.bgfx) {
        // what is under the layer is the input, the result copied over it (BltCanvas::blit)
        std::vector<uint32_t> under(size_t(w) * h, 0u);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int sx = m_rect.left + x, sy = m_rect.top + y;
                if (sx >= 0 && sy >= 0 && sx < s.width() && sy < s.height()) under[size_t(y) * w + x] = s.at(sx, sy);
            }
        fx_render(w, h, under.data(), w, h, w);
        const RECT& c = s.clip();
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int sx = m_rect.left + x, sy = m_rect.top + y;
                if (sx >= c.left && sy >= c.top && sx < c.right && sy < c.bottom && sx < s.width() && sy < s.height())
                    s.data()[size_t(sy) * s.width() + sx] = fx.canvas[size_t(y) * w + x];
            }
        return;
    }
    if (!image || !image.img) return;
    if (fx.clear) std::fill(fx.canvas.begin(), fx.canvas.end(), 0u);
    const Bitmap& b = *image.img;
    const int tw = image.width(), th = image.height();
    // Layer::onPaint: at the layer's own size the effect over w x h; else rendered at the image's size
    // (getWidth/getHeight are the bitmap's) and stretched into the layer (Lexicon's 84 px knob in 65 px)
    const int rw = w == tw && h == th ? w : tw, rh = w == tw && h == th ? h : th;
    if (rw <= 0 || rh <= 0) return;
    fx_render(rw, rh, b.px.data() + size_t(image.src.top) * b.w + image.src.left, tw, th, b.w);
    auto bmp = std::make_shared<Bitmap>();
    bmp->w = rw;
    bmp->h = rh;
    bmp->px.assign(fx.canvas.begin(), fx.canvas.begin() + size_t(rw) * rh);
    BitmapRef ref;
    ref.img = std::move(bmp);
    ref.src = {0, 0, rw, rh};
    s.draw(ref, m_rect, a);
}

bool Layer::hit(POINT p) const {
    if (!GuiObject::hit(p)) return false;
    // Wasabi's Layer takes clicks over its whole rect (setRectRgn(1)), transparent pixels too, unless it has a
    // region op or rectrgn="0" (BaseWnd::ptInRegion): then its image's shape.
    if (rectrgn || !resize_mode.empty() || !scale_mode.empty() || !image) return true;
    return (pixel_at(p) >> 24) != 0;
}

uint32_t Layer::pixel_at(POINT p) const {
    const int iw = image.width(), ih = image.height();
    const int lx = (p.x - m_rect.left) * iw / std::max(1, width());
    const int ly = (p.y - m_rect.top) * ih / std::max(1, height());
    return image.pixel(tile ? (p.x - m_rect.left) % std::max(1, iw) : lx, tile ? (p.y - m_rect.top) % std::max(1, ih) : ly);
}

// The current frame's pixel: a played-out animation that ends transparent lets clicks through.
uint32_t AnimatedLayer::pixel_at(POINT p) const {
    const int f = std::clamp(frame, 0, std::max(0, frame_count() - 1));
    const int lx = p.x - m_rect.left, ly = p.y - m_rect.top;
    if (frame_w > 0 && frame_h <= 0) return image.pixel(f * frame_w + lx * frame_w / std::max(1, width()), ly * image.height() / std::max(1, height()));
    const int fh = auto_height();
    return image.pixel(lx * image.width() / std::max(1, width()), f * fh + ly * fh / std::max(1, height()));
}

// --- AnimatedLayer -----------------------------------------------------------------------------

bool AnimatedLayer::apply_param(const std::string& n, const std::string& v) {
    if (n == "frameheight") frame_h = parse_int(v);
    else if (n == "framewidth") frame_w = parse_int(v);
    else if (n == "speed") speed = parse_int(v, 200); // <= 0: see tick
    else if (n == "autoreplay") autoreplay = parse_int(v); // WTOI
    else if (n == "autoplay") autoplay = parse_bool(v);
    else if (n == "start") { if (parse_int(v) >= 0) start_frame = parse_int(v); } // setStartFrame: < 0 ignored
    else if (n == "end") { if (parse_int(v) >= 0) end_frame = parse_int(v); }
    // AnimatedLayer::onPaint with debug: the frame number written at the paint canvas's 0,0 (the window's top-left),
    // clipped to the layer, so shown only by a layer over that corner (Herbie's isn't)
    // realtime (setRealtime): Wasabi repaints each frame at once (cascadeRepaint) instead of at the next WM_PAINT;
    // ours presents every changed window in the tick that changed it, realtime or not
    else if (n == "realtime") return true;
    else if (n == "debug") return ignored(n, "its frame number is drawn at the window's top-left, clipped to the layer");
    else return Layer::apply_param(n, v);
    return true;
}

int AnimatedLayer::frame_count() const {
    if (!image) return 0;
    if (frame_h > 0) return std::max(1, image.height() / frame_h);
    if (frame_w > 0) return std::max(1, image.width() / frame_w);
    // Square-ish frames stacked vertically by default.
    const int fw = image.width();
    return fw > 0 ? std::max(1, image.height() / fw) : 1;
}

int AnimatedLayer::auto_width() const { return frame_w > 0 ? frame_w : image.width(); }
int AnimatedLayer::auto_height() const {
    if (frame_h > 0) return frame_h;
    if (frame_w > 0) return image.height();
    return image.width();
}

void AnimatedLayer::on_init() {
    // Like Wasabi: without frameheight/framewidth the frame is the object's XML size; the strip runs
    // horizontally when the bitmap is wider than that, else vertically.
    if (frame_w <= 0 && frame_h <= 0 && image && w_set && h_set && rw == 0 && rh == 0 && w > 0 && h > 0) {
        if (image.width() != w) frame_w = w;
        // as tall as the bitmap too: one frame of the object's size (onInit's frameHeight = h; ProtoType's 77x34
        // VolumeAnim, not a square 77x77 frame squeezed into it)
        else frame_h = h;
    }
    // only w (zechitoplayer's vis1, w="126.5"): frameWidth from it, and a strip wider than that runs horizontally
    else if (frame_w <= 0 && frame_h <= 0 && image && w_set && !h_set && rw == 0 && w > 0 && image.width() != w)
        frame_w = w;
    if (autoplay) {
        if (start_frame < 0) start_frame = 0; // onInit: setStartFrame(0) when unset, then play()
        playing = true;
        frame = start_frame; // AnimatedLayer::play: gotoFrame(startframe)
        next_tick = -1;
    }
}

void AnimatedLayer::paint(Surface& s, int a) {
    if (!image) return;
    const int n = frame_count();
    // getSourceOffsetX/Y: frame * size, 0 past the last frame; before the first (-1: a script's play() without a
    // start frame, until its first step) the source is above the strip: nothing drawn
    if (frame < 0) return;
    const int f = frame > n - 1 ? 0 : frame;
    RECT src;
    if (frame_w > 0 && frame_h <= 0) src = {f * frame_w, 0, (f + 1) * frame_w, image.height()};
    else {
        const int fh = auto_height();
        src = {0, f * fh, image.width(), (f + 1) * fh};
    }
    s.draw(image, src, m_rect, a);
}

// setTimer(TIMER_ANIM, speed) again (play, resume, setSpeed): from a timer callback scheduled at once (Engine::
// first_run_tick), else at the next tick() as from the time it runs.
void AnimatedLayer::restart_timer() {
    next_tick = -1;
    if (!m_engine || m_engine->dispatch_tick() < 0) return;
    const int d = std::max(speed, 0);
    if (d >= Engine::timer_max_delay_ms) return; // low precision: from the next tick() (AnimatedLayer::tick)
    const int k = (d / Engine::timer_resolution_ms) % Engine::timer_slices;
    // slice 0 set from a timer's callback: run again in that tick (runCurSlice's loop), stepping a frame at once
    // (Eeyore-toy1's setSpeed(0) + play() in onTargetReached)
    // (from a low precision timer's: that slice's next turn, Engine::slice0_after_dispatch)
    next_tick = k == 0 ? (m_engine->dispatch_low_res() ? m_engine->slice0_after_dispatch() : m_engine->dispatch_tick())
                       : m_engine->first_run_tick(m_engine->now(), k);
    last_run = -1;
    lost = 0;
}

bool AnimatedLayer::tick(double now) {
    // hidden too: Wasabi's timer runs from play() whatever the visibility (Manutd's EQ panel loop, autoplay at load,
    // shows the frame of the time since then)
    if (!playing) return false;
    // setTimer(TIMER_ANIM, speed) on the multiplexer (Engine::tick has the rules): the first run in the slice
    // speed / resolution after the next tick, then every speed / resolution ticks (at least one); a run late
    // by a whole period or more counts skips, and AnimatedLayer::timerCallback steps skipped + 1 frames.
    // A speed of 0 (Lou_Reed_-_The_Raven's beak: setSpeed(0.1)), or below (the test Winamp's guard runs it as 0): the
    // first run steps a frame; any later one is late by more than 0 ms, and lost / 0 makes MultiplexedTimer::lost
    // infinite: (int) of it is INT_MIN skips (x86), no frame stepped from then on.
    const int d = std::max(speed, 0);
    if (d >= Engine::timer_max_delay_ms) {
        // a low precision timer (TimerMultiplexer::addTimer: speed >= MAX_TIMER_DELAY): due speed ms after play(),
        // looked at every slices / LOW_RES_DIV ticks (runLowPrecisionTimers, as Engine::tick_at's script timers);
        // AquaNox_2's slideshow, a frame every 5 s (in the wheel, 5000 / 33 % 30 = 1: a frame every tick)
        const long long cur = m_engine->timer_tick_at(now);
        if (next_tick < 0) {
            next_tick = cur;
            next_ms = static_cast<long long>(now * 1000.0) + d;
            lost = 0;
            return false;
        }
        bool changed = false;
        for (long long n = std::max(next_tick + 1, cur - 100); n <= cur && playing; ++n) {
            if ((n % Engine::timer_slices) % (Engine::timer_slices / Engine::timer_low_res_div) != 0) continue;
            const long long now_ms = std::min(static_cast<long long>(now * 1000.0), static_cast<long long>(std::llround(double(n) * m_engine->tick_ms())));
            if (!(next_ms < now_ms)) continue;
            lost += float((now_ms - next_ms) / d); // (now - nexttick) / ms: whole periods
            const int skip = int(lost);
            lost -= float(skip);
            next_ms += static_cast<long long>(d) * (skip + 1);
            changed = step_frames(skip, n, true) || changed;
        }
        next_tick = cur;
        return changed;
    }
    const int k = (d / Engine::timer_resolution_ms) % Engine::timer_slices;
    const long long tick = m_engine->timer_tick_at(now);
    if (next_tick < 0) {
        next_tick = m_engine->first_run_tick(now, k);
        last_run = -1;
        lost = 0;
    }
    if (tick < next_tick) return false;
    next_tick = tick + (k == 0 ? 1 : k);
    const double t = double(tick) * m_engine->tick_ms(); // ms
    const double spent = last_run < 0 ? 0 : t - last_run;
    last_run = t;
    if (spent > d) lost = d == 0 ? std::numeric_limits<float>::infinity() : lost + float(int(std::floor(spent)) - d) / float(d);
    const int skipped = std::isinf(lost) ? INT_MIN : int(lost);
    if (!std::isinf(lost)) lost -= skipped;
    return step_frames(skipped, tick, false);
}

bool AnimatedLayer::step_frames(int skipped, long long tick, bool low_res) {
    const int n = frame_count();
    // getStartFrame / getEndFrame: unset (-1) 0 / the last, else as set, past the last frame too (-MfS3-'s clock at
    // 12: start = end = 60 of 60 frames, at frame 60 it stops there, drawn as frame 0)
    const int first = start_frame < 0 ? 0 : start_frame;
    const int last = end_frame < 0 ? n - 1 : end_frame;
    const int dir = first < last ? 1 : -1; // getDirection
    const int old = frame;
    Engine::DispatchTick in_tick(*m_engine, tick, low_res); // AnimatedLayer::timerCallback: its events run in the tick
    for (int i = 0; i < skipped + 1; ++i) {
        if (frame == last) {
            if (!autoreplay) {
                playing = false;
                fire("onstop");
                break;
            }
            frame = first; // no onFrame for the wrap
        } else {
            frame += dir;
            if (frame != old) fire("onframe", {Value::of_int(frame)});
        }
    }
    return frame != old;
}

// --- Button ------------------------------------------------------------------------------------

bool Button::apply_param(const std::string& n, const std::string& v) {
    if (n == "color") return true; // not a ButtonWnd / Button / ToggleButton parameter: ignored in Winamp too
    if (n == "image") image = load_bmp(this, image_id = v);
    else if (n == "hoverimage") hover = load_bmp(this, hover_id = v);
    else if (n == "downimage") down = load_bmp(this, down_id = v);
    else if (n == "activeimage") active = load_bmp(this, v);
    else if (n == "center_image") center_image = parse_int(v) != 0; // WTOI
    else if (n == "borders") rectrgn = borders = parse_int(v) != 0; // ButtonWnd::setBorders: setRectRgn(borders)
    else if (n == "autotoggle" && toggle) autotoggle = parse_int(v) != 0; // WTOI
    else if (n == "action") action = to_lower(v); // checked in on_init, once action_target is known
    else if (n == "param") param = v;
    else if (n == "action_target" || n == "cbtarget") return true; // read when clicked
    else if (n == "text") text = widen(v);
    else if (n == "cfgval") cfgval = parse_int(v, 1);
    else if (nstates_tag && n == "nstates") nstates = parse_int(v);
    else if (nstates_tag && n == "cfgvals") cfgvals = v;
    else if (nstates_tag && n == "autoelements") one_visual_state = !parse_bool(v, true);
    else if (n == "activated") activated = parse_bool(v);
    else return GuiObject::apply_param(n, v);
    if (n != "action" && n != "param") {
        if (m_parent) update_rect(m_parent->rect());
        invalidate();
    }
    return true;
}

// ButtonWnd's label: FontInfo's default face at DEFAULT_BUTTON_TEXT_SIZE, centred, in wasabi.button.text.
static void button_label_style(Text& style, Engine& e) {
    style.font = "Arial";
    style.font_size = 14;
    style.align = "center";
    style.valign = "center";
    style.color = e.skin().button_text();
}

int Button::auto_width() const {
    if (image || text.empty() || !m_engine) return image.width();
    // ButtonWnd::getWidth without a bitmap: "j<text>j" + 10 %, at least 8; the Win32 renderer's width has its 2 px
    // padding (Ebonite's Reset)
    Text style(m_engine, cls::Text, nullptr);
    button_label_style(style, *m_engine);
    return std::max((m_engine->measure_text(L"j" + text + L"j", style) + m_engine->wasabi_width_pad(style)) * 11 / 10, 8);
}

int Button::auto_height() const {
    if (image || text.empty() || !m_engine) return image.height();
    // ButtonWnd::getHeight without a bitmap: the text's height + 10 %, at least 4
    Text style(m_engine, cls::Text, nullptr);
    button_label_style(style, *m_engine);
    return std::max(m_engine->text_height(style) * 11 / 10, 4);
}

void Button::paint(Surface& s, int a) {
    // ButtonWnd::onPaint with borders: the paint set first, its pushed art only while held (an activated toggle keeps
    // the normal art)
    if (borders && m_rect.right - m_rect.left >= 4 && m_rect.bottom - m_rect.top >= 4) {
        const bool down_now = pressed && hovered;
        if (m_engine) draw_button_art(m_engine->skin(), s, m_rect, down_now, a, m_engine->own_art_fill());
        else default_button_art(nullptr, s, m_rect, down_now, a);
    }
    const BitmapRef* b = &image;
    if (pressed && hovered && down) b = &down;
    else if (activated && active) b = &active;
    else if (hovered && hover) b = &hover;
    // ButtonWnd::onPaint draws its text (centred, the skin's align ignored) over whatever it has, after the bitmap:
    // Cyborg_Amp's plain Button with no image, Ebonite's config tabs over image="blank"
    auto label = [&] {
        if (text.empty() || !m_engine || dynamic_cast<const WasabiButton*>(this)) return;
        Text style(m_engine, cls::Text, nullptr);
        button_label_style(style, *m_engine);
        if (m_engine->uses_freetype(style)) { // the FreeType renderer: centred in the button (Cyborg_Amp, Bubble_Tea)
            RECT tr{m_rect.left, m_rect.top, m_rect.right - 1, m_rect.bottom};
            if (pressed && hovered) OffsetRect(&tr, 1, 1);
            m_engine->draw_text(s, tr, text, style, a, 0);
            return;
        }
        // Win32: in a rect the text extent's height (getTextExtent: + 2), down half what the button has more (none
        // if less: Ebonite's 14 px tabs draw it in 16); textOutCentered: at that rect's top, 1 px down
        const int th = m_engine->text_height(style);
        const int top = m_rect.top + std::max(0, (height() - th) / 2) + 1;
        style.valign = "top";
        RECT tr{m_rect.left, top, m_rect.right, top + th};
        if (pressed && hovered) OffsetRect(&tr, 1, 1);
        m_engine->draw_text(s, tr, text, style, a, 0, true); // Win32 renderer's blit, as a skin Text
    };
    if (!*b) {
        label();
        return;
    }
    if (!center_image) {
        s.draw(*b, m_rect, a);
        label();
        return;
    }
    // ButtonWnd::onPaint with center_bitmap: every state at the normal image's size (getWidth/getHeight), centred,
    // 1 px right and down while pushed; what's outside the button is clipped
    const int iw = image ? image.width() : b->width(), ih = image ? image.height() : b->height();
    const int off = pressed && hovered ? 1 : 0;
    const int ix = m_rect.left + (width() - iw) / 2 + off, iy = m_rect.top + (height() - ih) / 2 + off;
    s.push_clip(m_rect);
    s.draw(*b, RECT{ix, iy, ix + iw, iy + ih}, a);
    s.pop_clip();
    label();
}

bool WasabiButton::apply_param(const std::string& n, const std::string& v) {
    return Button::apply_param(n == "label" ? std::string("text") : n, v);
}

void WasabiButton::paint(Surface& s, int a) {
    // ButtonWnd::onPaint with borders: the pushed art only while held (an activated toggle keeps the normal art)
    const RECT r = m_rect;
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
    const bool down_now = pressed && hovered;
    Button::paint(s, a); // the paint set (borders), then the image
    if (text.empty() || !m_engine) return;
    Text style(m_engine, cls::Text, nullptr);
    button_label_style(style, *m_engine);
    if (!m_engine->uses_freetype(style)) { // Win32 renderer (format 1.3+ skins): as Button's label (Danielle_Fishel_Double_Diamond_1_1's Switch)
        const int th = m_engine->text_height(style);
        const int top = r.top + std::max(0, int(r.bottom - r.top - th) / 2) + 1;
        style.valign = "top";
        RECT tr{r.left, top, r.right, top + th};
        if (down_now) OffsetRect(&tr, 1, 1);
        m_engine->draw_text(s, tr, text, style, a, 0, true);
        return;
    }
    // centred as Winamp shows it: (w - textw - 1) / 2 from the left (Nitrous_Audio_CTI's ADD / REM / SEL)
    RECT tr{r.left, r.top, r.right - 1, r.bottom};
    if (down_now) OffsetRect(&tr, 1, 1);
    m_engine->draw_text(s, tr, text, style, a, 0);
}

bool Button::hit(POINT p) const {
    if (!GuiObject::hit(p)) return false;
    if (rectrgn) return true;
    // Wasabi's ButtonWnd::checkState: hovered, its region is the hover image's, an empty one where hoverImage names
    // no bitmap (a SkinBitmap all the same): the next mouse move leaves it, the one after enters it again
    // (AquaNox_2's ttv.toggle, whose onEnterArea lights the plate under it: Winamp's two moves end outside). Set
    // as a move begins (check_state), so a click right after the move that entered it still reaches it.
    if (rgn_hover && !hover) return false;
    const BitmapRef& b = rgn_hover ? hover : image;
    if (!b) return true;
    const int lx = (p.x - m_rect.left) * b.width() / std::max(1, width());
    const int ly = (p.y - m_rect.top) * b.height() / std::max(1, height());
    return (b.pixel(lx, ly) >> 24) != 0;
}

void Button::check_state() { rgn_hover = hovered && !hover_id.empty(); }

bool Button::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b == MouseButton::left) {
        pressed = true;
        invalidate();
        if (action == "cb_prev" || action == "cb_next")
            for (ComponentBucket* cb : ComponentBucket::targets(*this)) cb->scroll_hold(action == "cb_next" ? 1 : -1);
    }
    return true;
}

void Button::on_mouse_up(POINT p, MouseButton b) {
    const bool was = pressed;
    pressed = false;
    invalidate();
    if (was && (action == "cb_prev" || action == "cb_next"))
        for (ComponentBucket* cb : ComponentBucket::targets(*this)) cb->scroll_hold(0);
    // Wasabi: GuiObjectWnd::onLeftButtonUp runs ClickWnd's first (onButtonUp: onLeftPush, the toggle, onToggle, the
    // action), then the script's onLeftButtonUp (TMNT's eqbt sets itself activated there: after the toggle)
    Ref<ScriptObject> keep(this);
    if (b == MouseButton::left && was && hit(p)) click();
    if (b == MouseButton::right && hit(p)) fire("onrightclick");
    if (alive()) GuiObject::on_mouse_up(p, b);
}

void Button::on_mouse_enter() {
    GuiObject::on_mouse_enter();
    invalidate();
}

void Button::on_mouse_leave() {
    GuiObject::on_mouse_leave();
    invalidate();
}

void Button::on_init() {
    if (nstates > 1) set_state(0);
    // Video's fullscreen, normal and double size (VID_FS, VID_1X, VID_2X): foobar2000 plays no video, so not
    // clickable (no hover or pressed image either): clicks go to what's under them
    if (action == "vid_fs" || action == "vid_1x" || action == "vid_2x") ghost = true;
    // AVS's fullscreen, previous / next preset (VIS_FS, VIS_Prev, VIS_Next) and its Random toggle (button and LED,
    // AVS's config item): the hosted vis element has no such interface, so not clickable either
    if (action == "vis_fs" || action == "vis_prev" || action == "vis_next" ||
        cfgattrib == "{0000000a-000c-0010-ff7b-01014263450c};random")
        ghost = true;
    // A cfgattrib= toggle reads its config item when made (Wasabi's onReloadConfig at init): Bio-Nid's "Enable
    // desktop alpha" button, in a frame content built after the start, is on from the start
    if (int v = 0; toggle && !cfgattrib.empty() && m_engine && m_engine->cfg_get(cfgattrib, v)) set_cfg_value(v);
    // With an action_target, Wasabi's Button sends any action to that object (its script's onAction), as ours.
    if (winamp_knows_action(action) && !is_supported_button_action(action) && get_param("action_target").empty() && !declined_action(action))
        unsupported_value("action", action);
}

// A color theme's reload re-applies image= etc., the state images' stem: an NStatesButton keeps its state's images,
// and its auto size from them (the stem, missing, sized it 0x0: Aria_of_the_Soul's Repeat after a theme switch)
void Button::reload_images() {
    GuiObject::reload_images();
    if (nstates <= 1) return;
    set_state(state);
    if (m_parent) update_rect(m_parent->rect());
}

void Button::set_state(int n) {
    if (nstates <= 1) return;
    state = n;
    activated = state != 0;
    if (!one_visual_state) {
        const std::string s = std::to_string(state);
        image = load_bmp(this, image_id + s);
        down = load_bmp(this, down_id + s);
        hover = load_bmp(this, hover_id + s);
        active = {};
    }
    cfgval = state_cfgval();
    invalidate();
}

int Button::state_cfgval() const {
    if (cfgvals.empty()) return state;
    const auto vals = split(cfgvals, ';');
    return state < int(vals.size()) ? parse_int(trim(vals[state])) : 0;
}

void Button::set_cfg_value(int v) {
    if (nstates <= 1) {
        if (activated != (v != 0)) {
            activated = v != 0;
            invalidate();
        }
        return;
    }
    if (!cfgvals.empty()) {
        const auto vals = split(cfgvals, ';');
        for (int i = 0; i < int(vals.size()); ++i)
            if (parse_int(trim(vals[i])) == v) {
                if (i != state) set_state(i);
                return;
            }
    } else if (v >= 0 && v < nstates && v != state) {
        set_state(v);
    }
}

void Button::click() {
    Ref<ScriptObject> keep(this);
    // Linked to a config item we don't have (e.g. crossfading) or can't change: the button stays as it is.
    const bool stays = (!cfgattrib.empty() && (!m_engine || !m_engine->cfg_known(cfgattrib) || cfgattrib == cfg_desktop_alpha)) ||
                       declined_feature(action) || (action == "toggle" && declined_feature(to_lower(param)));
    if (toggle && !stays && nstates > 1) {
        set_state((state + 1) % nstates);
        if (!cfgattrib.empty()) m_engine->cfg_set(cfgattrib, activated ? cfgval : 0);
        fire("ontoggle", {Value::of_bool(activated)});
        fire("onactivate", {Value::of_int(activated ? 1 : 0)});
    } else if (toggle && !stays) {
        // ToggleButton::autoToggle; onToggle and the config item get the state either way (NStatesTgButton
        // with several states cycles regardless).
        if (autotoggle) {
            activated = !activated;
            invalidate();
        }
        if (!cfgattrib.empty()) m_engine->cfg_set(cfgattrib, activated ? cfgval : 0);
        fire("ontoggle", {Value::of_bool(activated)});
        fire("onactivate", {Value::of_int(activated ? 1 : 0)});
    }
    fire("onleftclick");
    if (!alive()) return;
    if (action.rfind("cb_", 0) == 0) { // the component bucket's (CB_PREV/CB_NEXT scroll while held)
        if (action == "cb_prevpage" || action == "cb_nextpage")
            for (ComponentBucket* cb : ComponentBucket::targets(*this)) cb->scroll_page(action == "cb_nextpage" ? 1 : -1);
        return;
    }
    if (!action.empty() && m_engine) m_engine->run_action(*this, action, param);
}

// --- Slider ------------------------------------------------------------------------------------

bool Slider::apply_param(const std::string& n, const std::string& v) {
    // SliderWnd keeps its bitmaps as names (AutoSkinBitmap), loaded at their first use: a paint or a click, after the
    // whole skin is read, so with an id's last definition, not the one read when its static layout was built
    // (PowerPak_007_Deluxe's horizontal windows show the vertical ones' later turned thumbs, as in Winamp).
    auto load = [&](const std::string& id) { return m_engine ? m_engine->skin().bitmap(id) : BitmapRef(); };
    if (n == "thumb") {
        thumb = load(v);
        no_thumb_name = v.empty();
    }
    else if (n == "downthumb") thumb_down = load(v);
    else if (n == "hoverthumb") thumb_hover = load(v);
    else if (n == "barleft") bar_left = load(v);
    else if (n == "barmiddle") bar_middle = load(v);
    else if (n == "barright") bar_right = load(v);
    else if (n == "orientation") vertical = !v.empty() && (v[0] == 'v' || v[0] == 'V');
    else if (n == "low" || n == "high") {
        if (n == "low") low = parse_int(v);
        else high = parse_int(v, 255);
        // PSliderWnd::setXuiParam: a limit reloads the config item (no event), so a script's onScriptLoaded reads its
        // value (Winamp_Modern's notification times); cfgattrib= given after the limits waits for the poll
        if (!cfgattrib.empty()) sync_from_player();
    }
    else if (n == "action") {
        action = to_lower(v);
        // Wasabi's PSliderWnd factory knows these five, as here; any other action makes a plain slider there too
        // SPanBar keeps PSliderWnd's 0..255 limits and holds pan + 127 (hot position 127).
        if (action == "pan") { low = 0; high = 255; }
        // SEQBand / SEQPreamp keep SliderWnd's orientation (horizontal unless orientation="v"): Radiohead's
        // orientation="h" bands come before action= and stay horizontal (their 11 px knobs stretched to 12).
        if (action == "eq_band" || action == "eq_preamp") { low = -127; high = 127; }
    } else if (n == "param") param = v;
    else if (n == "hotpos") { has_hot = true; hot_pos = parse_int(v); }
    else if (n == "hotrange") hot_range = parse_int(v, -1);
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

int Slider::snap_hot(int pos) const {
    int hot = hot_pos;
    bool on = has_hot;
    // SEQBand / SEQPreamp: hot position 0, none while Shift is held.
    if (action == "eq_band" || action == "eq_preamp") {
        on = GetKeyState(VK_SHIFT) >= 0;
        hot = 0;
    }
    if (!on) return pos;
    int c = hot_range;
    if (c == -1) {
        const int a = std::max(1, vertical ? height() : width());
        c = int(a * 0.075) * std::abs(high - low) / a;
    }
    return pos > hot - c && pos < hot + c ? hot : pos;
}

RECT Slider::thumb_rect() const {
    // no thumb name: SliderWnd::thumbWidth/thumbHeight's DEFAULT_THUMBWIDTH/HEIGHT (16); a name that doesn't load:
    // SkinBitmap's "bitmap not found" image (64x64, not drawn: Winamp's art), Bingo!'s HiddenVolume
    const int tw = thumb ? thumb.width() : no_thumb_name ? 16 : 64, th = thumb ? thumb.height() : no_thumb_name ? 16 : 64;
    int range = std::max(1, high - low);
    int pos = std::clamp(position - low, 0, range);
    if (action == "seek") { // SSeeker: limits 0..65535
        range = 65535;
        pos = std::clamp(seek_fine >= 0 ? seek_fine : position * 256, 0, range);
    }
    // As Wasabi's slider: the travel rounds down; across, the thumb is centred and stretched over the
    // rest ((size - thumb) / 2 off each side, so an odd difference makes it 1 px taller/wider).
    if (vertical) {
        const int span = std::max(0, height() - th);
        const int ty = m_rect.top + (range - pos) * span / range;
        const int m = (width() - tw) / 2; // negative: a thumb wider than the slider overflows both sides (clipped)
        return {m_rect.left + m, ty, m_rect.right - m, ty + th};
    }
    const int span = std::max(0, width() - tw);
    const int tx = m_rect.left + pos * span / range;
    const int m = (height() - th) / 2;
    return {tx, m_rect.top + m, tx + tw, m_rect.bottom - m};
}

int Slider::pos_from_point(POINT p) const {
    const int tw = thumb ? thumb.width() : no_thumb_name ? 16 : 64, th = thumb ? thumb.height() : no_thumb_name ? 16 : 64;
    if (action != "seek") {
        // SliderWnd::onMouseMove: pos = (p * length) / w in whole steps (rounded down) from the left / top, the point
        // less the grab offset; getSliderPosition: low + pos, a vertical one high - pos (X-Theme's volume click: 123).
        // w not clamped there: a thumb bigger than the slider makes it negative, a click the low end (Bingo!'s 3 px
        // wide HiddenVolume: volume 0); 0 only kept from dividing
        const int length = high - low;
        int w = vertical ? height() - th : width() - tw;
        if (w == 0) w = 1;
        const int q = vertical ? p.y - m_rect.top - drag_offset : p.x - m_rect.left - drag_offset;
        const int pos = std::clamp(int(int64_t(q) * length / w), std::min(0, length), std::max(0, length));
        return vertical ? high - pos : low + pos;
    }
    double f;
    if (vertical) {
        const int span = std::max(1, height() - th);
        f = 1.0 - double(p.y - m_rect.top - drag_offset) / span;
    } else {
        const int span = std::max(1, width() - tw);
        f = double(p.x - m_rect.left - drag_offset) / span;
    }
    f = std::clamp(f, 0.0, 1.0);
    return low + int(std::lround(f * (high - low)));
}

void Slider::paint(Surface& s, int a) {
    if (bar_middle) s.draw(bar_middle, m_rect, a);
    if (bar_left) {
        const RECT r = vertical ? RECT{m_rect.left, m_rect.bottom - bar_left.height(), m_rect.right, m_rect.bottom}
                                : RECT{m_rect.left, m_rect.top, m_rect.left + bar_left.width(), m_rect.bottom};
        s.draw(bar_left, r, a);
    }
    if (bar_right) {
        const RECT r = vertical ? RECT{m_rect.left, m_rect.top, m_rect.right, m_rect.top + bar_right.height()}
                                : RECT{m_rect.right - bar_right.width(), m_rect.top, m_rect.right, m_rect.bottom};
        s.draw(bar_right, r, a);
    }
    const BitmapRef* t = &thumb;
    if (dragging && thumb_down) t = &thumb_down;
    else if (hovered && thumb_hover) t = &thumb_hover;
    if (*t) s.draw(*t, thumb_rect(), a);
    // Wasabi's SliderWnd::onPaint without a thumb name: a red box (fillRect RGB(255,0,0)), clipped to the
    // slider. A skin <Slider> gets no default thumb (PSliderWnd: setNoDefaultBackground). Moonkore's configure.
    // GDI leaves alpha 0: under desktop alpha the red adds to what's behind the window (CELL V3's EQ sCrossfade).
    else if (no_thumb_name) {
        const RECT r = intersect(thumb_rect(), m_rect);
        const Layout* l = layout();
        if (l && l->desktop_alpha_on()) s.fill_gdi(r, RGB(255, 0, 0));
        else s.fill(r, 0xFFFF0000u);
    }
}

void Slider::set_position(int pos, bool from_user, bool snap, bool always) {
    pos = std::clamp(pos, std::min(low, high), std::max(low, high));
    if (pos == position && !always) return;
    position = pos;
    seek_fine = -1;
    invalidate();
    fire("onsetposition", {Value::of_int(pos)});
    if (!from_user || !m_engine) return;
    if (!cfgattrib.empty()) {
        m_engine->cfg_set(cfgattrib, pos);
        return;
    }
    Host& host = m_engine->host();
    if (action == "volume" || action == "pan") m_engine->song_text_shown();
    if (action == "volume") host.set_volume(pos);
    else if (action == "pan") {
        // As the classic sliders: near the center snaps to it (Shift: no snap).
        if (snap && GetKeyState(VK_SHIFT) >= 0 && std::abs(pos - 127) * 100 < host.balance_snap() * 127) {
            pos = position = 127;
            invalidate();
        }
        host.set_balance(std::clamp(pos - 127, -127, 127));
    }
    else if (action == "eq_preamp" || (action == "eq_band" && to_lower(param) == "preamp")) host.set_eq_preamp(pos);
    else if (action == "eq_band") host.set_eq_band(parse_int(param, 1) - 1, pos);
}

// SVolBar / SPanBar / SEQPreamp::onInit take the player's value (before the group starts its scripts, which
// may read getPosition in onScriptLoaded).
void Slider::on_init() {
    GuiObject::on_init();
    if (cfgattrib.empty() && (action == "volume" || action == "pan" || action == "eq_preamp" ||
                              (action == "eq_band" && to_lower(param) == "preamp")))
        sync_from_player();
}

void Slider::sync_from_player() {
    if (!m_engine || (action.empty() && cfgattrib.empty())) return;
    if (dragging) return; // as Wasabi (getSeekStatus): the player doesn't move a held thumb
    Host& host = m_engine->host();
    int v = position;
    bool posted = false; // SSeeker / SVolBar / SPanBar report player changes with onPostedPosition
    if (!cfgattrib.empty()) {
        if (!m_engine->cfg_get(cfgattrib, v)) return;
    } else if (action == "volume" || action == "pan") {
        v = action == "volume" ? host.volume() : host.balance() + 127;
        // SVolBar / SPanBar::corecb_onVolumeChange: every change of the player's value is posted, also one the slider
        // made itself and already shows (gen_ff's IPC_CB_MISC_VOLUME, after the click: Bingo!'s HiddenVolume
        // animation goes to its volume's frame)
        if (v != seen_player) {
            seen_player = v;
            posted = true;
        }
    } else if (action == "seek") {
        // As Winamp's seeker: hidden while there's nothing to seek (stopped, or no length).
        const int len = host.length_ms();
        const bool seekable = host.play_status() != 0 && len > 0 && host.position_ms() >= 0;
        if (seekable != visible) set_visible(seekable);
        if (!seekable) return;
        // sseeker.cpp: (int)(((double)playpos / (double)len) * 65535.f), scripts see it / 256
        const int fine = int(double(host.position_ms()) / double(len) * 65535.f);
        if (fine != seek_fine) {
            // redrawn only when the thumb moves (its rect is all a seeker's look takes from the position): every
            // tick's step otherwise redrew the whole window, a core's worth for Bento's 1536x918 one while playing
            const RECT before = thumb_rect();
            seek_fine = fine;
            const RECT after = thumb_rect();
            if (!EqualRect(&before, &after)) invalidate_area();
            posted = true;
        }
        v = fine / 256;
    } else if (action == "eq_preamp" || (action == "eq_band" && to_lower(param) == "preamp")) v = host.eq_preamp(); // as Wasabi
    else if (action == "eq_band") v = host.eq_band(parse_int(param, 1) - 1);
    else return;
    // clamped first (SliderWnd::setPosition): a value past the slider's limits (Scare-amp's pan slider, high="100")
    // is no change on every poll
    v = std::clamp(v, std::min(low, high), std::max(low, high));
    if (v != position) {
        position = v;
        if (action != "seek") invalidate(); // a seeker's thumb follows seek_fine (above)
        posted = posted || action == "volume" || action == "pan";
    }
    if (posted && cfgattrib.empty()) fire("onpostedposition", {Value::of_int(position)});
}

bool Slider::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b != MouseButton::left) return true;
    // Linked to a config item we don't have (e.g. crossfade time): the thumb stays put.
    if (!cfgattrib.empty() && (!m_engine || !m_engine->cfg_known(cfgattrib))) return true;
    // SliderWnd::onLeftButtonDown's grab offset: a vertical one's always thumbHeight / 2 - 2 (its test commented
    // out); across, from the thumb's left - 1, unless that's outside it (thumbWidth / 2 - 2)
    const RECT t = thumb_rect();
    if (vertical) drag_offset = (t.bottom - t.top) / 2 - 2;
    else {
        drag_offset = p.x - t.left - 1;
        if (drag_offset < 0 || drag_offset > t.right - t.left) drag_offset = (t.right - t.left) / 2 - 2;
    }
    dragging = true;
    set_position(snap_hot(pos_from_point(p)), action != "seek", true, true);
    return true;
}

void Slider::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    if (dragging) {
        set_position(snap_hot(pos_from_point(p)), action != "seek", true, true);
        fire("onpostedposition", {Value::of_int(position)});
    }
}

void Slider::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    if (!dragging) return;
    dragging = false;
    if (action == "seek" && m_engine) {
        const int len = m_engine->host().length_ms();
        if (len > 0) m_engine->seek(int(int64_t(position) * len / 255));
    }
    fire("onsetfinalposition", {Value::of_int(position)});
    invalidate();
}

void Slider::on_mouse_enter() {
    GuiObject::on_mouse_enter();
    invalidate();
}

void Slider::on_mouse_leave() {
    GuiObject::on_mouse_leave();
    invalidate();
}

// --- Status / Grid / Placeholder ---------------------------------------------------------------

bool Status::apply_param(const std::string& n, const std::string& v) {
    if (n == "playbitmap") playing = load_bmp(this, v);
    else if (n == "pausebitmap") paused = load_bmp(this, v);
    else if (n == "stopbitmap") stopped = load_bmp(this, v);
    else return GuiObject::apply_param(n, v);
    return true;
}

void Status::paint(Surface& s, int a) {
    const int st = m_engine ? m_engine->host().play_status() : 0;
    const BitmapRef& b = st == 1 ? playing : st == -1 ? paused : stopped;
    // SStatus::onPaint: stretchToRect, alpha 255 (only the bitmap's own): neither its alpha="" nor its parents'
    // take effect
    (void)a;
    if (b) s.draw(b, m_rect, 255);
}

bool Grid::apply_param(const std::string& n, const std::string& v) {
    if (n == "tile") return true; // Wasabi's Grid reads only its nine images
    static const char* names[9] = {"topleft", "top", "topright", "left", "middle", "right", "bottomleft", "bottom", "bottomright"};
    for (int i = 0; i < 9; ++i) {
        if (n == names[i]) {
            parts[i] = load_bmp(this, v);
            invalidate();
            return true;
        }
    }
    if (n == "orientation") {
        orient = iequals(v, "left") ? o_left : iequals(v, "top") ? o_top : iequals(v, "right") ? o_right
                 : iequals(v, "bottom") ? o_bottom : o_none;
        invalidate();
        return true;
    }
    return GuiObject::apply_param(n, v);
}

// Nine parts (top-left .. bottom-right) over r as Wasabi's Grid (xuigrid.cpp): every part stretched into its cell, each cell sized from that part's own
// bitmap (the corners' heights at the bottom are the bottom edge's, as Wasabi takes them).
void paint_grid(Surface& s, const RECT& r, const BitmapRef* parts, int a) {
    auto w = [&](int i) { return parts[i] ? parts[i].width() : 0; };
    auto h = [&](int i) { return parts[i] ? parts[i].height() : 0; };
    enum { TL, T, TR, L, M, R, BL, B, BR };
    const int bl_h = parts[BL] ? h(B) : 0, br_h = parts[BR] ? h(B) : 0;
    const RECT cells[9] = {
        {r.left, r.top, r.left + w(TL), r.top + h(TL)},
        {r.left + w(TL), r.top, r.right - w(TR), r.top + h(T)},
        {r.right - w(TR), r.top, r.right, r.top + h(TR)},
        {r.left, r.top + h(TL), r.left + w(L), r.bottom - bl_h},
        {r.left + w(L), r.top + h(T), r.right - w(R), r.bottom - h(B)},
        {r.right - w(R), r.top + h(T), r.right, r.bottom - br_h},
        {r.left, r.bottom - bl_h, r.left + w(BL), r.bottom},
        {r.left + w(BL), r.bottom - h(B), r.right - w(BR), r.bottom},
        {r.right - w(BR), r.bottom - br_h, r.right, r.bottom},
    };
    for (int i = 0; i < 9; ++i)
        if (parts[i] && cells[i].right > cells[i].left && cells[i].bottom > cells[i].top) s.draw(parts[i], cells[i], a);
}
void default_button_art(const SkinData* skin, Surface& s, const RECT& r, bool down, int a) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    // Our colors (the system skin's wsz.button[.pressed].*), through the theme's "Buttons" group.
    const SkinData* src = skin ? skin : SkinData::system();
    const std::string set = down ? "wsz.button.pressed." : "wsz.button.";
    auto get = [&](const char* id) {
        COLORREF c = RGB(0, 0, 0);
        if (src) src->color(set + id, c);
        return c;
    };
    const COLORREF light = get("light"), shadow = get("shadow"), corner = get("corner");
    const COLORREF face = get("face"), face_r = get("face.right"), face_b = get("face.bottom");
    auto fill = [&](COLORREF c, int alpha = 255) {
        if (skin) c = skin->filter_color(c, "buttons");
        return premul(uint8_t(alpha * a / 255), GetRValue(c), GetGValue(c), GetBValue(c));
    };
    auto px = [&](int x, int y, uint32_t c) { s.fill(RECT{x, y, x + 1, y + 1}, c); };
    const uint32_t ring = premul(uint8_t(0x59 * a / 255), 0, 0, 0), black = premul(uint8_t(a), 0, 0, 0);
    s.fill(RECT{r.left, r.top, r.right, r.top + 1}, ring);
    s.fill(RECT{r.left, r.top + 1, r.left + 1, r.bottom}, ring);
    s.fill(RECT{r.right - 1, r.top + 1, r.right, r.bottom}, ring);
    s.fill(RECT{r.left + 1, r.bottom - 1, r.right - 1, r.bottom}, ring);
    const RECT o{r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}; // black outline
    if (o.right - o.left < 2 || o.bottom - o.top < 2) return;
    s.fill(o, black);
    const RECT f{o.left + 1, o.top + 1, o.right - 1, o.bottom - 1}; // bevel and face
    const int fw = f.right - f.left, fh = f.bottom - f.top;
    // the face: face at its top left, falling to face.right across and face.bottom down
    auto chan = [&](BYTE (*c)(COLORREF), int x, int y) {
        return std::clamp(int(c(face)) - (int(c(face)) - int(c(face_r))) * (x - 1) / std::max(fw - 3, 1) -
                              (int(c(face)) - int(c(face_b))) * (y - 1) / std::max(fh - 3, 1), 0, 255);
    };
    auto r_ = [](COLORREF c) { return GetRValue(c); };
    auto g_ = [](COLORREF c) { return GetGValue(c); };
    auto b_ = [](COLORREF c) { return GetBValue(c); };
    for (int y = 0; y < fh; ++y)
        for (int x = 0; x < fw; ++x) {
            COLORREF c = 0;
            if (y == fh - 1 || x == fw - 1) c = (y == 0 || x == 0) && fw > 1 && fh > 1 ? corner : shadow; // dark bottom / right
            else if (y == 0 || x == 0) c = light;                                                          // light top / left
            else c = RGB(chan(r_, x, y), chan(g_, x, y), chan(b_, x, y));
            px(f.left + x, f.top + y, fill(c));
        }
}

void draw_button_art(const SkinData& skin, Surface& s, const RECT& r, bool down, int a, uint32_t standin_fill) {
    // Wasabi's button paint sets (paintset.cpp) use wasabi.button[.pressed].middle, which studio.button.middle
    // aliases; a skin with only .center gets Winamp's own middle there, for which the skin's .center stands in.
    static const char* const wasabi[9] = {"top.left", "top", "top.right", "left", "middle", "right", "bottom.left", "bottom", "bottom.right"};
    static const char* const studio[9] = {"upperLeft", "top", "upperRight", "left", "middle", "right", "lowerLeft", "bottom", "lowerRight"};
    BitmapRef p[9];
    auto load = [&](const char* prefix, const char* const* names) {
        for (int i = 0; i < 9; ++i) {
            p[i] = down ? skin.bitmap(std::string(prefix) + "pressed." + names[i]) : BitmapRef{};
            if (!p[i]) p[i] = skin.bitmap(std::string(prefix) + names[i]);
        }
        if (!p[4] && names == wasabi) {
            if (down) p[4] = skin.bitmap(std::string(prefix) + "pressed.center");
            if (!p[4]) p[4] = skin.bitmap(std::string(prefix) + "center");
        }
        return bool(p[4]);
    };
    if (!load("wasabi.button.", wasabi) && !load("studio.button.", studio)) {
        if (standin_fill) return s.fill(r, standin_fill);
        return default_button_art(&skin, s, r, down, a);
    }
    auto wd = [&](int i) { return p[i] ? p[i].width() : 0; };
    auto ht = [&](int i) { return p[i] ? p[i].height() : 0; };
    // PaintSetButtonUp / Down::render: every piece at its own size (not stretched to its row's or column's widest:
    // the skins' studio.button art has a 17 px top left over a 12 px left and a 16 px bottom left); the top row as
    // tall as the top left, the middle between the top left's and the top right's widths, drawn in this order.
    enum { TL, T, TR, L, M, R, BL, B, BR };
    const RECT cells[9] = {
        {r.left, r.top, r.left + wd(TL), r.top + ht(TL)},
        {r.left + wd(TL), r.top, r.right - wd(TR), r.top + ht(TL)},
        {r.right - wd(TR), r.top, r.right, r.top + ht(TL)},
        {r.left, r.top + ht(TL), r.left + wd(L), r.bottom - ht(BL)},
        {r.left + wd(TL), r.top + ht(TL), r.right - wd(TR), r.bottom - ht(BL)},
        {r.right - wd(R), r.top + ht(TR), r.right, r.bottom - ht(BR)},
        {r.left, r.bottom - ht(BL), r.left + wd(BL), r.bottom},
        {r.left + wd(BL), r.bottom - ht(B), r.right - wd(BR), r.bottom},
        {r.right - wd(BR), r.bottom - ht(BR), r.right, r.bottom}};
    for (int i = 0; i < 9; ++i)
        if (p[i] && cells[i].right > cells[i].left && cells[i].bottom > cells[i].top) s.draw(p[i], cells[i], a);
}

void Grid::paint(Surface& s, int a) {
    const RECT r = progress_rect();
    m_shown_rect = r;
    paint_grid(s, r, parts, a);
}

bool Grid::tick() {
    if (!progress || !is_visible()) return false;
    const RECT r = progress_rect();
    return !EqualRect(&r, &m_shown_rect);
}

RECT Grid::progress_rect() const {
    RECT r = m_rect;
    if (progress && m_engine) {
        const int len = m_engine->host().length_ms();
        const double f = len > 0 ? std::clamp(double(m_engine->host().position_ms()) / len, 0.0, 1.0) : 0.0;
        const int h = int((r.bottom - r.top) * f), w = int((r.right - r.left) * f);
        switch (orient) {
        case o_left: r.left = r.right - w; break;
        case o_top: r.top = r.bottom - h; break;
        case o_right: r.right = r.left + w; break;
        case o_bottom: r.bottom = r.top + h; break;
        default: break;
        }
    }
    return r;
}

bool OldTitleBar::apply_param(const std::string& n, const std::string& v) {
    if (n == "title") { // Title::setTitle: in capitals
        title = widen(v);
        for (auto& c : title) c = wchar_t(std::towupper(c));
        invalidate();
        return true;
    }
    if (n == "streaks") {
        streaks = parse_int(v) != 0;
        invalidate();
        return true;
    }
    // border=: the outline Winamp gives a TrueType title font; our stand-in draws as its bitmap one, without
    if (n == "border") return true;
    if (n == "maximize") { // a double click maximizes the layout
        if (parse_int(v) != 0) unsupported_value(n, v);
        return true;
    }
    return GuiObject::apply_param(n, v);
}

void OldTitleBar::paint(Surface& s, int a) {
    if (!m_engine) return;
    const RECT r = m_rect;
    const int h = (r.bottom - r.top) - 2; // VERTPAD
    Text style(m_engine, cls::Text, nullptr);
    style.font = "studio.component.title";
    style.font_size = std::max(1, h);
    style.color = RGB(255, 255, 255);
    m_engine->skin().color("wasabi.component.title.foreground", style.color);
    style.valign = "top";
    const int tw = title.empty() ? 0 : m_engine->measure_text(title, style);
    const int w = ((r.right - r.left) - (tw + 8)) / 2; // TITLE_PADDING 4 each side
    const int x = r.left + w + 4, y = r.top + 1;
    if (!title.empty() && h > 0) m_engine->draw_text(s, RECT{x, y, x + tw, y + h}, title, style, a, 0);
    if (!streaks) return;
    // PaintSetTitleStreak::render: the left piece, the right piece, the middle stretched between, centred on the
    // left piece's height
    const BitmapRef left = load_bmp(this, "wasabi.titlebar.left.active"), mid = load_bmp(this, "wasabi.titlebar.center.active"),
                    right = load_bmp(this, "wasabi.titlebar.right.active");
    if (!left) return;
    auto streak = [&](RECT pr) {
        const int bh = left.height(), top = pr.top + ((pr.bottom - pr.top) - bh) / 2;
        const RECT lr{pr.left, top, pr.left + left.width(), top + bh};
        if (lr.right <= lr.left) return;
        s.draw(left, lr, a);
        const RECT rr{pr.right - (right ? right.width() : 0), top, pr.right, top + bh};
        if (rr.right <= rr.left) return;
        s.draw(right, rr, a);
        const RECT cr{lr.right, top, rr.left, top + bh};
        if (cr.right <= cr.left || !mid) return;
        s.draw(mid, cr, a);
    };
    streak(RECT{r.left, r.top, r.left + w, r.bottom});
    streak(RECT{r.right - w, r.top, r.right, r.bottom});
}

RECT Placeholder::link_rect() const {
    const std::wstring url = widen(get_param("url"));
    if (class_id() != cls::Browser || !m_engine || url.empty() || width() <= 8 || height() <= 0) return {};
    Text style(m_engine, cls::Text, nullptr);
    style.font = "Arial";
    style.font_size = 13;
    const int tw = std::min<int>(m_engine->measure_text(url, style), width() - 8);
    const int th = 15, x0 = (m_rect.left + m_rect.right - tw) / 2, y0 = (m_rect.top + m_rect.bottom - th) / 2;
    return {x0, y0, x0 + tw, y0 + th};
}

bool Placeholder::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    const RECT link = link_rect();
    if (class_id() == cls::Browser && b == MouseButton::left && m_engine && PtInRect(&link, p)) {
        m_engine->host().navigate_url(widen(get_param("url")));
        return true;
    }
    return false;
}

void Placeholder::paint(Surface& s, int a) {
    if (class_id() == cls::Browser && m_engine) {
        // No embedded browser: the page's address as a link that opens in the default browser.
        const std::wstring url = widen(get_param("url"));
        const RECT link = link_rect();
        if (url.empty() || IsRectEmpty(&link)) return;
        // Dark or light underneath: pick a readable link blue.
        const int cx = std::clamp<int>((m_rect.left + m_rect.right) / 2, 0, s.width() - 1);
        const int cy = std::clamp<int>((m_rect.top + m_rect.bottom) / 2, 0, s.height() - 1);
        const uint32_t bg = s.width() > 0 && s.height() > 0 ? s.at(cx, cy) : 0;
        const int lum = (((bg >> 16) & 0xFF) * 3 + ((bg >> 8) & 0xFF) * 6 + (bg & 0xFF)) / 10;
        const bool dark = (bg >> 24) < 128 || lum < 110;
        Text style(m_engine, cls::Text, nullptr);
        style.font = "Arial";
        style.font_size = 13;
        style.color = RGB(0, 0, 0);
        m_engine->skin().color(dark ? "wsz.link.light" : "wsz.link.dark", style.color); // ours, the system skin's
        // centred; one too long for the box from its start (ours: the address's beginning is what tells it apart)
        style.align = m_engine->measure_text(url, style) > int(m_rect.right - m_rect.left) - 8 ? "left" : "center";
        style.valign = "center";
        m_engine->draw_text(s, RECT{m_rect.left + 4, link.top, m_rect.right - 4, link.bottom}, url, style, a, 0);
        s.fill(RECT{link.left, link.bottom - 1, link.right, link.bottom}, premul(uint8_t(a), GetRValue(style.color), GetGValue(style.color), GetBValue(style.color)));
        return;
    }
    if (class_id() != cls::LayoutStatus || !m_engine) return;
    // Winamp's status bar (its wasabi.statusbar group) is a grid of the skin's wasabi.objectframe.* parts, between
    // the command button bars (StatusBar::onResize).
    RECT r = m_rect;
    const auto [bl, br] = m_engine->host().status_button_widths(*this);
    r.left += bl;
    r.right -= br;
    if (r.right <= r.left) return;
    {
        static const char* const names[9] = {"top.left", "top", "top.right", "left", "center", "right", "bottom.left", "bottom", "bottom.right"};
        BitmapRef parts[9];
        for (int i = 0; i < 9; ++i) parts[i] = m_engine->skin().bitmap(std::string("wasabi.objectframe.") + names[i]);
        if (parts[4]) {
            paint_grid(s, r, parts, a);
            return;
        }
    }
    // The skin has none (Winamp then used its own files): the skin's frame texture instead.
    for (const char* tex : {"wasabi.frame.basetexture", "component.basetexture", "wasabi.list.background"}) {
        if (!m_engine->skin().defines_bitmap(tex)) continue; // the skin's own art only
        if (BitmapRef b = m_engine->skin().bitmap(tex)) {
            s.tile(b, r, a);
            return;
        }
    }
    s.fill(r, premul(uint8_t(a), 64, 64, 64));
}

// --- Rect --------------------------------------------------------------------------------------

bool RectObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "color") {
        m_color_id = v;
        m_engine->skin().color(v, m_color);
    } else if (n == "gammagroup") m_gammagroup = v;
    else if (n == "filled") m_filled = parse_int(v) != 0;
    else if (n == "thickness") m_thickness = std::max(1, parse_int(v, 1));
    else if (n == "edges") {
        const std::string e = to_lower(v);
        m_edges = (e.find("left") != std::string::npos ? 1 : 0) | (e.find("right") != std::string::npos ? 2 : 0) |
                  (e.find("top") != std::string::npos ? 4 : 0) | (e.find("bottom") != std::string::npos ? 8 : 0);
    } else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

COLORREF RectObject::color() const {
    if (!m_engine) return m_color;
    const SkinData& skin = m_engine->skin();
    COLORREF c = m_color;
    if (!m_color_id.empty() && skin.themed_color(m_color_id, c, m_gammagroup)) return c;
    return skin.filter_color(m_color, m_gammagroup);
}

void RectObject::paint(Surface& s, int a) {
    // ScriptRect::onPaint: Canvas::fillRectAlpha, which replaces the alpha below (Surface::fill_rect_alpha)
    const RECT& r = m_rect;
    const COLORREF col = color();
    if (m_filled) {
        s.fill_rect_alpha(r, col, a);
        return;
    }
    const int t = m_thickness;
    if (m_edges & 4) s.fill_rect_alpha(RECT{r.left, r.top, r.right, r.top + t}, col, a);
    if (m_edges & 8) s.fill_rect_alpha(RECT{r.left, r.bottom - t, r.right, r.bottom}, col, a);
    if (m_edges & 2) s.fill_rect_alpha(RECT{r.right - t, r.top + 1, r.right, r.bottom - 1}, col, a);
    if (m_edges & 1) s.fill_rect_alpha(RECT{r.left, r.top, r.left + t, r.bottom}, col, a);
}

// --- Gradient ----------------------------------------------------------------------------------

bool GradientObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "gradient_x1") m_x1 = float(atof(v.c_str()));
    else if (n == "gradient_y1") m_y1 = float(atof(v.c_str()));
    else if (n == "gradient_x2") m_x2 = float(atof(v.c_str()));
    else if (n == "gradient_y2") m_y2 = float(atof(v.c_str()));
    else if (n == "gammagroup") m_gammagroup = v;
    else if (n == "points") m_points = parse_gradient_points(v);
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

void GradientObject::paint(Surface& s, int a) {
    // GradientWnd::onPaint: Gradient::renderGradient into a buffer of its size, blitted with the painting alpha
    const RECT& r = m_rect;
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    std::vector<GradientPoint> pts = m_points;
    std::stable_sort(pts.begin(), pts.end(), [](const GradientPoint& p, const GradientPoint& q) { return p.pos < q.pos; });
    // the points' colors through the color theme (FilteredColor, the gradient's gammagroup)
    for (GradientPoint& p : pts) {
        const COLORREF f = m_engine->skin().filter_color(RGB((p.argb >> 16) & 0xff, (p.argb >> 8) & 0xff, p.argb & 0xff), m_gammagroup);
        p.argb = (p.argb & 0xff000000u) | (uint32_t(GetRValue(f)) << 16) | (uint32_t(GetGValue(f)) << 8) | GetBValue(f);
    }
    // GradientWnd has no mode= (always linear)
    const std::vector<uint32_t> bits = render_gradient(w, h, pts, m_x1, m_y1, m_x2, m_y2, "linear", false);
    Surface buf;
    buf.resize(w, h);
    std::copy(bits.begin(), bits.end(), buf.data());
    s.blend(buf, r.left, r.top, a);
}

// --- EqVis -------------------------------------------------------------------------------------

bool EqVis::apply_param(const std::string& n, const std::string& v) {
    if (n == "colortop") m_engine->skin().color(v, m_top);
    else if (n == "colormiddle") m_engine->skin().color(v, m_middle);
    else if (n == "colorbottom") m_engine->skin().color(v, m_bottom);
    else if (n == "colorpreamp") m_engine->skin().color(v, m_preamp);
    else if (n == "gamma") return GuiObject::apply_param("alpha", v); // SEQVis: the old name of alpha
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

std::array<int, 11> EqVis::values() const {
    std::array<int, 11> v{};
    Host& host = m_engine->host();
    for (int b = 0; b < 10; ++b) v[size_t(b)] = host.eq_band(b);
    v[10] = host.eq_preamp();
    return v;
}

bool ImagesSlider::apply_param(const std::string& n, const std::string& v) {
    if (n == "images") m_bitmap = m_engine ? m_engine->skin().bitmap(v) : BitmapRef{};
    else if (n == "imagesspacing") m_spacing = parse_int(v);
    else if (n == "source") {
        const std::string s = to_lower(trim(v));
        m_source = s == "volume" ? 1 : s == "balance" ? 2 : s == "seek" ? 3 : 0;
    } else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

// Wa2Slider::onPaint: which frame of the strip (0..nb) for the player's state, from its 0..65535 position
int ImagesSlider::frame() const {
    if (!m_engine || m_spacing <= 0 || !m_bitmap || m_bitmap.height() <= 0) return 0;
    const int nb = m_bitmap.height() / m_spacing - 1;
    Host& host = m_engine->host();
    switch (m_source) {
    case 1: return int(int64_t(host.volume() * 65535.0 / 255.0) * nb / 65536);
    case 2: {
        const int p = int((host.balance() + 127) * 65535.0 / 255.0), f = 32768;
        return p > f ? (p - f) * nb / f : p < f ? (f - p) * nb / f : 0;
    }
    case 3: {
        const int len = host.length_ms();
        if (host.play_status() == 0 || len <= 0) return 0;
        const int pos = int(double(host.position_ms()) * 65535.0 / len);
        return int(int64_t(pos) * nb / 65536);
    }
    }
    return 0;
}

bool ImagesSlider::tick() { return m_drawn >= 0 && frame() != m_drawn; }

void ImagesSlider::paint(Surface& s, int a) {
    m_drawn = frame();
    const BitmapRef& b = m_bitmap;
    if (!b || m_spacing <= 0 || b.height() <= 0) return;
    // Wa2Slider: the frame's rows from which * spacing, as tall as the object, the object's width, onto it
    const RECT src{0, m_drawn * m_spacing, width(), m_drawn * m_spacing + height()};
    s.draw(b, src, m_rect, a);
}

bool EqVis::tick() {
    return m_drawn_valid && values() != m_drawn;
}

namespace {

// Kochanek-Bartels (TCB) spline through keys[0..n-1] (one float per key) at position t, as SEQVis evaluates it.
float tcb_point(const float* keys, int n, float tension, float continuity, float bias, float t) {
    const float a = (1 - tension) * (1 + continuity) * (1 + bias);
    const float b = (1 - tension) * (1 - continuity) * (1 - bias);
    const float c = (1 - tension) * (1 - continuity) * (1 + bias);
    const float d = (1 - tension) * (1 + continuity) * (1 - bias);
    const int k0 = int(t);
    const int km = ((k0 - 1) % n + n) % n, k1 = (k0 + 1) % n, k2 = (k0 + 2) % n;
    const float f = t - float(int(t)), f2 = f * f, f3 = f2 * f;
    const float p_m = keys[km], p0 = keys[k0], p1 = keys[k1], p2 = keys[k2];
    // the cubic's coefficients for the four neighbouring keys
    const float c3 = -a / 2 * p_m + (4 + a - b - c) / 2 * p0 + (-4 + b + c - d) / 2 * p1 + d / 2 * p2;
    const float c2 = a * p_m + (-6 - 2 * a + 2 * b + c) / 2 * p0 + (6 - 2 * b - c + d) / 2 * p1 - d / 2 * p2;
    const float c1 = -a / 2 * p_m + (a - b) / 2 * p0 + b / 2 * p1;
    return c3 * f3 + c2 * f2 + c1 * f + p0;
}

} // namespace

void EqVis::paint(Surface& s, int a) {
    const std::array<int, 11> v = values();
    m_drawn = v;
    m_drawn_valid = true;
    const int vw = std::max(1, width()), vh = std::max(1, height());
    // SEQVis::onResize: a color per row, top to middle over the first half, middle to bottom after (16.16 steps).
    const int half = std::max(1, vh / 2);
    auto ramp = [&](COLORREF from, COLORREF to, int i) {
        auto ch = [&](int c0, int c1) { return int(((int64_t(c0) << 16) + (int64_t(c1 - c0) << 16) * i / half) >> 16) & 0xFF; };
        return RGB(ch(GetRValue(from), GetRValue(to)), ch(GetGValue(from), GetGValue(to)), ch(GetBValue(from), GetBValue(to)));
    };
    std::vector<COLORREF> row_color(static_cast<size_t>(vh));
    for (int i = 0; i < vh; ++i) row_color[size_t(i)] = i < half ? ramp(m_top, m_middle, i) : ramp(m_middle, m_bottom, i - half);
    // SEQVis::DrawEQVis, into a w x h picture (row 0 at the top), shown 1:1 through the "Vis/Eq" gamma group.
    std::vector<COLORREF> pic(size_t(vw) * vh, CLR_INVALID);
    const int preamp_row = std::clamp(int((127 + v[10]) * float(vh) / 256.0f), 0, vh - 1);
    for (int px = 0; px < vw; ++px) pic[size_t(preamp_row) * vw + px] = m_preamp;
    float keys[12];
    for (int b = 0; b < 10; ++b) keys[b + 1] = float(127 - v[size_t(b)]) * float(vh) / 256.0f;
    keys[0] = keys[1];
    keys[11] = keys[10];
    int last = -1;
    for (int px = 0; px < vw; ++px) {
        const float p = tcb_point(keys, 12, 0.1f, 0.0f, 0.0f, 1.0f + float(px) / (float(vw) * 11.0f / 100.0f));
        const int row = std::clamp(int(p), 0, vh - 1);
        const int from = last == -1 ? row : std::min(row, last), to = last == -1 ? row : std::max(row, last);
        for (int py = from; py <= to; ++py) pic[size_t(py) * vw + px] = row_color[size_t(py)];
        last = row;
    }
    // The whole picture blitted (SkinBitmap::stretchToRectAlpha), its transparent pixels too: they take 1 off
    // what's below, alpha included (CD_Amp's eqvis box over its opaque background: alpha 254).
    const SkinData& skin = m_engine->skin();
    auto bmp = std::make_shared<Bitmap>();
    bmp->w = vw;
    bmp->h = vh;
    bmp->px.assign(size_t(vw) * vh, 0);
    for (size_t i = 0; i < pic.size(); ++i) {
        if (pic[i] == CLR_INVALID) continue;
        const COLORREF f = skin.filter_color(pic[i], "Vis/Eq");
        bmp->px[i] = 0xFF000000u | (uint32_t(GetRValue(f)) << 16) | (uint32_t(GetGValue(f)) << 8) | GetBValue(f);
    }
    BitmapRef ref;
    ref.img = bmp;
    ref.src = {0, 0, vw, vh};
    s.draw(ref, RECT{0, 0, vw, vh}, RECT{m_rect.left, m_rect.top, m_rect.left + vw, m_rect.top + vh}, a);
}

// --- ComponentBucket ---------------------------------------------------------------------------

namespace {

template <class T, class F> void for_each_of(Group& g, F&& f) {
    for (const auto& c : g.children) {
        if (auto* t = dynamic_cast<T*>(c.get())) f(*t);
        if (auto* sub = dynamic_cast<Group*>(c.get())) for_each_of<T>(*sub, f);
    }
}

bool same_items(const std::vector<Host::BucketItem>& a, const std::vector<Host::BucketItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].id != b[i].id || a[i].name != b[i].name || a[i].active != b[i].active) return false;
    return true;
}

} // namespace

ComponentBucket::ComponentBucket(Engine* e, Group* parent) : Group(e, cls::ComponentBucket, parent) {
    refresh_items();
}

// --- GroupXFade --------------------------------------------------------------------------------

bool GroupXFade::apply_param(const std::string& n, const std::string& v) {
    if (n == "group" || n == "groupid") {
        if (m_inited) set_new_group(v);
        else m_pending = v;
        return true;
    }
    if (n == "speed") {
        m_speed = std::atof(v.c_str());
        return true;
    }
    return Group::apply_param(n, v);
}

void GroupXFade::on_init() {
    Group::on_init();
    m_inited = true;
    if (!m_pending.empty()) set_new_group(std::exchange(m_pending, {}));
}

void GroupXFade::set_new_group(const std::string& id) {
    if (!m_engine) return;
    if (m_child[m_cur] && iequals(m_child_id[m_cur], id)) return;
    const int speed = int(m_speed * 4.0); // guiobject_setTargetSpeed, as the script's setTargetSpeed
    if (Group* old = m_child[m_cur].get()) {
        old->target.a1 = 0;
        old->target.has_a = true;
        old->target.speed = speed;
        old->goto_target();
    }
    const int next = m_cur == 1 ? 0 : 1;
    if (Ref<Group> gone = std::exchange(m_child[next], {})) { // the one faded out before: destroyed
        gone->invalidate();
        children.erase(std::remove_if(children.begin(), children.end(), [&](const Ref<GuiObject>& r) { return r.get() == gone.get(); }), children.end());
        gone->kill();
    }
    m_child_id[next].clear();
    if (const XmlNode* def = id.empty() ? nullptr : m_engine->groupdef(to_lower(id))) {
        if (Group* g = m_engine->add_group(*def, *this)) {
            g->id = id;
            // resized to the whole client area
            for (const char* p : {"x", "y", "w", "h"}) g->set_param(p, "0");
            g->set_param("relatw", "1");
            g->set_param("relath", "1");
            g->alpha = 0;
            g->update_rect(rect());
            g->target.a1 = 255;
            g->target.has_a = true;
            g->target.speed = speed;
            g->goto_target();
            m_child[next] = g;
            m_child_id[next] = id;
            // made after this object's scripts started (a script's switch): its own start now
            if (scripts_started) {
                m_engine->run_actuators(*g);
                m_engine->start_scripts(*g);
            }
            g->invalidate();
        }
    }
    m_cur = next;
}

void ComponentBucket::on_init() {
    Group::on_init();
    if (own_items() || !m_engine) return;
    m_items.clear();
    for (const XmlNode* def : m_engine->skin().groupdefs_of_type(m_wndtype))
        if (Group* g = m_engine->add_group(*def, *this)) m_groups.push_back(g);
}

SIZE ComponentBucket::group_size(const Group& g) const {
    SIZE sz{g.w, g.h};
    const int across = m_vertical ? sz.cx : sz.cy, room = m_vertical ? width() : height();
    const double r = across > 0 && room > 0 ? double(room) / across : 1.0;
    if (std::abs(r - 1.0) > 0.1) sz = {LONG(sz.cx * r), LONG(sz.cy * r)};
    return sz;
}

void ComponentBucket::layout_groups() {
    int p = m_lmargin - m_scroll;
    for (Group* g : m_groups) {
        const SIZE sz = group_size(*g);
        g->rx = g->ry = g->rw = g->rh = 0;
        if (!m_vertical) g->x = p, g->y = (height() - sz.cy) / 2;
        else g->x = (width() - sz.cx) / 2, g->y = p;
        g->w = sz.cx, g->h = sz.cy;
        g->w_set = g->h_set = true;
        g->update_rect(m_rect);
        p += (m_vertical ? sz.cy : sz.cx) + m_spacing;
    }
}

void ComponentBucket::update_rect(const RECT& parent) {
    Group::update_rect(parent);
    layout_groups();
}

GuiObject* ComponentBucket::hit_child(POINT p) {
    if (!visible || !PtInRect(&m_rect, p)) return nullptr;
    for (auto it = children.rbegin(); it != children.rend(); ++it)
        if ((*it)->visible)
            if (GuiObject* hit = (*it)->hit_child(p)) return hit;
    return hit(p) ? this : nullptr;
}

bool ComponentBucket::apply_param(const std::string& n, const std::string& v) {
    if (n == "leftmargin") m_lmargin = parse_int(v);
    else if (n == "rightmargin") m_rmargin = parse_int(v);
    else if (n == "spacing") m_spacing = parse_int(v);
    else if (n == "vertical") m_vertical = parse_bool(v);
    else if (n == "wndtype") m_wndtype = to_lower(trim(v));
    else return Group::apply_param(n, v);
    invalidate();
    return true;
}

void ComponentBucket::refresh_items() {
    if (m_engine && own_items()) m_items = m_engine->host().bucket_items();
}

BitmapRef ComponentBucket::skin_bitmap(const Host::BucketItem& it, const char* suffix) const {
    if (!m_engine || it.id.empty()) return {};
    return m_engine->skin().bitmap("winamp.thinger." + it.id + suffix);
}

// Ours: the system skin's wsz.thinger.<id>[.hilited|.selected] (Playlist "pledit", Library "library",
// Visualization "vis").
static BitmapRef thinger_icon(const std::string& id, ComponentBucket::IconState st) {
    const SkinData* sys = SkinData::system();
    if (!sys || id.empty()) return {};
    using S = ComponentBucket::IconState;
    return sys->bitmap("wsz.thinger." + id + (st == S::hover ? ".hilited" : st == S::selected ? ".selected" : ""));
}

// Ours are tinted by the color theme's "Thinger icons" group, as Winamp tinted its own.
BitmapRef ComponentBucket::own_icon(const Host::BucketItem& it, IconState st) const {
    if (!m_engine) return thinger_icon(it.id, st);
    const std::string& set = m_engine->skin().gamma_set();
    if (set != m_themed_set) {
        m_themed.clear();
        m_themed_set = set;
    }
    BitmapRef& ref = m_themed[{it.id, int(st)}];
    if (!ref) {
        const BitmapRef base = thinger_icon(it.id, st);
        if (!base) return {};
        auto img = std::make_shared<Bitmap>(*base.img);
        m_engine->skin().apply_theme(*img, "Thinger icons");
        ref = BitmapRef{std::move(img), base.src};
    }
    return ref;
}

// The icon's size (the skin's, else ours); as Winamp, scaled to the bucket's thickness when more than
// 10% off.
SIZE ComponentBucket::item_size(const Host::BucketItem& it) const {
    SIZE sz{44, 34};
    if (BitmapRef b = skin_bitmap(it, "")) sz = {b.width(), b.height()};
    else if (BitmapRef o = thinger_icon(it.id, IconState::normal)) sz = {o.width(), o.height()};
    const int across = m_vertical ? sz.cx : sz.cy, room = m_vertical ? width() : height();
    const double r = across > 0 && room > 0 ? double(room) / across : 1.0;
    if (std::abs(r - 1.0) > 0.1) sz = {LONG(sz.cx * r), LONG(sz.cy * r)};
    return sz;
}

std::vector<ComponentBucket::Slot> ComponentBucket::slots() const {
    std::vector<Slot> out;
    int p = m_lmargin - m_scroll;
    for (int i = 0; i < int(m_items.size()); ++i) {
        const SIZE sz = item_size(m_items[i]);
        RECT r;
        if (!m_vertical) {
            const int y0 = m_rect.top + (height() - sz.cy) / 2;
            r = {m_rect.left + p, y0, m_rect.left + p + sz.cx, y0 + sz.cy};
            p += sz.cx + m_spacing;
        } else {
            const int x0 = m_rect.left + (width() - sz.cx) / 2;
            r = {x0, m_rect.top + p, x0 + sz.cx, m_rect.top + p + sz.cy};
            p += sz.cy + m_spacing;
        }
        out.push_back({r, i});
    }
    return out;
}

int ComponentBucket::max_extent() const {
    int p = m_lmargin;
    for (const Group* g : m_groups) {
        const SIZE sz = group_size(*g);
        p += (m_vertical ? sz.cy : sz.cx) + m_spacing;
    }
    for (const auto& it : m_items) {
        const SIZE sz = item_size(it);
        p += (m_vertical ? sz.cy : sz.cx) + m_spacing;
    }
    return p + m_rmargin;
}

void ComponentBucket::clamp_scroll() {
    m_scroll = std::clamp(m_scroll, 0, std::max(0, max_extent() - view()));
}

void ComponentBucket::set_scroll(int v) {
    m_scroll = v;
    m_page_t0 = -1;
    clamp_scroll();
    layout_groups();
    invalidate();
}

int ComponentBucket::item_at(POINT p) const {
    if (!PtInRect(&m_rect, p)) return -1;
    for (const Slot& sl : slots())
        if (PtInRect(&sl.r, p)) return sl.index;
    return -1;
}

std::wstring ComponentBucket::hover_text() const {
    return m_hover >= 0 && m_hover < int(m_items.size()) ? m_items[m_hover].name : std::wstring();
}

void ComponentBucket::paint(Surface& s, int a) {
    if (!m_engine) return;
    s.push_clip(m_rect);
    paint_children(s, a); // the skin's item groups
    for (const Slot& sl : slots()) {
        if (sl.r.right <= m_rect.left || sl.r.left >= m_rect.right || sl.r.bottom <= m_rect.top || sl.r.top >= m_rect.bottom) continue;
        const Host::BucketItem& it = m_items[sl.index];
        const bool hover = sl.index == m_hover, down = hover && sl.index == m_pressed;
        const IconState st = it.active || down ? IconState::selected : hover ? IconState::hover : IconState::normal;
        BitmapRef pick;
        if (BitmapRef b = skin_bitmap(it, "")) {
            pick = b;
            if (st == IconState::selected) {
                if (BitmapRef alt = skin_bitmap(it, ".selected")) pick = alt;
            } else if (st == IconState::hover) {
                if (BitmapRef alt = skin_bitmap(it, ".hilited")) pick = alt;
            }
        } else {
            pick = own_icon(it, st);
        }
        if (pick) s.draw(pick, sl.r, a);
    }
    s.pop_clip();
}

bool ComponentBucket::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b != MouseButton::left) return false;
    m_pressed = item_at(p);
    invalidate();
    return m_pressed >= 0; // elsewhere: the window drags as usual
}

void ComponentBucket::on_mouse_up(POINT p, MouseButton b) {
    const int was = m_pressed;
    m_pressed = -1;
    GuiObject::on_mouse_up(p, b);
    if (b == MouseButton::left && was >= 0 && was == item_at(p) && was < int(m_items.size()) && m_engine) {
        const std::string item_id = m_items[was].id;
        m_engine->host().bucket_click(item_id);
        refresh_items();
    }
    invalidate();
}

void ComponentBucket::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    const int hot = item_at(p);
    if (hot == m_hover) return;
    m_hover = hot;
    invalidate();
}

void ComponentBucket::on_mouse_leave() {
    GuiObject::on_mouse_leave();
    m_hover = -1;
    invalidate();
}

bool ComponentBucket::tick(double now) {
    bool dirty = false;
    if (m_engine && own_items()) {
        auto items = m_engine->host().bucket_items();
        if (!same_items(items, m_items)) {
            m_items = std::move(items);
            if (m_hover >= int(m_items.size())) m_hover = -1;
            dirty = true;
        }
    }
    if (m_dir) { // Winamp's speed: 2 px per 10 ms while held
        const int steps = int((now - m_last) / 0.010);
        if (steps > 0) {
            m_last += steps * 0.010;
            const int before = m_scroll;
            m_scroll += m_dir * 2 * steps;
            clamp_scroll();
            dirty |= m_scroll != before;
        }
    }
    if (m_page_t0 >= 0) { // a page in 250 ms, eased like Winamp
        const double n = std::clamp((now - m_page_t0) / 0.25, 0.0, 1.0);
        const double k = std::sin(n * 3.14159265358979 - 3.14159265358979 / 2) / 2 + 0.5;
        m_scroll = m_page_from + int(std::lround((m_page_to - m_page_from) * k));
        if (n >= 1.0) m_page_t0 = -1;
        dirty = true;
    }
    if (dirty) layout_groups();
    return dirty;
}

void ComponentBucket::scroll_hold(int dir) {
    m_dir = dir;
    if (dir && m_engine) m_last = m_engine->now();
}

void ComponentBucket::scroll_page(int dir) {
    if (!m_engine) return;
    m_page_from = m_scroll;
    m_page_to = std::clamp(m_scroll + dir * view(), 0, std::max(0, max_extent() - view()));
    m_page_t0 = m_engine->now();
}

std::vector<ComponentBucket*> ComponentBucket::targets(GuiObject& button) {
    std::vector<ComponentBucket*> out;
    Engine* e = button.engine();
    if (!e) return out;
    const std::string cb_target = button.get_param("cbtarget");
    // Wasabi's Button: cbtarget= the bucket of that id (ComponentBucket2::getComponentBucket); none of it (or no
    // cbtarget) the buckets of the button's own container (ComponentBucket2::next_page(Group*): Winamp_Modern's
    // config menu arrows, cbtarget="bucket" for its "my.bucket")
    auto collect = [&](bool by_id) {
        for (const auto& c : e->containers()) {
            if (!by_id && (!button.layout() || button.layout()->container != c.get())) continue;
            for (const auto& l : c->layouts)
                for_each_of<ComponentBucket>(*l, [&](ComponentBucket& b) {
                    if (!by_id || iequals(b.id, cb_target)) out.push_back(&b);
                });
        }
    };
    if (!cb_target.empty()) collect(true);
    if (out.empty()) collect(false);
    return out;
}

std::wstring ComponentBucket::hover_text_in(Layout* l) {
    std::wstring t;
    if (l)
        for_each_of<ComponentBucket>(*l, [&](ComponentBucket& b) {
            if (t.empty()) t = b.hover_text();
        });
    return t;
}

std::wstring ComponentBucket::hover_text_of(Engine& e, const std::vector<std::string>& ids, Layout* own) {
    std::wstring t;
    for (const std::string& id : ids) {
        ComponentBucket* found = nullptr;
        for (const auto& c : e.containers())
            for (const auto& l : c->layouts)
                if (!found && l)
                    for_each_of<ComponentBucket>(*l, [&](ComponentBucket& b) {
                        if (!found && iequals(b.id, id)) found = &b;
                    });
        if (t.empty()) t = found ? found->hover_text() : hover_text_in(own);
    }
    return t;
}

// --- ThemesList --------------------------------------------------------------------------------

ListWnd::ListWnd(Engine* e, Group* parent) : GuiObject(e, cls::GuiList, parent), m_style(new Text(e, cls::Text, nullptr)) {
    m_style->font = "Arial";
    m_style->font_size = 14; // Wasabi's list default
    m_style->valign = "top";
    m_style->antialias = true;
}

namespace {
// Wasabi's ListWnd sorts with WCSICMP: CompareStringW (en-US, NORM_IGNORECASE) in its default word sort.
// Hyphens and apostrophes are ignored (they only break ties), punctuation sorts before digits and digits
// before letters, in the Windows sort table's order ("-Grey" sorts as "Grey", "_Xbox" before it).
int word_sort_weight(unsigned c) {
    static const char symbols[] = " !\"#$%&()*,./:;?@[\\]^_`{|}~+<=>";
    if (const char* f = c && c < 128 ? std::strchr(symbols, int(c)) : nullptr) return 1 + int(f - symbols);
    if (c >= '0' && c <= '9') return 100 + int(c - '0');
    if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
    if (c >= 'a' && c <= 'z') return 200 + int(c - 'a');
    return 300 + int(c);
}

template <class S>
bool word_sort_less(const S& a, const S& b) {
    auto key = [](const S& s, bool all) {
        std::vector<int> k;
        for (auto ch : s) {
            const unsigned c = unsigned(std::make_unsigned_t<typename S::value_type>(ch));
            if (all || (c != '-' && c != '\''))
                k.push_back(word_sort_weight(c));
        }
        return k;
    };
    const auto ka = key(a, false), kb = key(b, false);
    if (ka != kb) return ka < kb;
    return key(a, true) < key(b, true);
}

// ColorThemesList / NakedColorThemesList::loadThemes: a set named "{coloredit}<name>" (made by the colour editor)
// is listed and sorted as <name> (Sencillo's "{coloredit}Pod - Purple" under P, not first)
std::string theme_label(const std::string& id) {
    constexpr size_t n = 11; // "{coloredit}"
    return id.size() >= n && iequals(id.substr(0, n), "{coloredit}") ? id.substr(n) : id;
}
} // namespace

std::vector<std::string> ThemesList::items() const {
    std::vector<std::string> v;
    if (!m_engine) return v;
    for (const auto& s : m_engine->skin().gamma_sets()) v.push_back(s.id);
    std::stable_sort(v.begin(), v.end(),
                     [](const std::string& a, const std::string& b) { return word_sort_less(theme_label(a), theme_label(b)); });
    return v;
}

std::wstring ThemesList::cell(int row, int) const {
    const auto v = items();
    return row >= 0 && row < int(v.size()) ? widen(theme_label(v[row])) : std::wstring();
}

int ThemesList::current() const {
    const auto v = items();
    for (int i = 0; i < int(v.size()); ++i)
        if (iequals(v[i], m_engine->skin().gamma_set())) return i;
    return -1;
}

bool ThemesList::bold(int row) const { return row == current(); }

void ThemesList::activate(int row) {
    const auto v = items();
    if (row >= 0 && row < int(v.size())) m_engine->set_color_theme(v[row]);
    m_sel = -1;
    invalidate();
}

// Wasabi's ListWnd: a 12 px header, items from 2 px below it, each the text height + 2 (14 px for its
// default size 14); columns from 2 px in, their text 2 px further.
namespace {
constexpr int list_header_h = 12, list_y_shift = 2, list_x_shift = 2;
}

bool ListWnd::apply_param(const std::string& n, const std::string& v) {
    if (n == "background") { // ListWnd::setXuiParam: a bitmap that isn't there leaves wasabi.list.background
        m_bg_id = m_engine && m_engine->skin().bitmap(v) ? v : std::string();
        invalidate();
        return true;
    }
    if (n == "tile") {
        m_bg_tile = parse_int(v) != 0;
        invalidate();
        return true;
    }
    if (n != "antialias") return GuiObject::apply_param(n, v);
    m_style->antialias = parse_int(v) != 0;
    invalidate();
    return true;
}

int ListWnd::row_h() const {
    if (!m_engine) return 14;
    // the default size through FreeType: 14; format 1.3+ skins measure with Wasabi's Win32 renderer
    // (TrueTypeFont_Win32::getTextExtent: GDI's height + 2): Danielle_Fishel_Double_Diamond_1_1's 18 px rows
    if (m_text_size == 14 && m_engine->skin().format_version() < 1.3) return 14;
    m_style->font_size = m_text_size;
    const int h = m_engine->text_height(*m_style) + 2;
    m_style->font_size = 14;
    return h;
}

int ListWnd::header_h() const { return show_headers() && !columns().empty() ? list_header_h : 0; }

void ListWnd::row_down(int row) {
    if (row < 0) return;
    m_sel = row;
    invalidate();
}

int ListWnd::items_top() const { return m_rect.top + header_h() + list_y_shift; }

// ScrlBkgWnd::getClientRect: below the column headers, less the scrollbars shown
RECT ListWnd::client(const Bars& b) const {
    RECT r{m_rect.left, m_rect.top + header_h(), m_rect.right, m_rect.bottom};
    if (b.v) r.right -= b.width;
    if (b.h) r.bottom -= b.width;
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    return r;
}

int ListWnd::client_h() const {
    const RECT r = client(bars(row_count()));
    return int(r.bottom - r.top);
}

// ListWnd::getContentsHeight (the items and Y_SHIFT above and below) less the client height
int ListWnd::max_scroll(int count) const { return std::max(0, count * row_h() + 2 * list_y_shift - client_h()); }

// ListWnd::getContentsWidth: the columns (each + 1 ... getColumnsWidth's + 1) and X_SHIFT, in this client width
int ListWnd::contents_w(int client_w) const {
    int w = 1 + list_x_shift;
    for (int c : widths(columns(), client_w)) w += c;
    return w;
}

void ListWnd::ensure_visible(int pos) {
    const int count = row_count();
    if (count <= 0) return;
    pos = std::clamp(pos, 0, count - 1);
    const int rh = row_h(), ch = client_h();
    { // ListWnd::calcBounds + fullyVisible
        const double f = double(m_scroll - list_y_shift) / rh, l = double(m_scroll - list_y_shift + ch) / rh - 1.0;
        int first = int(f), last = int(l);
        bool last_complete = true, first_complete = true;
        if (double(last) != l) ++last, last_complete = false;
        if (double(first) != f && f >= 0) first_complete = false;
        if ((last_complete ? pos <= last : pos < last) && (first_complete ? pos >= first : pos > first)) return;
    }
    int y = pos * rh;
    if (m_scroll < y) y = y - ch + rh * 3;
    else y -= rh * 2;
    if (y < 0) y = 0;
    else if (y + ch > count * rh + 2 * list_y_shift) y = count * rh + 2 * list_y_shift - ch;
    m_scroll = std::clamp(y, 0, max_scroll(count));
}

std::vector<int> ListWnd::widths(const std::vector<Column>& cols, int client_w) const {
    // ListWnd::recalcHeaders: the dynamic columns share the client width less 2, less each fixed column + 1,
    // less 1 more; nothing left over: they keep their own width.
    std::vector<int> w;
    int fixed = 0, dynamic = 0;
    for (const Column& c : cols) {
        w.push_back(c.fill ? std::max(0, (c.fill_client ? client_w : int(m_rect.right - m_rect.left)) - 4) : c.width);
        if (c.dynamic) ++dynamic;
        else fixed += w.back() + 1;
    }
    const int left = client_w - 2 - fixed;
    if (dynamic && left > 1)
        for (size_t i = 0; i < cols.size(); ++i)
            if (cols[i].dynamic) w[i] = (left - 1) / dynamic;
    return w;
}

// One of ScrlBkgWnd's scrollbars (ScrollBar), from the skin's wasabi.scrollbar.{vertical,horizontal}.* bitmaps
// (setBitmaps / setBackgroundBitmaps): "left" and "right" the up and down buttons, "button" the thumb; the track
// background.top/middle/bottom (left/middle/right across). None: rect empty.
ListWnd::Scrollbar ListWnd::make_bar(bool vertical, const RECT& rect, int scroll, int max) const {
    Scrollbar sb;
    sb.vertical = vertical;
    const SkinData& skin = m_engine->skin();
    const std::string pre = vertical ? "wasabi.scrollbar.vertical." : "wasabi.scrollbar.horizontal.";
    auto get = [&](const std::string& part) { return skin.bitmap(pre + part); };
    static const char* const states[3] = {"", ".hover", ".pressed"};
    for (int i = 0; i < 3; ++i) {
        sb.a[i] = get(std::string("left") + states[i]);
        sb.b[i] = get(std::string("right") + states[i]);
        sb.thumb[i] = get(std::string("button") + states[i]);
        if (i > 0) {
            if (!sb.a[i]) sb.a[i] = sb.a[0];
            if (!sb.b[i]) sb.b[i] = sb.b[0];
            if (!sb.thumb[i]) sb.thumb[i] = sb.thumb[0];
        }
    }
    sb.bg_a = get(vertical ? "background.top" : "background.left");
    sb.bg_mid = get("background.middle");
    sb.bg_b = get(vertical ? "background.bottom" : "background.right");
    // No skin art: none (Wasabi's own would be Winamp's system skin).
    if (!sb.thumb[0] || !sb.a[0] || !sb.b[0]) return sb;
    sb.rect = rect;
    auto len = [vertical](const BitmapRef& bm) { return vertical ? bm.height() : bm.width(); };
    const int l = vertical ? rect.bottom - rect.top : rect.right - rect.left;
    sb.a_len = len(sb.a[0]);
    sb.b_len = len(sb.b[0]);
    if (sb.a_len + sb.b_len > l) sb.a_len = sb.b_len = l / 2;
    sb.thumb_len = std::clamp(len(sb.thumb[0]), 0, std::max(0, l - sb.a_len - sb.b_len));
    // ScrollBar::calcOverlapping: the thumb may slide under a button as far as their shapes (opaque pixels, each
    // bitmap at its own size) don't meet; none meeting even when flush: the button's whole length
    auto px = [vertical](const BitmapRef& bm, int along, int across) { return vertical ? bm.pixel(across, along) : bm.pixel(along, across); };
    auto meet = [&](const BitmapRef& p, const BitmapRef& q, int d) { // q moved d along against p
        const int across = std::min(vertical ? p.width() : p.height(), vertical ? q.width() : q.height());
        for (int t = std::max(0, d); t < std::min(len(p), d + len(q)); ++t)
            for (int c = 0; c < across; ++c)
                if ((px(p, t, c) >> 24) && (px(q, t - d, c) >> 24)) return true;
        return false;
    };
    sb.shift_a = sb.a_len;
    int shift_b = sb.b_len;
    for (int i = sb.a_len; i >= 0; --i)
        if (meet(sb.a[0], sb.thumb[0], i)) {
            sb.shift_a = i + 1;
            break;
        }
    for (int i = 0; i >= -sb.b_len; --i)
        if (meet(sb.thumb[0], sb.b[0], i + sb.thumb_len)) {
            shift_b = sb.b_len + i + 1;
            break;
        }
    // ScrollBar::calcXPosition: the thumb at its bitmap's length, moved over the length less it and the shifts,
    // plus 1, by the position in 0..65535 (ScrlBkgWnd::updateScrollY / X)
    sb.travel = std::max(0, l - (sb.thumb_len + sb.shift_a + shift_b) + 1);
    const int pos = max > 0 ? int(float(std::clamp(scroll, 0, max)) / max * 65535) : 0;
    sb.thumb_pos = sb.shift_a + int(float(pos) / 65535 * sb.travel);
    return sb;
}

// ScrlBkgWnd::setSlider: a scrollbar where the contents overflow the client area, the horizontal one (needHScroll)
// with the vertical one's last state, then the vertical one (needVScroll); both as thick as the horizontal thumb is
// tall (getScrollbarWidth), the vertical one above the horizontal one
ListWnd::Bars ListWnd::bars(int count) const {
    Bars r;
    if (!m_engine) return r;
    const SkinData& skin = m_engine->skin();
    const BitmapRef hb = skin.bitmap("wasabi.scrollbar.horizontal.button"), vb = skin.bitmap("wasabi.scrollbar.vertical.button");
    r.width = hb ? hb.height() : vb ? vb.width() : 0;
    if (r.width <= 0) return r;
    const int W = int(m_rect.right - m_rect.left), H = int(m_rect.bottom - m_rect.top);
    const int contents_h = count * row_h() + 2 * list_y_shift;
    bool v = false, h = false;
    for (int k = 0; k < 2; ++k) {
        const int cw = W - (v ? r.width : 0);
        h = want_hscroll() && contents_w(cw) > cw;
        v = contents_h > H - header_h() - (h ? r.width : 0);
    }
    const LONG right = m_rect.right - (v ? r.width : 0), bottom = m_rect.bottom - (h ? r.width : 0);
    if (v) r.v = make_bar(true, RECT{m_rect.right - r.width, m_rect.top, m_rect.right, bottom}, m_scroll,
                          std::max(0, contents_h - int(bottom - m_rect.top - header_h())));
    if (h) r.h = make_bar(false, RECT{m_rect.left, m_rect.bottom - r.width, right, m_rect.bottom}, m_scroll_x,
                          std::max(0, contents_w(int(right - m_rect.left)) - int(right - m_rect.left)));
    return r;
}

int ListWnd::max_scroll_x() const {
    const RECT c = client(bars(row_count()));
    return std::max(0, contents_w(int(c.right - c.left)) - int(c.right - c.left));
}

int ListWnd::sb_part(const Scrollbar& sb, POINT p) const {
    if (!sb || !PtInRect(&sb.rect, p)) return sb_none;
    const int pa = sb.vertical ? p.y - sb.rect.top : p.x - sb.rect.left;
    const int l = sb.vertical ? sb.rect.bottom - sb.rect.top : sb.rect.right - sb.rect.left;
    if (pa < sb.a_len) return sb_up;
    if (pa >= l - sb.b_len) return sb_down;
    if (pa < sb.thumb_pos) return sb_page_up;
    if (pa >= sb.thumb_pos + sb.thumb_len) return sb_page_down;
    return sb_thumb;
}

int ListWnd::item_at(POINT p) const {
    if (!PtInRect(&m_rect, p) || p.y < items_top()) return -1;
    const int count = row_count();
    const RECT c = client(bars(count));
    if (p.x >= c.right || p.y >= c.bottom) return -1; // on a scrollbar
    const int i = (p.y - items_top() + m_scroll) / row_h();
    return i < count ? i : -1;
}

void ListWnd::paint(Surface& s, int a) {
    if (!m_engine) return;
    // Through the color theme: a color's own gammagroup, else ListWnd's group: "" for skins of format version 1+
    // (the theme's general adjustment only: GammaFilter finds no group for the id), "Text" for older ones
    // (SkinColor's default).
    auto col = [&](std::initializer_list<const char*> ids, COLORREF def) {
        const char* group = m_engine->skin().format_version() >= 1 ? "" : "Text";
        COLORREF c = 0;
        for (const char* cid : ids)
            if (m_engine->skin().themed_color(cid, c, group)) return c;
        return m_engine->skin().filter_color(def, group);
    };
    auto fill = [&](const RECT& r, COLORREF c) { s.fill(r, premul(uint8_t(a), GetRValue(c), GetGValue(c), GetBValue(c))); };
    // Skins of format version 1+ get Wasabi's wasabi.list.* names, older ones studio.list.*. A color
    // nothing defines comes back as magenta (Wasabi's "missing" value): what Winamp shows for the
    // selection of most skins, which define only the older names.
    constexpr COLORREF missing = RGB(255, 0, 255);
    const bool v1 = m_engine->skin().format_version() >= 1;
    // Wasabi's list draws the wasabi.list.background bitmap (or the older studio.list.background; its
    // own fallback tile is plain black), never the color of that name.
    COLORREF bg;
    if (!(!m_bg_id.empty() && m_engine->skin().bitmap_average(m_bg_id, bg)) &&
        !m_engine->skin().bitmap_average("wasabi.list.background", bg) && !m_engine->skin().bitmap_average("studio.list.background", bg))
        bg = m_engine->skin().filter_color(RGB(0, 0, 0), "display backgrounds");
    BitmapRef lb = m_bg_id.empty() ? BitmapRef() : m_engine->skin().bitmap(m_bg_id);
    if (!lb) lb = m_engine->skin().bitmap("wasabi.list.background");
    if (!lb) lb = m_engine->skin().bitmap("studio.list.background");
    // As ListWnd: one name per skin version, magenta when the skin (and Winamp's system colors) lack it.
    const COLORREF fg = col({v1 ? "wasabi.list.text" : "studio.list.text"}, missing);
    const COLORREF sel_bg = col({v1 ? "wasabi.list.text.selected.background" : "studio.list.item.selected"}, missing);
    const COLORREF sel_fg = col({v1 ? "wasabi.list.text.selected" : "studio.list.item.selected.fg"}, missing);
    const COLORREF head_bg = col({v1 ? "wasabi.list.column.background" : "studio.list.column.background"}, missing);
    const COLORREF head_fg = col({v1 ? "wasabi.list.column.text" : "studio.list.column.text"}, missing);
    const COLORREF head_sep = col({v1 ? "wasabi.list.column.frame.bottom" : "studio.list.column.separator"}, missing);
    const int count = row_count();
    const Bars bs = bars(count);
    const RECT client_r = client(bs);
    const LONG right = client_r.right, bottom = client_r.bottom;
    m_scroll = std::clamp(m_scroll, 0, max_scroll(count));
    m_scroll_x = std::clamp(m_scroll_x, 0, max_scroll_x());
    // ScrlBkgWnd::drawBackground: that bitmap tiled (wantTileBg's default) from the top of the client area (under
    // the column headers, drawn above it), moved up by the scroll position modulo its height; without one, black
    // the scrollbars' tracks stay transparent (ScrollBar draws no background of its own without bitmaps).
    // A skin's <List> blends its bitmap over what lies under it, nothing filled first (fills_under_bitmap)
    if (!lb || lb.height() <= 0 || fills_under_bitmap()) fill(RECT{m_rect.left, m_rect.top, right, bottom}, bg);
    if (lb && lb.height() > 0) {
        const int top0 = m_rect.top + header_h(); // the client area: the items start Y_SHIFT below
        const int off = m_scroll % lb.height(), off_x = lb.width() > 0 ? m_scroll_x % lb.width() : 0;
        s.push_clip(RECT{m_rect.left, top0, right, bottom});
        if (m_bg_tile) s.tile(lb, RECT{m_rect.left - off_x, top0 - off, right, bottom}, a);
        else s.draw(lb, RECT{m_rect.left - off_x, top0 - off, right, bottom}, a); // stretchToRect, the same offsets
        s.pop_clip();
    }
    s.push_clip(RECT{m_rect.left, m_rect.top, right, bottom});
    // the column headers, each followed by a 1 px separator; scrolled across with the items
    const std::vector<Column> cols = columns();
    const std::vector<int> cw = widths(cols, int(right - m_rect.left));
    std::vector<int> cx; // each column's left
    for (int i = 0, x = int(m_rect.left) + list_x_shift - m_scroll_x; i < int(cols.size()); x += cw[i], ++i) cx.push_back(x);
    const int cols_r = cols.empty() ? int(m_rect.left) : cx.back() + cw.back();
    // format 1.3+ skins: Wasabi's Win32 renderer blits the text 1 px down (TrueTypeFont_Win32::restoreCanvas,
    // VERTICAL_TPADDING), the header's and the rows'
    const int text_dy = m_engine && m_engine->skin().format_version() >= 1.3 ? 1 : 0;
    const RECT hr{m_rect.left, m_rect.top, right, m_rect.top + header_h()};
    if (hr.bottom > hr.top) fill(hr, head_bg);
    m_style->font_size = list_header_h; // Wasabi sizes the header text by the header height
    m_style->color = head_fg;
    m_style->bold = false;
    // ListColumn::customDrawHeader: the text's height centred in the header less its last row, drawn
    // into a box that tall.
    const int th = m_engine->text_height(*m_style);
    const int text_y = hr.top + (list_header_h - 1 - th) / 2 + text_dy;
    for (int i = 0; i < int(cols.size()) && hr.bottom > hr.top; ++i) {
        const int sep_x = cx[i] + cw[i];
        fill(RECT{sep_x, hr.top, sep_x + 1, hr.bottom}, head_sep);
        // ListWnd::drawColumnHeaders: COLUMNS_MARGIN (2) in from the column's left, but X_SHIFT back for the first
        // (from the list's edge); to the column's width - 1 - 2 margins (+ X_SHIFT for the first): Shark_by_HH's
        // sidecar "Items" / "Time"
        const int hl = cx[i] + (i ? 2 : 0), hw = cx[i] + cw[i] - 3 - hl;
        // ListColumn::customDrawHeader: textOutEllipsed, DrawTextW's DT_END_ELLIPSIS: a name wider than the box loses
        // characters from its end until it fits with "..." (MMD3's playlists list: "P...")
        m_engine->draw_text(s, RECT{hl, text_y, cx[i] + cw[i] - 3, text_y + th}, m_engine->ellipsize(cols[i].name, *m_style, hw), *m_style, a, 0);
    }
    m_style->font_size = m_text_size;
    s.pop_clip();
    // the items: ListWnd draws them into its whole window, under its scrollbars, which start black (the window's
    // buffer); a bar paints its base texture over them (paint_bar), nothing where no group gives one, so the rows
    // show through its art's clear pixels (Celica_Amp's themes list: the selected row in its vertical thumb's
    // corners, a row's text in its horizontal thumb's)
    for (const Scrollbar* sb : {&bs.v, &bs.h})
        if (*sb) fill(sb->rect, RGB(0, 0, 0));
    const int sel = m_sel >= 0 ? m_sel : current();
    const int rowh = row_h();
    const int top = items_top();
    const LONG all_r = bs.v ? bs.v.rect.right : right, all_b = bs.h ? bs.h.rect.bottom : bottom;
    s.push_clip(RECT{m_rect.left, hr.bottom, all_r, all_b});
    for (int i = m_scroll / rowh, py = top - m_scroll % rowh; i < count && py < bottom; ++i, py += rowh) { // the rows the client shows, whole
        // Wasabi fills the selection across the columns only (getItemRect: to the columns' width + 1 from the
        // client's left, unscrolled).
        const RECT r{m_rect.left + list_x_shift - m_scroll_x, py, std::min<int>(int(m_rect.left) + list_x_shift + (cols_r - cx.front()) - 1, all_r), py + rowh};
        const bool is_sel = row_selected(i, sel);
        if (is_sel) fill(r, sel_bg);
        m_style->color = is_sel ? sel_fg : fg;
        m_style->bold = bold(i);
        for (int c = 0; c < int(cols.size()); ++c) {
            // ListWnd::drawItems: the cell from the column's left, its width less 4, the text 2 px in and 4
            // short of its right. Left-aligned, textOutEllipsed: "..." for what doesn't fit the cell's width less
            // 2 X_SHIFTs and 4 (Styx's themes), drawn unclipped (DT_NOCLIP)
            RECT tr{cx[c] + 2, r.top + text_dy, cx[c] + cw[c] - 8, r.bottom + text_dy};
            if (tr.right <= tr.left) continue;
            m_style->align = cols[c].right ? "right" : "left";
            std::wstring t = cell(i, c);
            if (!cols[c].right) {
                std::wstring e = m_engine->ellipsize(t, *m_style, cw[c] - 8);
                if (e != t) tr.right = cx[c] + 2 + cw[c] - 8, t = std::move(e);
            }
            m_engine->draw_text(s, tr, t, *m_style, a, 0);
        }
    }
    m_style->align = "left";
    m_style->font_size = 14;
    s.pop_clip();
    for (const Scrollbar* sb : {&bs.v, &bs.h})
        if (*sb) paint_bar(s, *sb, a);
    // ScrlBkgWnd::onPaint: the square between the two, the base texture
    if (bs.v && bs.h) {
        const RECT corner{bs.v.rect.left, bs.h.rect.top, m_rect.right, m_rect.bottom};
        fill(corner, RGB(0, 0, 0));
        paint_base_texture(s, corner, a);
    }
}

// BaseWnd::renderBaseTexture: the background of the nearest group whose background gives it a shape (Group::
// getBaseTextureWindow: a region from its opaque pixels), stretched over that group; none: an empty one, drawing
// nothing (the rows under a scrollbar show through its art: paint)
void ListWnd::paint_base_texture(Surface& s, const RECT& r, int a) const {
    const Group* base = nullptr;
    for (const Group* g = parent(); g; g = g->parent()) {
        base = g;
        const BitmapRef& bg = g->base_texture();
        bool shape = false;
        for (int py = 0; bg && py < bg.height() && !shape; ++py)
            for (int px = 0; px < bg.width(); ++px)
                if (bg.pixel(px, py) >> 24) {
                    shape = true;
                    break;
                }
        if (shape) break;
        base = nullptr;
    }
    if (!base) return; // none: an empty one, drawing nothing (what's under it stays: the black buffer, rows)
    // over black: a real window's buffer starts black (BaseWnd::prepareFrameBuffer), so where the texture is clear
    // it stays black, not what the layout has under the list (NewAmp's drawer art beneath its track)
    s.push_clip(r);
    s.fill(r, premul(uint8_t(a), 0, 0, 0));
    if (const BitmapRef& bg = base->base_texture()) s.draw(bg, base->rect(), a);
    s.pop_clip();
}

// ScrollBar::onPaint: the track's ends at their lengths and its middle stretched between, then the thumb, then
// the buttons over it
void ListWnd::paint_bar(Surface& s, const Scrollbar& sb, int a) const {
    const RECT& r = sb.rect;
    // ScrollBar::onPaint: the part under the mouse hilited, pressed while it was clicked
    const bool hb = m_sb_hover_horizontal == !sb.vertical;
    auto st = [&](int part) { return hb && m_sb_hover == part ? (m_sb_pressed == part && m_sb_horizontal == !sb.vertical ? 2 : 1) : 0; };
    auto seg = [&](int from, int to) { // along the bar, from its start
        return sb.vertical ? RECT{r.left, r.top + from, r.right, r.top + to} : RECT{r.left + from, r.top, r.left + to, r.bottom};
    };
    auto len = [&](const BitmapRef& bm) { return sb.vertical ? bm.height() : bm.width(); };
    const int l = sb.vertical ? r.bottom - r.top : r.right - r.left;
    paint_base_texture(s, r, a);
    int t0 = 0, t1 = l;
    if (sb.bg_a) s.draw(sb.bg_a, seg(0, t0 = len(sb.bg_a)), a);
    if (sb.bg_b) s.draw(sb.bg_b, seg(t1 = l - len(sb.bg_b), l), a);
    if (sb.bg_mid && t1 > t0) s.draw(sb.bg_mid, seg(t0, t1), a);
    // ScrollBar::onPaint, vertical: the buttons at their own width against the right edge, the thumb squeezed to the
    // up button's width there (Echo: a 13 px thumb, 9 px buttons); across, all as thick as the bar. Art wider than
    // the bar is cut off at its left (the scrollbar is a window of its own: CarlosPs_Nokia_3650's 8 px art, a
    // transparent first column, in a 7 px bar)
    auto right = [&](RECT c, const BitmapRef& bm) {
        if (sb.vertical) c.left = c.right - bm.width();
        return c;
    };
    s.push_clip(r);
    // the thumb at its bitmap's own length (ScrollBar::onPaint: c.bottom = top + thisbutton.getHeight()), not squeezed
    // into a shorter track: the buttons drawn after it cover what overhangs (Anaheim_Player_01's colour list: a 41 px
    // thumb in a 29 px track, its shaded end under the down button)
    s.draw(sb.thumb[st(sb_thumb)], right(seg(sb.thumb_pos, sb.thumb_pos + len(sb.thumb[st(sb_thumb)])), sb.a[st(sb_up)]), a);
    s.draw(sb.a[st(sb_up)], right(seg(0, sb.a_len), sb.a[st(sb_up)]), a);
    s.draw(sb.b[st(sb_down)], right(seg(l - sb.b_len, l), sb.b[st(sb_down)]), a);
    s.pop_clip();
}

bool ListWnd::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    const int count = row_count();
    const Bars bs = bars(count);
    for (const Scrollbar* sb : {&bs.v, &bs.h}) {
        const int part = b == MouseButton::left ? sb_part(*sb, p) : sb_none;
        if (part == sb_none) continue;
        const RECT c = client(bs);
        int& pos = sb->vertical ? m_scroll : m_scroll_x;
        const int page = sb->vertical ? int(c.bottom - c.top) : int(c.right - c.left);
        if (part == sb_up) pos -= row_h();
        else if (part == sb_down) pos += row_h();
        else if (part == sb_page_up) pos -= page;
        else if (part == sb_page_down) pos += page;
        else m_drag_dy = (sb->vertical ? p.y - sb->rect.top : p.x - sb->rect.left) - sb->thumb_pos;
        pos = std::clamp(pos, 0, sb->vertical ? max_scroll(count) : max_scroll_x());
        m_sb_pressed = part;
        m_sb_horizontal = !sb->vertical;
        set_sb_hover(part, !sb->vertical);
        invalidate();
        return true;
    }
    if (b == MouseButton::left) {
        m_row_down = true;
        row_down(item_at(p));
    }
    return true;
}

void ListWnd::set_sb_hover(int part, bool horizontal) {
    if (part != sb_up && part != sb_down && part != sb_thumb) part = sb_none; // the track: no art of its own
    if (part == m_sb_hover && (part == sb_none || horizontal == m_sb_hover_horizontal)) return;
    m_sb_hover = part;
    m_sb_hover_horizontal = horizontal;
    invalidate();
}

void ListWnd::on_mouse_leave() {
    GuiObject::on_mouse_leave();
    if (m_sb_pressed != sb_thumb) set_sb_hover(sb_none, false);
}

void ListWnd::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    const int count = row_count();
    const Bars bs = bars(count);
    if (m_sb_pressed != sb_thumb) {
        // ScrollBar::onMouseMove: the part under the mouse (a thumb drag keeps it)
        int part = sb_none;
        bool horizontal = false;
        for (const Scrollbar* sb : {&bs.v, &bs.h})
            if (*sb)
                if (const int q = sb_part(*sb, p); q != sb_none) {
                    part = q;
                    horizontal = !sb->vertical;
                    break;
                }
        set_sb_hover(part, horizontal);
        return;
    }
    const Scrollbar& sb = m_sb_horizontal ? bs.h : bs.v;
    if (!sb || sb.travel <= 0) return;
    const int pa = (sb.vertical ? p.y - sb.rect.top : p.x - sb.rect.left) - sb.shift_a - m_drag_dy;
    const int max = sb.vertical ? max_scroll(count) : max_scroll_x();
    const int t = std::clamp(int(std::lround(double(pa) * max / sb.travel)), 0, max);
    int& pos = sb.vertical ? m_scroll : m_scroll_x;
    if (t != pos) {
        pos = t;
        invalidate();
    }
}

void ListWnd::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    if (m_sb_pressed != sb_none) {
        m_sb_pressed = sb_none;
        invalidate();
        on_mouse_move(p); // a thumb dragged off: the part now under the mouse
    } else if (b == MouseButton::left && m_row_down) {
        row_up(item_at(p));
    }
    m_row_down = false;
}

void ListWnd::on_dblclick(POINT p) {
    GuiObject::on_dblclick(p);
    if (const int i = item_at(p); i >= 0) {
        m_sel = i;
        activate(i);
    }
}

bool ListWnd::on_wheel(POINT, int delta) {
    m_scroll = std::max(0, m_scroll + (delta > 0 ? -3 : 3) * row_h()); // clamped when painted
    invalidate();
    return true;
}

bool ThemesList::apply_param(const std::string& n, const std::string& v) {
    if (n == "nocolheader") m_headers = parse_int(v) == 0;
    else if (n == "nohscroll") m_nohscroll = parse_int(v) != 0;
    else return ListWnd::apply_param(n, v);
    invalidate();
    return true;
}

bool ThemesList::on_action(const std::string& action, const std::string&) {
    const std::string a = to_lower(action);
    if (a == "colorthemes_switch") {
        activate(m_sel);
        return true;
    }
    if (a == "colorthemes_next") advance(1);
    else if (a == "colorthemes_previous") advance(-1);
    else return false;
    return true;
}

// ColorThemesList::onSetVisible: shown, it reloads the themes and scrolls the current one into view
void ThemesList::on_shown(bool v) {
    if (!v) return;
    // a TitleBox's content (setSubContent) is made and resized before the themes load, and nothing resizes it
    // after: the whole list's width (Styx's Preferences)
    bool in_titlebox = false;
    for (const Group* g = parent(); g && !in_titlebox; g = g->parent())
        if (auto* wc = dynamic_cast<const WasabiContainer*>(g)) in_titlebox = wc->kind == "titlebox";
    // nor one switched to in an open container (Vision_V1's Dummy): Wasabi made all its layouts when it opened, the
    // list sized then, empty
    if (m_engine->showing_layout() && !m_engine->switching_layout && !in_titlebox) m_fill_client = true;
    // loadThemes: its addItem calls calcBounds, so a current theme already in view doesn't scroll (Copter's
    // "Default", Palillo, Inducer)
    m_ensure = current();
}

void ThemesList::paint(Surface& s, int a) {
    if (m_ensure >= 0) ensure_visible(m_ensure);
    m_ensure = -1;
    ListWnd::paint(s, a);
}

void ThemesList::advance(int n) {
    const auto v = items();
    if (v.empty()) return;
    int i = 0;
    for (int k = 0; k < int(v.size()); ++k)
        if (iequals(v[k], m_engine->skin().gamma_set())) i = k;
    i = (i + n + int(v.size())) % int(v.size());
    m_sel = -1;
    m_ensure = i;
    m_engine->set_color_theme(v[i]);
    invalidate();
}

void ColorThemesMgr::on_init() {
    // NakedObject::onResize / onSetVisible: resized to 0x0, hidden again whenever shown
    w = h = 0;
    w_set = h_set = true;
    visible = false;
}

bool ColorThemesMgr::on_action(const std::string& action, const std::string&) {
    const std::string a = to_lower(action);
    const int n = a == "colorthemes_next" ? 1 : a == "colorthemes_previous" ? -1 : 0;
    if (!n) return false;
    if (!m_engine) return true;
    std::vector<std::string> v;
    for (const auto& s : m_engine->skin().gamma_sets()) v.push_back(s.id);
    // PtrListQuickSorted with NakedItemSort::compareItem: _wcsicmp, on the names without "{coloredit}"
    std::stable_sort(v.begin(), v.end(), [](const std::string& x, const std::string& y) {
        return _wcsicmp(widen(theme_label(x)).c_str(), widen(theme_label(y)).c_str()) < 0;
    });
    int i = 0;
    while (i < int(v.size()) && !iequals(v[i], m_engine->skin().gamma_set())) ++i;
    if (i >= int(v.size())) return true; // colorthemes_advance: the current one not found, nothing
    i = (i + n + int(v.size())) % int(v.size());
    m_engine->set_color_theme(v[i]);
    return true;
}

PlaylistsList::PlaylistsList(Engine* e, Group* parent) : ListWnd(e, parent) {
    tick();
}

bool PlaylistsList::tick() {
    if (!m_engine) return false;
    Host& h = m_engine->host();
    const int rev = h.playlists_revision(), active = h.active_playlist();
    if (rev == m_revision && active == m_active) return false;
    m_revision = rev;
    m_active = active;
    m_rows.clear();
    for (const auto& p : h.playlists()) m_rows.push_back({p.name, p.items, p.seconds});
    if (m_sel >= int(m_rows.size())) m_sel = -1;
    return true;
}

std::wstring PlaylistsList::cell(int row, int column) const {
    if (row < 0 || row >= int(m_rows.size())) return {};
    const Row& r = m_rows[row];
    if (column == 0) return r.name;
    if (column == 1) return std::to_wstring(r.items);
    // TimeFmt::printHourMinSec, hours only when needed
    wchar_t buf[32];
    const int s = std::max(0, r.seconds);
    if (s >= 3600) swprintf(buf, 32, L"%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else swprintf(buf, 32, L"%d:%02d", s / 60, s % 60);
    return buf;
}

int PlaylistsList::current() const { return m_active; }

void PlaylistsList::activate(int row) {
    if (row < 0 || row >= int(m_rows.size()) || !m_engine) return;
    m_engine->host().activate_playlist(row);
    m_sel = -1; // follows the active one again
    tick();
    invalidate();
}

// --- GuiList -----------------------------------------------------------------------------------

namespace {
// ParamParser (wcstok): the pieces between separators, empty ones skipped
std::vector<std::wstring> param_items(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> v;
    size_t i = 0;
    while (i <= s.size()) {
        const size_t j = std::min(s.find(sep, i), s.size());
        if (j > i) v.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return v;
}
constexpr int list_column_default_w = 96; // COLUMNS_DEFAULT_WIDTH
} // namespace

void GuiList::on_init() {
    // ScriptList::onInit: the columns (again), then the selection mode
    m_last_columns = INT_MIN;
    set_num_columns();
    prevent_multi = !m_multiselect;
}

bool GuiList::apply_param(const std::string& n, const std::string& v) {
    // ScriptList::setXuiParam, then ListWnd's
    if (n == "items") {
        m_items = widen(v);
        fill_from_params();
    } else if (n == "multiselect") m_multiselect = parse_int(v) != 0;
    else if (n == "autodeselect") auto_deselect = parse_int(v) != 0;
    else if (n == "select") {
        int found = -1;
        for (int i = 0; i < int(items.size()) && found < 0; ++i)
            if (iequals(narrow(items[i].label), v)) found = i;
        if (found >= 0) {
            set_selected(found, true);
            ensure_visible(found);
        } else if (!items.empty()) { // selectFirstEntry
            selection_start(0);
            ensure_visible(0);
        }
    } else if (n == "sort") {
        auto_sort = parse_int(v) != 0;
        if (auto_sort) sort_items();
    } else if (n == "numcolumns") {
        m_xml_columns = parse_int(v);
        set_num_columns();
    } else if (n == "columnwidths") {
        m_widths = widen(v);
        const auto w = param_items(m_widths, L';');
        for (size_t i = 0; i < w.size() && i < cols.size(); ++i) cols[i].c.width = parse_int(narrow(w[i]));
    } else if (n == "columnlabels") {
        m_labels = widen(v);
        const auto l = param_items(m_labels, L';');
        for (size_t i = 0; i < l.size() && i < cols.size(); ++i) cols[i].c.name = l[i];
    } else if (n == "nocolheader") m_headers = parse_int(v) == 0;
    else return ListWnd::apply_param(n, v);
    invalidate();
    return true;
}

// ScriptList::setNumColumns: without numcolumns one unnamed dynamic column; with it, those columns (a width
// from columnwidths, else dynamic; a label from columnlabels) and the items again
void GuiList::set_num_columns() {
    if (m_last_columns == m_xml_columns) return;
    if (m_xml_columns == -1) {
        cols.push_back({{L"", list_column_default_w, true}});
    } else {
        cols.clear();
        const auto w = param_items(m_widths, L';'), l = param_items(m_labels, L';');
        for (int i = 0; i < m_xml_columns; ++i) {
            const int cw = i < int(w.size()) ? parse_int(narrow(w[i])) : -1;
            cols.push_back({{i < int(l.size()) ? l[i] : L"", cw >= 0 ? cw : list_column_default_w, cw < 0}});
        }
        fill_from_params();
    }
    m_last_columns = m_xml_columns;
}

// ScriptList::fillFromParams: ';' between rows; with numcolumns, ',' between a row's cells
void GuiList::fill_from_params() {
    delete_all();
    const auto rows = param_items(m_items, L';');
    for (int i = 0; i < int(rows.size()); ++i) {
        if (m_xml_columns == -1) {
            add_item(rows[i]);
            continue;
        }
        const auto c = param_items(rows[i], L',');
        add_item(c.empty() ? L"" : c[0]);
        for (int j = 1; j < int(c.size()); ++j) set_sub_item(i, j, c[j]); // by the row's number, as Wasabi
    }
}

std::vector<ListWnd::Column> GuiList::columns() const {
    std::vector<Column> v;
    for (const Col& c : cols) v.push_back(c.c);
    return v;
}

int GuiList::add_item(const std::wstring& label, int pos) {
    // ListWnd::doAddItem
    Item it{label, {}, m_next_uid++};
    const unsigned uid = it.uid;
    int p = pos < 0 || pos > int(items.size()) ? int(items.size()) : pos;
    items.insert(items.begin() + p, std::move(it));
    last_added = int(uid);
    if (p <= m_sel_start) ++m_sel_start;
    if (auto_sort) {
        sort_items();
        for (int i = 0; i < int(items.size()); ++i)
            if (items[i].uid == uid) p = i;
    }
    invalidate();
    return p;
}

void GuiList::set_sub_item(int pos, int col, const std::wstring& t) {
    if (pos < 0 || pos >= int(items.size())) return;
    if (col == 0) items[pos].label = t;
    else items[pos].sub[col] = t;
    invalidate();
}

std::wstring GuiList::sub_text(int pos, int col) const {
    if (pos < 0 || pos >= int(items.size())) return {};
    if (col == 0) return items[pos].label;
    const auto it = items[pos].sub.find(col);
    return it == items[pos].sub.end() ? std::wstring() : it->second;
}

void GuiList::set_label(int pos, const std::wstring& t) {
    if (pos < 0 || pos >= int(items.size())) return;
    items[pos].label = t;
    invalidate();
}

bool GuiList::delete_by_pos(int pos) {
    if (pos < 0 || pos >= int(items.size())) return false;
    if (pos < int(m_selected.size())) m_selected.erase(m_selected.begin() + pos); // SelItemList::deleteByPos
    items.erase(items.begin() + pos);
    invalidate();
    return true;
}

void GuiList::delete_all() {
    deselect_all();
    m_selected.clear();
    items.clear();
    invalidate();
}

void GuiList::move_item(int from, int to) {
    const int n = int(items.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    Item it = std::move(items[from]);
    items.erase(items.begin() + from);
    items.insert(items.begin() + to, std::move(it));
    invalidate();
}

// ListWnd::sortCompareItem: the sort column's text (its number for a numeric column), case-insensitive
void GuiList::sort_items() {
    const int c = sort_col;
    const bool numeric = c >= 0 && c < int(cols.size()) && cols[c].numeric;
    std::stable_sort(items.begin(), items.end(), [&](const Item& x, const Item& y) {
        auto text = [&](const Item& i) {
            if (c == 0) return i.label;
            const auto f = i.sub.find(c);
            return f == i.sub.end() ? std::wstring() : f->second;
        };
        const std::wstring a = sort_dir ? text(y) : text(x), b = sort_dir ? text(x) : text(y);
        if (numeric) return _wtoi(a.c_str()) < _wtoi(b.c_str());
        return word_sort_less(a, b);
    });
}

void GuiList::resort() {
    sort_items();
    invalidate();
}

int GuiList::add_column(const std::wstring& name, int width, bool numeric) {
    Col c{{name, width, false}, numeric};
    cols.push_back(c);
    invalidate();
    return int(cols.size());
}

void GuiList::item_selection(int pos, bool v) {
    invalidate();
    fire("onitemselection", {Value::of_int(pos), Value::of_bool(v)});
}

// SelItemList::setSelected: one row only while multiple selection is prevented
void GuiList::set_selected(int pos, bool v, bool cb) {
    if (pos < 0) return;
    if (v) {
        if (prevent_multi) deselect_all(cb);
        if (pos >= int(m_selected.size())) m_selected.resize(pos + 1, 0);
        if (!m_selected[pos]) {
            m_selected[pos] = 1;
            if (cb) item_selection(pos, true);
        }
    } else if (selected(pos)) {
        m_selected[pos] = 0;
        if (cb) item_selection(pos, false);
    }
    invalidate();
}

void GuiList::select_all(bool cb) {
    if (prevent_multi) return;
    for (int i = 0; i < int(items.size()); ++i) set_selected(i, true, cb);
}

void GuiList::deselect_all(bool cb) {
    m_focus = 0;
    for (int i = 0; i < int(items.size()); ++i) set_selected(i, false, cb);
}

void GuiList::invert_selection() {
    if (prevent_multi) return;
    for (int i = 0; i < int(items.size()); ++i) toggle_selection(i, false, true);
}

void GuiList::toggle_selection(int pos, bool set_focus, bool cb) {
    if (pos < 0) return;
    if (!selected(pos)) {
        set_selected(pos, true, cb);
        if (set_focus && pos < int(items.size())) m_focus = int(items[pos].uid);
    } else {
        set_selected(pos, false, cb);
        if (set_focus) m_focus = 0;
    }
}

void GuiList::selection_start(int pos, bool cb) {
    if (pos < 0) return;
    if (auto_deselect) deselect_all(cb);
    if (!selected(pos)) {
        set_selected(pos, true, cb);
        if (pos < int(items.size())) m_focus = int(items[pos].uid);
    }
    m_sel_start = pos;
}

void GuiList::selection_end(int pos) {
    if (items.empty() || pos < 0) return;
    if (m_sel_start == -1) m_sel_start = 0;
    if (auto_deselect) deselect_all();
    const int inc = m_sel_start > pos ? -1 : 1;
    for (int i = m_sel_start;; i += inc) {
        if (!selected(i)) {
            set_selected(i, true);
            if (i < int(items.size())) m_focus = int(items[i].uid);
        }
        if (i == pos) break;
    }
}

int GuiList::next_selected(int after) const {
    for (int i = std::max(after, -1) + 1; i < int(items.size()); ++i)
        if (selected(i)) return i;
    return -1;
}

int GuiList::focused() const {
    if (!m_focus) return -1;
    for (int i = 0; i < int(items.size()); ++i)
        if (int(items[i].uid) == m_focus) return i;
    return -1;
}

void GuiList::set_focused(int pos, bool ensure) {
    m_focus = pos >= 0 && pos < int(items.size()) ? int(items[pos].uid) : 0;
    if (ensure) ensure_item_visible(pos);
    invalidate();
}

void GuiList::scroll_to_item(int pos) {
    m_scroll = std::clamp(list_y_shift + pos * row_h(), 0, max_scroll(row_count()));
    invalidate();
}

int GuiList::first_visible() const { return std::max(0, (m_scroll - list_y_shift) / std::max(1, row_h())); }

int GuiList::last_visible() const {
    const int n = int(items.size());
    return std::min(n - 1, (m_scroll - list_y_shift + client_h()) / std::max(1, row_h()));
}

void GuiList::scroll_rows(int rows) {
    m_scroll = std::clamp(m_scroll + rows * row_h(), 0, max_scroll(row_count()));
    invalidate();
}

void GuiList::scroll_x(int x) {
    m_scroll_x = std::clamp(x, 0, max_scroll_x());
    invalidate();
}

// ListWnd::onLeftButtonDown: a selected row waits for the button's release
void GuiList::row_down(int i) {
    m_up_selects = false;
    if (i < 0) {
        if (auto_deselect) deselect_all();
        return;
    }
    const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    if (selected(i)) m_up_selects = true;
    else if (shift) selection_end(i);
    else if (ctrl) toggle_selection(i);
    else selection_start(i);
}

// ListWnd::onLeftButtonUp
void GuiList::row_up(int i) {
    if (m_up_selects) {
        if (i >= 0) {
            const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
            if (shift) {
                if (selected(i)) selection_start(i);
                else selection_end(i);
            } else if (ctrl || !auto_deselect) {
                toggle_selection(i);
                m_sel_start = i;
            } else {
                selection_start(i);
            }
        } else if (auto_deselect) {
            deselect_all();
        }
    }
    m_up_selects = false;
    if (i >= 0) fire("onleftclick", {Value::of_int(i)});
}

void GuiList::activate(int row) { fire("ondoubleclick", {Value::of_int(row)}); }

// --- EditBox -----------------------------------------------------------------------------------

bool EditBox::apply_param(const std::string& n, const std::string& v) {
    // Edit::setXuiParam
    if (n == "text") set_text(widen(v));
    else if (n == "action") autourl = to_lower(trim(v)) == "mb_url"; // ACTION_MB_URL: Enter opens the url
    else if (n == "multiline") multiline = parse_int(v) != 0;
    else if (n == "vscroll") vscroll = parse_int(v) != 0;
    else if (n == "autohscroll") autohscroll = parse_int(v) != 0;
    else if (n == "autoenter") autoenter = parse_int(v) != 0;
    else if (n == "password") password = parse_int(v) != 0;
    else if (n == "autoselect") autoselect = parse_int(v) != 0;
    else return GuiObject::apply_param(n, v);
    return true;
}

void EditBox::set_text(const std::wstring& t) {
    text = t.substr(0, 0x7ffe - 2); // Edit's buffer (BUFSIZE - 1, its last char a terminator)
    ++text_rev;
    invalidate();
    // As Wasabi's Edit::setText: SetWindowTextW on its edit control, whose EN_CHANGE runs onEditUpdate (once the
    // edit is up; WeeAmp_2's presets set the layout code there, its layout.m rebuilds the bar in onEditUpdate)
    if (m_engine && m_engine->started()) {
        Ref<ScriptObject> keep(this);
        fire("oneditupdate");
    }
}

COLORREF EditBox::background() const {
    COLORREF c = RGB(0, 0, 0);
    if (m_engine) m_engine->skin().themed_color("wasabi.list.background", c, "Text");
    return c;
}

COLORREF EditBox::foreground() const {
    COLORREF c = RGB(0, 0, 0); // wasabi.list.text: the skin's, else Winamp's system color
    if (m_engine) m_engine->skin().themed_color("wasabi.list.text", c, "Text");
    return c;
}

void EditBox::edited(const std::wstring& t) {
    if (t == text) return;
    text = t;
    invalidate();
    fire("oneditupdate");
}

void EditBox::enter() {
    Ref<ScriptObject> keep(this);
    // Edit::onEnter: an mb_url edit opens its address in the minibrowser (ours: the host's, as navigateUrl)
    if (autourl && !text.empty() && m_engine) m_engine->host().navigate_url(text);
    fire("onenter");
}

void EditBox::abort() { fire("onabort"); }

void EditBox::idle() {
    if (idle_enabled) fire("onidleeditupdate");
}

void EditBox::paint(Surface& s, int a) {
    if (!m_engine || IsRectEmpty(&m_rect)) return;
    if (framed) {
        static const char* const ids[9] = {"top.left", "top", "top.right", "left", "center", "right", "bottom.left", "bottom", "bottom.right"};
        BitmapRef parts[9];
        for (int i = 0; i < 9; ++i) parts[i] = load_bmp(this, std::string("wasabi.objectframe.") + ids[i]);
        paint_grid(s, m_rect, parts, a);
    }
    const RECT box = box_rect();
    if (IsRectEmpty(&box)) return;
    const COLORREF bg = background();
    s.fill(box, premul(uint8_t(a), GetRValue(bg), GetGValue(bg), GetBValue(bg)));
    if (text.empty()) return;
    Text style(m_engine, cls::Text, nullptr);
    style.font = kEditStockFont; // the control's: EditWnd sets the stock ANSI_VAR_FONT (GDI, any skin format)
    style.color = foreground();
    style.valign = "top";
    style.wrap = multiline;
    style.antialias = false;
    std::wstring shown = password ? std::wstring(text.size(), L'*') : text;
    if (!multiline) {
        const size_t nl = shown.find_first_of(L"\r\n");
        if (nl != std::wstring::npos) shown.resize(nl);
    }
    // the control 1 px inside the box (EditWnd::onResize), its text at the control's top and cut at its bottom
    // (Bubble_Tea's 15 px colour edits lose the digits' last row)
    const RECT inner{box.left + 1, box.top + 1, box.right - 1, box.bottom - 1};
    if (IsRectEmpty(&inner)) return;
    s.push_clip(inner);
    m_engine->draw_text(s, inner, shown, style, a, 0);
    s.pop_clip();
}

// --- Menu -------------------------------------------------------------------------------------------------------

bool menu_supported(const std::string& m) {
    return m == "wa5:file" || m == "wa5:play" || m == "wa5:options" || m == "wa5:windows" || m == "wa5:help" ||
           m == "wa5:pe_file" || m == "wa5:pe_playlist" || m == "wa5:pe_sort" || m == "wa5:pe_help" || m == "wa5:ml_file" ||
           m == "wa5:ml_view" || m == "wa5:ml_help";
}

Menu::Menu(Engine* e, Group* parent) : GuiObject(e, cls::Menu, parent) {}

bool Menu::apply_param(const std::string& n, const std::string& v) {
    if (n == "menu") menu = to_lower(trim(v));
    else if (n == "menugroup") menugroup = v;
    else if (n == "next") next = v;
    else if (n == "prev") prev = v;
    else if (n == "normal") m_normal = v;
    else if (n == "hover") m_hover = v;
    else if (n == "down") m_down = v;
    else return GuiObject::apply_param(n, v);
    if (n == "normal" || n == "hover" || n == "down") update_objects();
    return true;
}

// GuiObject::findObject from the Menu: its group's objects, nested groups too
GuiObject* Menu::object(const std::string& id) const {
    if (id.empty()) return nullptr;
    for (Group* g = parent(); g; g = g->parent())
        if (GuiObject* o = g->find_object(id)) return o;
    return nullptr;
}

Menu* Menu::sibling(const std::string& id) const { return dynamic_cast<Menu*>(object(id)); }

// XuiMenu::updateObjects: normal while closed, down while open, hover while closed with the mouse over it
void Menu::update_objects() {
    if (GuiObject* o = object(m_normal)) o->set_visible(!m_spawned);
    if (GuiObject* o = object(m_down)) o->set_visible(m_spawned);
    if (GuiObject* o = object(m_hover)) o->set_visible(!m_spawned && m_in_area);
}

void Menu::on_init() { update_objects(); } // XuiMenu's DC_MENU_INIT

void Menu::set_spawned(bool on) {
    if (m_spawned == on) return;
    m_spawned = on;
    if (!on && m_engine) m_in_area = hovered;
    update_objects();
    fire(on ? "onopenmenu" : "onclosemenu");
}

void Menu::spawn() {
    if (m_engine && menu_supported(menu)) m_engine->host().open_menu(*this);
}

bool Menu::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b == MouseButton::left && alive()) spawn();
    return true;
}

void Menu::on_mouse_enter() {
    GuiObject::on_mouse_enter();
    m_in_area = true;
    update_objects();
}

void Menu::on_mouse_leave() {
    GuiObject::on_mouse_leave();
    m_in_area = false;
    update_objects();
}

// XuiMenu::onAction: "open" spawns it (a script's hotkey), "close" closes it
bool Menu::on_action(const std::string& action, const std::string&) {
    if (iequals(action, "open")) spawn();
    else if (iequals(action, "close")) {
        if (m_engine && m_spawned) m_engine->host().close_menu();
    } else return false;
    return true;
}

// --- playlist commands in a status bar -----------------------------------------------------------

const wchar_t* const status_command_names[5] = {L"Add", L"Rem", L"Sel", L"Misc", L"List"};

static GuiObject* first_layout_status(Group& g) {
    for (const auto& c : g.children) {
        if (c->is_a(cls::LayoutStatus) && to_lower(c->get_param("includeonly")).find("{system}") == std::string::npos) return c.get();
        if (auto* sub = dynamic_cast<Group*>(c.get()))
            if (GuiObject* o = first_layout_status(*sub)) return o;
    }
    return nullptr;
}

GuiObject* playlist_status(GuiObject& holder) {
    for (Group* g = holder.parent(); g; g = g->parent())
        if (GuiObject* o = first_layout_status(*g)) return o;
    return nullptr;
}

bool status_shows_command(const GuiObject& status, int k) {
    const std::string name = to_lower(narrow(status_command_names[k]));
    auto listed = [&](const std::string& list) {
        for (const std::string& n : split(to_lower(list), ';'))
            if (n == name) return true;
        return false;
    };
    if (listed(status.get_param("exclude"))) return false;
    const std::string only = status.get_param("includeonly");
    bool any = false;
    for (const std::string& n : split(only, ';')) any = any || !n.empty();
    return !any || listed(only);
}

// width of "j<label>j" * 11/10, at least 8, in FontInfo's default face at DEFAULT_BUTTON_TEXT_SIZE (ButtonWnd::getWidth)
static int status_button_width(Engine& e, int k) {
    Text st(&e, cls::Text, nullptr);
    st.font = "Arial";
    st.font_size = 14;
    return std::max(e.measure_text(std::wstring(L"j") + status_command_names[k] + L"j", st) * 11 / 10, 8);
}

RECT status_button_rect(Engine& e, const GuiObject& status, const RECT& client, int k) {
    if (!status_shows_command(status, k)) return RECT{};
    if (k < 4) {
        LONG x = client.left;
        for (int i = 0; i < k; ++i)
            if (status_shows_command(status, i)) x += status_button_width(e, i);
        return RECT{x, client.top, x + status_button_width(e, k), client.bottom};
    }
    return RECT{client.right - status_button_width(e, 4), client.top, client.right, client.bottom};
}

std::pair<int, int> status_button_span(Engine& e, const GuiObject& status) {
    int left = 0;
    for (int k = 0; k < 4; ++k)
        if (status_shows_command(status, k)) left += status_button_width(e, k);
    return {left, status_shows_command(status, 4) ? status_button_width(e, 4) : 0};
}

} // namespace wsz::modern
