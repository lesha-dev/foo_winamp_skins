#include "modern/objects.h"
#include "modern/engine.h"

#include <algorithm>
#include <cmath>

namespace wsz::modern {

// --- Timer -------------------------------------------------------------------------------------

Timer::Timer(Engine* e) : ScriptObject(e, cls::Timer) {}

Timer::~Timer() {
    if (m_engine && running) m_engine->unregister_timer(this);
}

void Timer::kill() {
    stop();
    ScriptObject::kill();
}

void Timer::start() {
    if (!m_engine || !alive()) return;
    running = true;
    // TimerMultiplexer::addTimer / distribute: into the slice delay / resolution after the next one to run;
    // low precision ones due delay ms from now.
    const double t = m_engine->now();
    const int d = std::max(delay, 0);
    lost = 0;
    last_ms = -1;
    if (d >= Engine::timer_max_delay_ms) {
        next_ms = static_cast<long long>(t * 1000.0) + d;
    } else {
        next_tick = m_engine->first_run_tick(t, (d / Engine::timer_resolution_ms) % Engine::timer_slices);
    }
    m_engine->register_timer(this);
}

void Timer::stop() {
    running = false;
    if (m_engine) m_engine->unregister_timer(this);
}

// --- Map / Region ------------------------------------------------------------------------------

int MapObject::value(int x, int y) const {
    if (!bmp || x < 0 || y < 0 || x >= bmp.width() || y >= bmp.height()) return -1;
    const uint32_t p = bmp.pixel(x, y);
    const uint32_t a = p >> 24;
    if (!a) return 0;
    // un-premultiply the red channel
    return int(((p >> 16) & 0xFF) * 255 / a);
}

bool MapObject::in_region(int x, int y) const {
    if (!bmp || x < 0 || y < 0 || x >= bmp.width() || y >= bmp.height()) return false;
    return (bmp.pixel(x, y) >> 24) != 0;
}

bool RegionObject::contains(int x, int y) const {
    x -= ox;
    y -= oy;
    if (x < 0 || y < 0 || x >= w || y >= h) return false;
    return mask[size_t(y) * w + x] != 0;
}

void RegionObject::load_alpha(const BitmapRef& b) {
    w = b ? b.width() : 0;
    h = b ? b.height() : 0;
    ox = oy = 0;
    mask.assign(size_t(std::max(w, 0)) * std::max(h, 0), 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) mask[size_t(y) * w + x] = (b.pixel(x, y) >> 24) ? 1 : 0;
}

// --- PopupMenu ---------------------------------------------------------------------------------

namespace {

HMENU build_menu(const PopupMenuObject& m) {
    HMENU h = CreatePopupMenu();
    for (const auto& it : m.items) {
        if (it.kind == 1) {
            AppendMenuW(h, MF_SEPARATOR, 0, nullptr);
        } else if (it.kind == 2) {
            auto* sub = static_cast<PopupMenuObject*>(it.sub.get());
            if (sub) AppendMenuW(h, MF_POPUP, reinterpret_cast<UINT_PTR>(build_menu(*sub)), it.text.c_str());
        } else {
            UINT flags = MF_STRING;
            if (it.checked) flags |= MF_CHECKED;
            if (it.disabled) flags |= MF_GRAYED;
            AppendMenuW(h, flags, UINT_PTR(it.id + 1), it.text.c_str());
        }
    }
    return h;
}

} // namespace

int PopupMenuObject::popup(int x, int y) {
    HMENU h = build_menu(*this);
    HWND owner = GetActiveWindow();
    if (!owner) owner = GetForegroundWindow();
    const int r = int(TrackPopupMenu(h, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, owner, nullptr));
    DestroyMenu(h);
    return r > 0 ? r - 1 : -1;
}

// --- Config ------------------------------------------------------------------------------------

ConfigAttributeObject::ConfigAttributeObject(Engine* e, ConfigItemObject* i, std::wstring n)
    : ScriptObject(e, cls::ConfigAttribute), item(i), name(std::move(n)) {
    if (!m_engine) return;
    data = m_engine->host().get_private(L"config:" + item->ident(), name, L"");
    // kept under the item's name before it was keyed by GUID
    if (data.empty() && item->ident() != item->name) data = m_engine->host().get_private(L"config:" + item->name, name, L"");
    loaded = data;
}

std::string ConfigAttributeObject::key() const { return cfg_key(narrow(item->ident()), narrow(name)); }

// The foobar2000 setting the attribute reads and writes, else "". A skin's own "Dock Windows" option (Winamp
// Modern's attribs.m, copied by cindy1, WTM, Copperdeck_II...) is meant to follow Options' "Enable docking", but
// its relay is compiled out (no script defines MAIN_ATTRIBS_MGR), so it does nothing in Winamp: ours is wired to
// docking by decision.
std::string ConfigAttributeObject::host_key() const {
    std::string k = key();
    if (cfg_attrib_supported(k)) return k;
    if (k.size() > 13 && k.compare(k.size() - 13, 13, ";dock windows") == 0) return cfg_docking;
    return {};
}

void ConfigAttributeObject::set(const std::wstring& v, bool notify) {
    if (key() == cfg_desktop_alpha || key() == cfg_text_ticker_speed) return; // fixed
    // foobar2000's own (Repeat, Shuffle, Always on top): set there, not stored with the skin's.
    if (const std::string hk = m_engine ? host_key() : std::string(); !hk.empty()) {
        int cur = 0;
        const int nv = _wtoi(v.c_str());
        if (m_engine->host().cfg_attrib(hk, cur) && cur == nv) return;
        data = v;
        m_engine->host().set_cfg_attrib(hk, nv);
        if (notify) m_engine->fire(this, "ondatachanged", nullptr, 0);
        if (declared && hk != key()) m_engine->sync_cfg_objects(); // cfgattrib= buttons linked to the skin's own
        return;
    }
    // Wasabi's Attribute::setDataNoCB announces every set, an equal value too: Winamp_Modern's Detach Video
    // (setData("1")) detaches again when the attribute already reads 1
    if (v == data) {
        if (notify && m_engine && !notifying) {
            Ref<ScriptObject> keep(this);
            if (declared) m_engine->sync_cfg_sliders(key());
            notifying = true;
            m_engine->fire(this, "ondatachanged", nullptr, 0);
            notifying = false;
        }
        return;
    }
    data = v;
    if (!declared) set_undeclared = true;
    if (m_engine) {
        m_engine->host().set_private(L"config:" + item->ident(), name, v);
        if (declared) m_engine->sync_cfg_sliders(key());
        if (notify) {
            Ref<ScriptObject> keep(this);
            const bool was = std::exchange(notifying, true);
            m_engine->fire(this, "ondatachanged", nullptr, 0);
            notifying = was;
        }
        if (declared) m_engine->sync_cfg_objects(); // cfgattrib= buttons linked to it
    }
}

std::wstring ConfigAttributeObject::get() const {
    if (key() == cfg_desktop_alpha) return L"1";
    if (key() == cfg_text_ticker_speed) return L"0.333333";
    if (key() == cfg_find_open_rect && data.empty()) return L"0"; // Wasabi's default
    int v = 0;
    if (const std::string hk = m_engine ? host_key() : std::string(); !hk.empty() && m_engine->host().cfg_attrib(hk, v))
        return std::to_wstring(v);
    return data;
}

// The name as given, else without the spaces around it: cfgattrib keys come trimmed (cfg_key), and a skin's
// attribute may end in a space (Ebonite's notifier "Alpha Fade ", its fade-out options; "Alpha Fade" fades in).
ConfigAttributeObject* ConfigItemObject::find(const std::wstring& n) const {
    for (const auto& a : attrs)
        if (_wcsicmp(a->name.c_str(), n.c_str()) == 0) return a.get();
    auto trimmed = [](const std::wstring& s) {
        const size_t b = s.find_first_not_of(L" \t"), en = s.find_last_not_of(L" \t");
        return b == std::wstring::npos ? std::wstring() : s.substr(b, en - b + 1);
    };
    const std::wstring tn = trimmed(n);
    for (const auto& a : attrs)
        if (_wcsicmp(trimmed(a->name).c_str(), tn.c_str()) == 0) return a.get();
    return nullptr;
}

namespace {
std::wstring lower_trim(std::wstring s) {
    const size_t b = s.find_first_not_of(L" \t"), en = s.find_last_not_of(L" \t");
    s = b == std::wstring::npos ? std::wstring() : s.substr(b, en - b + 1);
    for (auto& c : s) c = towlower(c);
    return s;
}
// Winamp's own items scripts get by name (gen_ff, Wasabi api/config)
std::wstring winamp_item_guid(const std::wstring& lname) {
    if (lname == L"options") return L"{280876cf-48c0-40bc-8e86-73ce6bb462e5}";
    if (lname == L"playlist editor") return L"{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}";
    if (lname == L"skins and ui tweaks") return L"{9149c445-3c30-4e04-8433-5a518ed0fdde}";
    if (lname == L"custom optionsmenu items") return L"{1828d28f-78dd-4647-8532-eba504b8fc04}";
    return {};
}
} // namespace

ConfigItemObject* config_item(Engine& e, const std::wstring& name_or_guid, bool create, const std::wstring& guid) {
    const std::wstring key = lower_trim(name_or_guid), g = lower_trim(guid);
    auto find = [&](const std::wstring& k) -> ConfigItemObject* {
        if (k.empty()) return nullptr;
        for (const auto& [mk, o] : e.config_items) {
            auto* item = static_cast<ConfigItemObject*>(o.get());
            if (lower_trim(item->name) == k || lower_trim(item->guid) == k) return item;
        }
        return nullptr;
    };
    ConfigItemObject* item = find(key);
    if (!item) item = find(g);
    if (!item) item = find(winamp_item_guid(key));
    if (item) {
        // got by GUID first, then made with its name (or the other way round): one item, as in Winamp
        if (item->guid.empty() && !g.empty() && g.front() == L'{') item->guid = g;
        if (lower_trim(item->name) == lower_trim(item->guid) && key != lower_trim(item->guid)) item->name = name_or_guid;
        return item;
    }
    if (!create) return nullptr;
    std::wstring ig = !g.empty() && g.front() == L'{' ? g : key.size() && key.front() == L'{' ? key : winamp_item_guid(key);
    item = new ConfigItemObject(&e, name_or_guid, ig);
    e.config_items[key + L"|" + ig] = item;
    return item;
}

bool skin_declares_options(Engine& e) {
    const ConfigItemObject* item = config_item(e, L"{1828d28f-78dd-4647-8532-eba504b8fc04}", false);
    if (!item) return false;
    for (const auto& a : item->attrs)
        if (a->declared) return true;
    return false;
}

// --- Wasabi stand-ins --------------------------------------------------------------------------

// A cfgattrib= checkbox reads its config item when made (Wasabi's CheckBox: onReloadConfig at init), not only at the
// UI's later sync: Moonkore's "Toggle Desktopalpha" is ticked from the start, in the harness too.
void WasabiObject::on_init() {
    if (int v = 0; !cfgattrib.empty() && m_engine && m_engine->cfg_get(cfgattrib, v)) checked = checked_by(v);
}

bool WasabiObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "text" || n == "label") text = widen(v);
    else if (n == "action") action = to_lower(v);
    else if (n == "param") param = v;
    else if (n == "action_target") return true; // read when clicked (Engine::run_action)
    else if (n == "checked") checked = parse_bool(v);
    else if (kind == "checkbox" && n == "radioid") radioid = trim(v);
    else if (kind == "checkbox" && n == "radioval") radioval = v, use_radioval = true;
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

int WasabiObject::auto_height() const { return 16; }

// A check box or radio button drawn as Winamp's wasabi.checkbox.group / wasabi.radiobutton.group (the skin has the
// check art; Winamp's system skin always does). Without it ours, the flat look.
bool WasabiObject::skinned_checkbox() const {
    return kind == "checkbox" && m_engine && m_engine->skin().bitmap(radioid.empty() ? "wasabi.button.checkbox" : "wasabi.button.radio");
}

// The group's checkbox.text: a Wasabi:Text (Tahoma 14 white unless the skin restyles wasabi.text.group), wrapped, from 14,2, 14 tall, w="-14" relatw="1"; the
// skin's redefinition of the group (inherit_content="1") can move and restyle it with sendparams. Returns its
// x, y, w, h (in left, top, right, bottom).
RECT WasabiObject::checkbox_text_style(Text& style) const {
    style.font = "Tahoma";
    style.font_size = 14;
    style.set_param("color", "white"); // the color id: a skin may redefine it (XForces: black)
    style.wrap = true;
    style.valign = "top";
    RECT t{14, 2, -14, 14};
    // checkbox.text is a Wasabi:Text: the skin's wasabi.text.group text styles it first (Biohazard_V2: worldofwater,
    // 167,213,255), then the checkbox group's own params
    for (const auto& [k, v] : m_engine->groupdef_object_params("wasabi.text.group", "wasabi.text"))
        if (k != "x" && k != "y" && k != "w" && k != "h" && k != "relatx" && k != "relaty" && k != "relatw" && k != "relath" &&
            k != "display" && k != "text" && k != "default")
            style.set_param(k, v);
    const std::string gid = radioid.empty() ? "wasabi.checkbox.group" : "wasabi.radiobutton.group";
    for (const auto& [k, v] : m_engine->groupdef_object_params(gid, "checkbox.text")) {
        if (k == "x") t.left = parse_int(v);
        else if (k == "y") t.top = parse_int(v);
        else if (k == "w") t.right = parse_int(v);
        else if (k == "h") t.bottom = parse_int(v);
        else if (k != "id" && k != "relatx" && k != "relaty" && k != "relatw" && k != "relath" && k != "default") style.set_param(k, v);
    }
    return t;
}

// No w given: the group's autowidthsource="checkbox.text" (Wasabi's Group::getWidthBasedOn): the text's own width
// less its relative w (-14), so 14 more (Ebonite's colour changer check boxes, none with a width). Ours: box and gap.
int WasabiObject::auto_width() const {
    if (kind != "checkbox" || !m_engine) return 0;
    Text style(m_engine, cls::Text, nullptr);
    const RECT t = checkbox_text_style(style);
    style.text = text;
    return style.auto_width() - t.right;
}

// The group's checkbox.text, as its Wasabi:Text paints
void WasabiObject::paint_checkbox_text(Surface& s, int a) const {
    if (text.empty()) return;
    // disabled: each window between the checkbox and the drawn text paints at 0.6 (BaseWnd::getPaintingAlpha),
    // the checkbox's own in a; its group, the Wasabi:Text and the Text inside it 0.6 more each (CardiumII's
    // notifier options, disabled by hakot.m: their text at 13% in Winamp)
    if (!is_enabled()) a = a * 216 / 1000;
    const RECT r = m_rect;
    Text style(m_engine, cls::Text, nullptr);
    const RECT t = checkbox_text_style(style); // w relative to the box (relatw="1")
    // through the color theme as a Text paints (Text::paint): a skin color by its own gamma group (Ebonite's
    // color="lcdtext", lcdstuff: its colour changer's "Change Text"), else filtered as "Text"
    if (COLORREF c = style.color; !style.color_param.empty() && m_engine->skin().themed_color(style.color_param, c, "")) style.color = c;
    else style.color = m_engine->skin().filter_color(style.color, "Text");
    // One line: the group takes the text's own width when it is set, whatever w= says (Group::autoResize on
    // AUTOWHCHANGED, autowidthsource="checkbox.text"), so wrap="1" never breaks it. Winamp then cuts it at the
    // box's edge (Abducted's 80 px wide "Enable Desktop Alpha": "Enable Deskt"); ours shows it whole, by
    // decision.
    style.wrap = false;
    // the Text draws 2 px in from its left (Text::onPaint: r.left + 2)
    style.text = text;
    const LONG tl = r.left + t.left + 2, tr = std::max<LONG>(r.right + t.right + t.left, tl + style.auto_width());
    const RECT own_clip = s.clip();
    s.set_clip(s.outer_clip()); // past the object's own rect, within its parent's
    m_engine->draw_text(s, RECT{tl, r.top + t.top, tr, r.top + t.top + t.bottom}, text, style, a, 0, true);
    s.set_clip(own_clip);
}

void WasabiObject::paint(Surface& s, int a) {
    // Plain flat look: only interactive kinds draw anything; frames and titlebars stay transparent.
    // Our colors through the color theme: faces in "Buttons", text in "Text".
    auto themed = [&](COLORREF c, const char* group) { return m_engine ? m_engine->skin().filter_color(c, group) : c; };
    // ours, the system skin's wsz.* colors
    auto own = [&](const char* cid) {
        COLORREF c = RGB(0, 0, 0);
        if (m_engine) m_engine->skin().color(cid, c);
        return c;
    };
    auto pm = [](int opacity, COLORREF c) { return premul(uint8_t(opacity), GetRValue(c), GetGValue(c), GetBValue(c)); };
    const bool radio = kind == "checkbox" && !radioid.empty();
    if (skinned_checkbox()) {
        // Winamp's wasabi.checkbox.group: an 11x11 object frame at 2,4, the check button (checkbox.toggle) at 4,6
        // and a Wasabi:Text (checkbox.text: Tahoma 14, white) from 14,2, 14 tall. A radio button's
        // wasabi.radiobutton.group: the radio.background layer at 2,4 and radio.background.display at 3,5 instead
        // of the frame, the same toggle and text. The skin's redefinition of the group (inherit_content="1") can
        // move them and restyle the text with sendparams (EMP's black radio texts).
        const SkinData& skin = m_engine->skin();
        const RECT r = m_rect;
        const std::string gid = radio ? "wasabi.radiobutton.group" : "wasabi.checkbox.group";
        auto place = [&](const std::string& oid, int x, int y, int w, int h) {
            RECT p{x, y, w, h};
            for (const auto& [k, v] : m_engine->groupdef_object_params(gid, oid)) {
                if (k == "x") p.left = parse_int(v);
                else if (k == "y") p.top = parse_int(v);
                else if (k == "w") p.right = parse_int(v);
                else if (k == "h") p.bottom = parse_int(v);
            }
            return p;
        };
        if (radio) {
            for (const auto& [oid, img, x, y] : {std::tuple{"radio.background", "wasabi.button.radio.background", 2, 4},
                                                 std::tuple{"radio.background.display", "wasabi.button.radio.background.display", 3, 5}}) {
                const RECT p = place(oid, x, y, 0, 0);
                if (BitmapRef b = skin.bitmap(img)) s.draw(b, RECT{r.left + p.left, r.top + p.top, r.left + p.left + b.width(), r.top + p.top + b.height()}, a);
            }
        } else {
            static const char* const parts[9] = {"top.left", "top", "top.right", "left", "center", "right", "bottom.left", "bottom", "bottom.right"};
            BitmapRef frame[9];
            for (int i = 0; i < 9; ++i) frame[i] = skin.bitmap(std::string("wasabi.objectframe.") + parts[i]);
            const RECT p = place("wasabi.objectframe.group", 2, 4, 11, 11);
            paint_grid(s, RECT{r.left + p.left, r.top + p.top, r.left + p.left + p.right, r.top + p.top + p.bottom}, frame, a);
        }
        const std::string img = radio ? "wasabi.button.radio" : "wasabi.button.checkbox";
        BitmapRef b = checked ? skin.bitmap(img + ".pressed") : BitmapRef{};
        if (!b) b = skin.bitmap(img);
        const RECT tp = place("checkbox.toggle", 4, 6, 0, 0);
        s.draw(b, RECT{r.left + tp.left, r.top + tp.top, r.left + tp.left + b.width(), r.top + tp.top + b.height()}, a);
        paint_checkbox_text(s, a);
    } else if (kind == "checkbox") {
        const RECT box{m_rect.left, m_rect.top + 2, m_rect.left + 12, m_rect.top + 14};
        s.fill(box, pm(a, themed(own("wsz.checkbox.box"), "buttons")));
        // checked: our check mark (parts' wsz.checkbox.mark, centred), a square without it
        if (BitmapRef mark = checked && m_engine ? m_engine->skin().bitmap("wsz.checkbox.mark") : BitmapRef{}) {
            const int mx = box.left + (12 - mark.width()) / 2, my = box.top + (12 - mark.height()) / 2;
            s.draw(mark, RECT{mx, my, mx + mark.width(), my + mark.height()}, a);
        } else if (checked)
            s.fill(RECT{box.left + 3, box.top + 3, box.right - 3, box.bottom - 3}, pm(a, themed(own("wsz.checkbox.check"), "buttons")));
        // only the box is ours (Winamp's is its own art): the text is the checkbox group's, as with the skin's art
        // (Capped: Winamp's Wasabi:Text, Tahoma 14 white)
        if (m_engine) paint_checkbox_text(s, a);
    } else if (kind == "text") {
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial";
            style.font_size = 13;
            style.color = own("wsz.label.text");
            m_engine->draw_text(s, m_rect, text, style, a, 0);
        }
    }
}

bool WasabiObject::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    pressed = b == MouseButton::left;
    down_inside = pressed;
    invalidate();
    return kind == "checkbox";
}

void WasabiObject::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    const bool inside = pressed && hit(p);
    if (inside != down_inside) {
        down_inside = inside;
        invalidate();
    }
}

void WasabiObject::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    down_inside = false;
    invalidate();
    if (!pressed || !hit(p)) {
        pressed = false;
        return;
    }
    pressed = false;
    if (kind == "checkbox") {
        // Linked to a config item we don't have: stays as it is.
        if (!cfgattrib.empty() && (!m_engine || !m_engine->cfg_known(cfgattrib) || cfgattrib == cfg_desktop_alpha)) return;
        // CheckBox::toggle: a checked radio button stays checked
        if (!radioid.empty() && checked) return;
        checked = !checked;
        invalidate();
        if (!cfgattrib.empty() && (checked || radioid.empty()))
            m_engine->cfg_set(cfgattrib, use_radioval ? parse_int(radioval) : checked ? 1 : 0);
        // its RadioGroup (TOGGLE): the group's other radio buttons off
        if (!radioid.empty() && parent())
            for (const auto& c : parent()->children)
                if (auto* w = dynamic_cast<WasabiObject*>(c.get()); w && w != this && w->kind == "checkbox" && iequals(w->radioid, radioid) && w->checked) {
                    w->checked = false;
                    w->invalidate();
                    w->fire("ontoggle", {Value::of_int(0)});
                }
        fire("ontoggle", {Value::of_int(checked ? 1 : 0)});
    }
}

// --- CustomObject --------------------------------------------------------------------------------

void CustomObject::on_init() {
    Group::on_init();
    m_inited = true;
}

bool CustomObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "groupid") {
        set_content(v);
        return true;
    }
    return GuiObject::apply_param(n, v); // a GuiObjectWnd: no group params of its own
}

void CustomObject::set_content(const std::string& gid) {
    if (!m_engine) return;
    group_id = trim(gid);
    // the old content goes (its scripts unloaded when they ran)
    const bool live = m_inited && m_engine->started();
    for (auto& c : children)
        if (auto* g = dynamic_cast<Group*>(c.get()); g && live) m_engine->stop_scripts(*g);
    for (auto& c : children) c->kill();
    children.clear();
    if (const XmlNode* def = group_id.empty() ? nullptr : m_engine->groupdef(group_id)) {
        Ref<Group> g(new Group(m_engine, cls::Group, this));
        g->groupdef_id = to_lower(group_id);
        g->tag = "group";
        for (const auto& [k, v] : def->attrs)
            if (k != "id" && k != "xuitag") g->set_param(k, v);
        m_engine->fill_group(*g, *def);
        for (const char* p : {"x", "y", "w", "h"}) g->set_param(p, "0");
        g->set_param("relatw", "1");
        g->set_param("relath", "1");
        g->on_init();
        children.push_back(g);
        // made while the window runs: placed and its scripts started now (at load: with the window's)
        if (live) {
            g->update_rect(m_rect);
            m_engine->start_scripts(*g);
        }
    }
    invalidate();
}

// --- Wasabi:DropDownList --------------------------------------------------------------------------

namespace {
int ddl_id_gen = 0; // DDLEntry::id_gen: one counter for every dropdown
int ddl_cmp(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()); }
} // namespace

void DropDownListObject::build() {
    if (m_built || !m_engine) return;
    m_built = true;
    // onInit: abstract_setContent(wasabi.dropdownlist.main.group), then EmbeddedXuiObject::onNewContent hands the
    // params kept so far to the embedded text
    if (const XmlNode* def = m_engine->groupdef("wasabi.dropdownlist.main.group")) m_engine->fill_group(*this, *def);
    if (GuiObject* t = find_object("dropdownlist.text"))
        for (const auto& [k, v] : m_forward) t->set_param(k, v);
    m_forward.clear();
    update_text();  // abstract_onNewContent: updateTextInControl(getSelectedText())
    reload_config(); // onReloadConfig at init
}

bool DropDownListObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "items") set_items(widen(v));
    else if (n == "select") select_item(find_item(widen(v)));
    else if (n == "listheight") list_height = parse_int(v);
    else if (n == "maxitems") max_items = parse_int(v);
    else if (n == "feed" || n == "antialias") {
    } else if (GuiObject::apply_param(n, v)) {
        return true;
    } else if (GuiObject* t = m_built ? find_object("dropdownlist.text") : nullptr) {
        t->set_param(n, v); // EmbeddedXuiObject::onUnknownXuiParam
    } else {
        m_forward.emplace_back(n, v);
    }
    return true;
}

int DropDownListObject::add_item(const std::wstring& t) {
    // PtrListInsertSorted (SortDDLEntries: WCSICMP)
    const auto at = std::upper_bound(items.begin(), items.end(), t, [](const std::wstring& a, const Item& b) { return ddl_cmp(a, b.text) < 0; });
    Item it;
    it.text = t;
    it.id = ddl_id_gen++;
    items.insert(at, it);
    return it.id;
}

void DropDownListObject::del_item(int id) {
    for (auto it = items.begin(); it != items.end(); ++it)
        if (it->id == id) {
            items.erase(it);
            break;
        }
}

void DropDownListObject::delete_all() {
    items.clear();
    selected = -1;
}

void DropDownListObject::set_items(const std::wstring& v) {
    // setItems: ParamParser (';'-separated, empty ones skipped), then selectDefault (onReloadConfig)
    delete_all();
    size_t p = 0;
    while (p <= v.size()) {
        const size_t e = std::min(v.find(L';', p), v.size());
        if (e > p) add_item(v.substr(p, e - p));
        p = e + 1;
    }
    reload_config();
}

int DropDownListObject::find_item(const std::wstring& t) const {
    for (const auto& it : items)
        if (ddl_cmp(it.text, t) == 0) return it.id;
    return -1;
}

std::wstring DropDownListObject::item_text(int id) const {
    for (const auto& it : items)
        if (it.id == id) return it.text;
    return {};
}

std::wstring DropDownListObject::selected_text() const { return selected == -1 ? noitemtext : item_text(selected); }

void DropDownListObject::update_text() {
    // updateTextInControl: C_Text::setText on dropdownlist.text ("" shows its display / default again)
    auto* t = dynamic_cast<Text*>(find_object("dropdownlist.text"));
    if (!t) return;
    const std::wstring s = selected_text();
    if (t->text == s) return;
    t->text = s;
    t->invalidate();
    t->notify_text_changed();
}

void DropDownListObject::select_item(int id, bool hover) {
    // selectItem: always (no same-id test), then onSelect: the text, the cfgattrib (not while hovering or reloading
    // it), the script's onSelect
    selected = id;
    update_text();
    if (!m_no_cfg_event && !hover && !cfgattrib.empty() && m_engine) m_engine->cfg_set_string(cfgattrib, selected == -1 ? std::wstring() : selected_text());
    fire("onselect", {Value::of_int(id), Value::of_int(hover ? 1 : 0)});
}

void DropDownListObject::set_no_item_text(const std::wstring& t) {
    noitemtext = t;
    if (selected == -1) update_text();
}

void DropDownListObject::reload_config() {
    // updateTextFromConfig: the config value selected when it's another item's text
    std::wstring val;
    if (cfgattrib.empty() || !m_engine || !m_engine->cfg_get_string(cfgattrib, val)) return;
    if (ddl_cmp(val, selected_text()) == 0) return;
    const int id = find_item(val);
    if (id == -1) return;
    m_no_cfg_event = true;
    select_item(id);
    m_no_cfg_event = false;
}

void DropDownListObject::open_list() {
    if (!m_engine || items.empty()) return;
    Ref<PopupMenuObject> menu(new PopupMenuObject(m_engine));
    for (int i = 0; i < int(items.size()); ++i) {
        PopupMenuObject::Item it;
        it.text = items[i].text;
        it.id = i;
        it.checked = items[i].id == selected;
        menu->items.push_back(it);
    }
    // under the dropdown, as Winamp's list opens (r.top = r.bottom)
    Layout* l = layout();
    const double f = m_engine->host().dpi_scale() * m_engine->scale(l);
    const int sx = (l ? l->screen_x : 0) + int(std::lround(m_rect.left * f));
    const int sy = (l ? l->screen_y : 0) + int(std::lround(m_rect.bottom * f));
    Ref<ScriptObject> keep(this);
    const int r = menu->popup(sx, sy);
    if (r >= 0 && r < int(items.size()) && alive()) select_item(items[r].id);
}

GuiObject* DropDownListObject::hit_child(POINT p) {
    // DDLClicksCallback: the text and the button open the list
    GuiObject* c = Group::hit_child(p);
    if (c && (c == find_object("dropdownlist.text") || c == find_object("dropdownlist.button"))) return this;
    return c;
}

bool DropDownListObject::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b == MouseButton::left) open_list();
    return true;
}

// --- Wasabi:TitleBox / Wasabi:TabSheet -----------------------------------------------------------

bool WasabiContainer::apply_param(const std::string& n, const std::string& v) {
    if (n == "title") {
        title = widen(v);
        update_title();
        invalidate();
        return true;
    }
    if (kind == "titlebox" && n == "suffix") {
        suffix = widen(v);
        update_title();
        invalidate();
        return true;
    }
    if (n == "content" || n == "children") return true; // used by build()
    // Not parameters of Winamp's TitleBox / TabSheet (nor of GuiObjectWnd): ignored there too.
    if ((kind == "titlebox" && n == "color") || (kind == "tabsheet" && n == "border")) return true;
    if (kind == "tabsheet" && n == "windowtype") {
        windowtype = to_lower(trim(v));
        return true;
    }
    if (kind == "tabsheet" && n == "type") {
        type = parse_int(v);
        return true;
    }
    return Group::apply_param(n, v);
}

int WasabiContainer::auto_width() const {
    return kind == "titlebox" && content_w != INT_MIN ? content_w + 16 : Group::auto_width();
}

int WasabiContainer::auto_height() const {
    return kind == "titlebox" && content_h != INT_MIN ? content_h + 23 : Group::auto_height();
}

void WasabiContainer::build() {
    if (!m_engine) return;
    auto add_page = [&](const std::string& gid, int left, int top, int pw, int ph) -> Group* {
        const XmlNode* def = m_engine->groupdef(trim(gid));
        if (!def) return nullptr;
        Ref<Group> g(new Group(m_engine, cls::Group, this));
        g->groupdef_id = to_lower(trim(gid));
        g->tag = "group";
        g->id = trim(gid); // made by its groupdef id (group_create): findObject finds the page by it (D-Shock's configure.general)
        for (const auto& [k, v] : def->attrs)
            if (k != "id" && k != "xuitag") g->set_param(k, v);
        m_engine->fill_group(*g, *def);
        if (kind == "titlebox") { // Group::getPreferences: its autoheightsource's size, else its own (groupdef) size
            content_w = g->size_based_on(true) != INT_MIN || !g->w_set ? g->auto_width() : g->w;
            content_h = g->size_based_on(false) != INT_MIN || !g->h_set ? g->auto_height() : g->h;
        }
        g->set_param("x", std::to_string(left));
        g->set_param("y", std::to_string(top));
        g->set_param("w", std::to_string(pw));
        g->set_param("h", std::to_string(ph));
        g->set_param("relatw", "1");
        g->set_param("relath", "1");
        g->on_init();
        children.push_back(g);
        return g.get();
    };
    if (kind == "titlebox") {
        // TitleBox::onInit: the title groups (their content groups, by id) before the content. Only for skins
        // defining the left or right one (Copperdeck II's pill); other skins' boxes are drawn natively (paint).
        const SkinData& skin = m_engine->skin();
        if (skin.groupdef("wasabi.titlebox.left.group") || skin.groupdef("wasabi.titlebox.right.group")) {
            static const char* const ids[3] = {"wasabi.titlebox.left.group", "wasabi.titlebox.center.group", "wasabi.titlebox.right.group"};
            for (int i = 0; i < 3; ++i) {
                const XmlNode* def = m_engine->groupdef(ids[i]);
                if (!def) continue;
                Ref<Group> g(new Group(m_engine, cls::Group, this));
                g->groupdef_id = ids[i];
                g->tag = "group";
                // fillGroup: its own params, then those of each ancestor it inherits params from, the farthest
                // one's winning (Winamp's own left group's w="6" over Copperdeck II's w="0")
                std::vector<const XmlNode*> chain{def};
                for (const XmlNode* d = def; d && chain.size() < 16;) {
                    int flags = 0;
                    const XmlNode* prior = m_engine->groupdef_prior(*d, flags);
                    if (prior && (flags & 4)) chain.push_back(prior);
                    d = prior;
                }
                for (const XmlNode* d : chain)
                    for (const auto& [k, v] : d->attrs)
                        if (k != "id" && k != "xuitag" && k.rfind("inherit_", 0) != 0) g->set_param(k, v);
                // Group::getPreferences: a w / h given (not relative) is the size, else the autowidthsource's
                title_fixed[i][0] = g->w_set && g->rw == 0 ? g->w : INT_MIN;
                title_fixed[i][1] = g->h_set && g->rh == 0 ? g->h : INT_MIN;
                m_engine->fill_group(*g, *def);
                g->on_init();
                children.push_back(g);
                title_groups[i] = g.get();
            }
            update_title();
        }
        add_page(get_param("content"), 8, 16, -16, -23); // Winamp's titlebox.content placement
    } else {
        // type 2: the stack bar (its groupdef's default_h tall) over pages without a border
        // (wasabi.tabsheet.content.noborder); else under the tab bar, inside the 2 px side borders and
        // down to the bottom (wasabi.tabsheet.content: content x=2 y=2 w=-4 h=-2).
        RECT pr{2, tab_h + 2, -4, -tab_h - 2};
        if (type == 2) {
            const XmlNode* def = m_engine->groupdef("wasabi.buttonbar.stack");
            stack_h = def ? std::max(0, parse_int(m_engine->groupdef_param(*def, "default_h", "18"))) : 0;
            if (def) {
                stack_bar = add_page("wasabi.buttonbar.stack", 0, 0, 0, 0);
                // TabSheet::onResize: the bar 1 px taller than its height, its last row under the pages (drawn
                // after it): Shark_by_HH's sidecar shows the bar's bottom edge a row lower
                stack_bar->set_param("h", std::to_string(stack_h + 1));
                stack_bar->set_param("relath", "0");
            }
            pr = RECT{0, stack_h, 0, -stack_h};
        }
        auto add = [&](Group* g, std::wstring name) {
            if (!g) return;
            pages.push_back(g);
            tab_names.push_back(std::move(name));
            g->visible = pages.size() == 1;
        };
        for (const auto& gid : split(get_param("children"), ';')) {
            if (trim(gid).empty()) continue;
            const XmlNode* def = m_engine->groupdef(trim(gid));
            add(add_page(gid, pr.left, pr.top, pr.right, pr.bottom), widen(def ? def->get("name", trim(gid)) : trim(gid)));
        }
        // TypeSheet::load: the windows the player makes for that type; gen_ff makes one PlDir for "plsc"
        // (named "Playlists"), none for any other.
        if (windowtype == "plsc") {
            Ref<Group> g(new Group(m_engine, cls::Group, this));
            g->tag = "group";
            for (const auto& [k, v] : std::initializer_list<std::pair<const char*, int>>{
                     {"x", pr.left}, {"y", pr.top}, {"w", pr.right}, {"h", pr.bottom}, {"relatw", 1}, {"relath", 1}})
                g->set_param(k, std::to_string(v));
            Ref<PlaylistsList> list(new PlaylistsList(m_engine, g.get()));
            list->tag = "pldir";
            for (const char* k : {"x", "y", "w", "h"}) list->set_param(k, "0");
            for (const char* k : {"relatw", "relath"}) list->set_param(k, "1");
            g->children.push_back(list);
            g->on_init();
            children.push_back(g);
            add(g.get(), L"Playlists");
        }
        update_stack_label();
    }
}

void WasabiContainer::update_title() {
    if (!title_groups[0] && !title_groups[1] && !title_groups[2]) return;
    // TitleBox::setSubContent: the title and suffix on the center group's titlebox.text (the content's name and
    // the fallbacks for a title-less box aside)
    if (title_groups[1] && !title.empty())
        if (GuiObject* t = title_groups[1]->find_object("titlebox.text")) {
            if (auto* tx = dynamic_cast<Text*>(t); tx && tx->text != title + suffix) { // C_Text::setText
                tx->text = title + suffix;
                tx->invalidate();
                tx->notify_text_changed();
            }
        }
    // TitleBox::onResize: left and center as wide as they want, right to the end, each as tall as it wants
    int x = 0;
    for (int i = 0; i < 3; ++i) {
        Group* g = title_groups[i];
        if (!g) continue;
        g->based_w = g->based_h = INT_MIN;
        const int w = title_fixed[i][0] != INT_MIN ? title_fixed[i][0] : g->auto_width();
        const int h = title_fixed[i][1] != INT_MIN ? title_fixed[i][1] : g->auto_height();
        for (const auto& [k, v] : std::initializer_list<std::pair<const char*, int>>{
                 {"x", x}, {"y", 0}, {"w", i < 2 ? w : -x}, {"h", h}, {"relatx", 0}, {"relaty", 0}, {"relatw", i < 2 ? 0 : 1}, {"relath", 0}})
            g->set_param(k, std::to_string(v));
        if (i < 2) x += w;
        if (m_rect.right > m_rect.left) g->update_rect(m_rect);
    }
}

void WasabiContainer::update_stack_label() {
    if (!stack_bar) return;
    // ButtBar::setGroupLabel: the shown page's name in the bar's buttonbar.text
    if (GuiObject* t = stack_bar->find_object("buttonbar.text"))
        t->set_param("text", current_tab < int(tab_names.size()) ? narrow(tab_names[current_tab]) : std::string());
}

void WasabiContainer::select_tab(int i) {
    if (i < 0 || i >= int(pages.size()) || i == current_tab) return;
    current_tab = i;
    // TabSheet::activateChild: the new page setVisible(TRUE), then the old ones FALSE (onSetVisible for their shown
    // objects: Mercury's ColorThemes:List scrolls to the current theme as its page shows)
    const std::vector<Group*> ps = pages;
    if (ps[i]->alive()) ps[i]->set_visible(true);
    for (int k = 0; k < int(ps.size()); ++k)
        if (k != i && ps[k]->alive()) ps[k]->set_visible(false);
    update_stack_label();
    invalidate();
}

void WasabiContainer::paint(Surface& s, int a) {
    // TitleBox::setSubContent: the title with the suffix after it (a title-less box's fallback names aside)
    const std::wstring label = title.empty() ? title : title + suffix;
    const uint8_t al = uint8_t(a);
    const RECT r = m_rect;
    Text style(m_engine, cls::Text, nullptr);
    style.font = "Arial";
    style.font_size = 13;
    style.color = RGB(0, 0, 0);
    style.valign = "center";
    // A TitleBox's label: the Text of wasabi.titlebox.center.group's titlebox.text (the skin's, e.g. Mini_Me's
    // black Tahoma 13), else Winamp's system one: Tahoma 14 in wasabi.text.color, 1 px above the box. Also
    // without the skin's wasabi.groupbox art (Winamp then draws its own system art).
    int ly = -1;
    // the title groups made for real (build): they draw the top edge and the label; the frame's sides and bottom
    // (wasabi.titlebox's layers) stay ours
    const bool real_title = title_groups[0] || title_groups[1] || title_groups[2];
    if (kind == "titlebox" && m_engine && !real_title) {
        std::string lfont = "Tahoma", lcolor = "wasabi.text.color";
        int lsize = 14;
        bool has_h = false;
        // its content as Winamp builds it (inherit_content="1" redefinitions passing sendparams to it: 666HIM666's)
        for (const auto& [k, v] : m_engine->groupdef_object_params("wasabi.titlebox.center.group", "titlebox.text")) {
            if (k == "font") lfont = v;
            else if (k == "fontsize") lsize = parse_int(v);
            else if (k == "color") lcolor = v;
            else if (k == "y") ly = parse_int(v);
            else if (k == "h" || k == "relath") has_h = true;
            else if (k == "bold" || k == "italic" || k == "shadowcolor" || k == "shadowx" || k == "shadowy") style.set_param(k, v); // Quinto_5.4's bold titles
        }
        style.font = lfont;
        style.font_size = lsize;
        // a redefinition whose Text has no h (Quinto_5.4's): as tall as its text (Wasabi's Win32 renderer: the cell + 2),
        // so not centred in the 13 px group, and drawn 1 px below its y as that renderer does
        if (!has_h && !m_engine->groupdef_object_params("wasabi.titlebox.center.group", "titlebox.text").empty()) {
            style.valign = "top";
            ++ly;
        }
        COLORREF tc = RGB(0, 0, 0);
        if (!m_engine->skin().themed_color(lcolor, tc, "text")) {
            tc = RGB(0, 0, 0);
            m_engine->skin().color(lcolor, tc);
            tc = m_engine->skin().filter_color(tc, "text");
        }
        style.color = tc;
    }
    if (kind == "titlebox" && m_engine && m_engine->skin().bitmap("wasabi.groupbox.top.left")) {
        // Winamp's TitleBox from the skin's wasabi.groupbox.* bitmaps: 3 px corners, sides from 9 px down,
        // the top line 6 px down, broken by the title (Tahoma 14, wasabi.text.color) 6 px from the left.
        const SkinData& skin = m_engine->skin();
        auto bmp = [&](const char* part) { return skin.bitmap(std::string("wasabi.groupbox.") + part); };
        auto put = [&](const char* part, RECT d) {
            if (BitmapRef b = bmp(part); b && d.right > d.left && d.bottom > d.top) s.draw(b, d, a);
        };
        const BitmapRef tl = bmp("top.left"), tr = bmp("top.right"), bl = bmp("bottom.left"), br = bmp("bottom.right");
        const BitmapRef lt = bmp("left"), rt = bmp("right"), bt = bmp("bottom"), tp = bmp("top");
        put("bottom", RECT{r.left + 3, r.bottom - 3, r.right - 3, r.bottom - 3 + bt.height()});
        put("left", RECT{r.left, r.top + 9, r.left + lt.width(), r.bottom - 3});
        put("right", RECT{r.right - 3, r.top + 9, r.right - 3 + rt.width(), r.bottom - 3});
        put("bottom.left", RECT{r.left, r.bottom - 3, r.left + bl.width(), r.bottom - 3 + bl.height()});
        put("bottom.right", RECT{r.right - 3, r.bottom - 3, r.right - 3 + br.width(), r.bottom - 3 + br.height()});
        const int tw = label.empty() || real_title ? 0 : m_engine->measure_text(label, style);
        // wasabi.titlebox.center.group: 6 px in, as wide as its Text wants (Text::getPreferences: the text + 4, the
        // Win32 renderer's text 2 px wider: Quinto_5.4's), the Text 1 px above the box and 13 px tall, drawing 2 px
        // in from its left.
        const int title_l = r.left + 6, title_r = tw > 0 ? title_l + tw + 4 + m_engine->win32_width_pad(style) : title_l;
        if (!real_title) {
            put("top.left", RECT{r.left, r.top + 6, r.left + tl.width(), r.top + 6 + tl.height()});
            put("top", RECT{r.left + 3, r.top + 6, r.left + 6, r.top + 6 + tp.height()});
            put("top", RECT{title_r, r.top + 6, r.right - 3, r.top + 6 + tp.height()});
            put("top.right", RECT{r.right - 3, r.top + 6, r.right - 3 + tr.width(), r.top + 6 + tr.height()});
        }
        if (tw > 0) m_engine->draw_text(s, RECT{title_l + 2, r.top + ly, title_r, r.top + ly + 13}, label, style, a, 0);
    } else if (kind == "titlebox") {
        // No background behind the title, as in Winamp: the top line stops around it.
        const RECT f{r.left, r.top + title_h / 2, r.right, r.bottom};
        const uint32_t line = premul(al, 90, 90, 90);
        s.fill(RECT{f.left, f.bottom - 1, f.right, f.bottom}, line);
        s.fill(RECT{f.left, f.top, f.left + 1, f.bottom}, line);
        s.fill(RECT{f.right - 1, f.top, f.right, f.bottom}, line);
        const int tw = !label.empty() && m_engine ? m_engine->measure_text(label, style) : 0;
        if (real_title) {
        } else if (tw > 0) {
            s.fill(RECT{f.left, f.top, r.left + 6, f.top + 1}, line);
            s.fill(RECT{std::min<int>(f.right, r.left + 10 + tw), f.top, f.right, f.top + 1}, line);
            m_engine->draw_text(s, RECT{r.left + 8, r.top + ly, r.left + 10 + tw, r.top + ly + 13}, label, style, a, 0);
        } else {
            s.fill(RECT{f.left, f.top, f.right, f.top + 1}, line);
        }
    } else if (type != 2) {
        // Minimal tabs: single-line edges; the selected tab is open at the bottom and has no fill, so it
        // merges with the page under it; the others sit 3 px lower, slightly darkened. Text colors come
        // from the skin's scheme.
        const uint32_t line = premul(al, 90, 90, 90);
        auto scheme = [&](std::initializer_list<const char*> ids, COLORREF def) {
            COLORREF c = 0;
            for (const char* cid : ids)
                if (m_engine && m_engine->skin().color(cid, c)) return c;
            return def;
        };
        // Winamp's tab text: wasabi.text.color (white) when selected, 200,200,200 otherwise, both through
        // the color theme's "Text" group (e.g. Mini Me's default theme makes the inactive ones pink).
        const COLORREF text_sel = m_engine ? m_engine->skin().filter_color(scheme({"wasabi.text.color"}, RGB(255, 255, 255)), "text") : RGB(255, 255, 255);
        const COLORREF text_off = m_engine ? m_engine->skin().filter_color(RGB(200, 200, 200), "text") : RGB(200, 200, 200);
        const int bar = r.top + tab_h; // the page's top line
        const auto sel_params = m_engine ? m_engine->groupdef_object_params("wasabi.tabsheet.button.selected.group", "text") : decltype(m_engine->groupdef_object_params("", "")){};
        const auto off_params = m_engine ? m_engine->groupdef_object_params("wasabi.tabsheet.button.unselected.group", "text") : decltype(sel_params){};
        int sel_l = 0, sel_r = 0;
        // Neighbours share their 1 px edge; the selected tab is drawn last, over its neighbours' edges.
        std::vector<int> lefts;
        for (int i = 0, tx = r.left; i < int(tab_names.size()) && m_engine; ++i) {
            lefts.push_back(tx);
            tx += m_engine->measure_text(tab_names[i], style) + 16 - 1;
        }
        std::vector<int> order;
        for (int i = 0; i < int(lefts.size()); ++i)
            if (i != current_tab) order.push_back(i);
        if (current_tab >= 0 && current_tab < int(lefts.size())) order.push_back(current_tab);
        for (int i : order) {
            const int tx = lefts[i];
            const int tw = m_engine->measure_text(tab_names[i], style) + 16;
            const bool sel = i == current_tab;
            const RECT t{tx, sel ? r.top : r.top + 3, tx + tw, bar};
            if (!sel) s.fill(RECT{t.left + 1, t.top + 1, t.right - 1, t.bottom}, premul(uint8_t(al * 28 / 255), 0, 0, 0));
            s.fill(RECT{t.left, t.top, t.right, t.top + 1}, line);
            s.fill(RECT{t.left, t.top, t.left + 1, sel ? bar + 1 : bar}, line);
            s.fill(RECT{t.right - 1, t.top, t.right, sel ? bar + 1 : bar}, line);
            if (sel) sel_l = t.left + 1, sel_r = t.right - 1;
            style.align = "center";
            style.color = sel ? text_sel : text_off;
            // the skin's redefinition of the tab's group restyling its text (sendparams: team_mclaren_mercedes_2004's)
            Text ts(m_engine, cls::Text, nullptr);
            ts.font = style.font;
            ts.font_size = style.font_size;
            ts.align = style.align;
            ts.valign = style.valign;
            ts.color = style.color;
            for (const auto& [k, v] : sel ? sel_params : off_params) {
                if (k == "color") {
                    COLORREF c = 0;
                    if (m_engine->skin().themed_color(v, c, "text")) ts.color = c;
                    else if (m_engine->skin().color(v, c)) ts.color = m_engine->skin().filter_color(c, "text");
                } else if (k == "font" || k == "fontsize" || k == "shadowcolor" || k == "shadowx" || k == "shadowy" || k == "bold" || k == "italic") {
                    ts.set_param(k, v);
                }
            }
            m_engine->draw_text(s, RECT{t.left, t.top + (sel ? 0 : 1), t.right, bar + (sel ? 0 : 1)}, tab_names[i], ts, a, 0);
        }
        // The page: its top line stops under the selected tab.
        const RECT f{r.left, bar, r.right, r.bottom};
        s.fill(RECT{f.left, f.bottom - 1, f.right, f.bottom}, line);
        s.fill(RECT{f.left, f.top, f.left + 1, f.bottom}, line);
        s.fill(RECT{f.right - 1, f.top, f.right, f.bottom}, line);
        if (sel_r > sel_l) {
            s.fill(RECT{f.left, f.top, sel_l, f.top + 1}, line);
            s.fill(RECT{sel_r, f.top, f.right, f.top + 1}, line);
        } else {
            s.fill(RECT{f.left, f.top, f.right, f.top + 1}, line);
        }
    }
    paint_children(s, a);
}

GuiObject* WasabiContainer::hit_child(POINT p) {
    const int bar_h = type == 2 ? stack_h : tab_h;
    if (kind == "tabsheet" && p.y >= m_rect.top && p.y < m_rect.top + bar_h && p.x >= m_rect.left && p.x < m_rect.right)
        return this;
    return Group::hit_child(p);
}

bool WasabiContainer::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (kind != "tabsheet" || b != MouseButton::left || !m_engine) return false;
    if (type == 2) {
        // ButtBar::onLeftPush: the pages in a menu
        Ref<PopupMenuObject> menu(new PopupMenuObject(m_engine));
        for (int i = 0; i < int(tab_names.size()); ++i) {
            PopupMenuObject::Item it;
            it.text = tab_names[i];
            it.id = i;
            menu->items.push_back(it);
        }
        const POINT c = m_engine->host().cursor_pos();
        select_tab(menu->popup(c.x, c.y));
        return true;
    }
    Text style(m_engine, cls::Text, nullptr);
    style.font = "Arial";
    style.font_size = 13;
    int tx = m_rect.left;
    for (int i = 0; i < int(tab_names.size()); ++i) {
        const int tw = m_engine->measure_text(tab_names[i], style) + 16;
        if (p.x >= tx && p.x < tx + tw) {
            select_tab(i);
            return true;
        }
        tx += tw - 1; // shared edge, as painted
    }
    return true;
}

// --- Frame (Wasabi:Frame) ---

namespace {
BitmapRef frame_bmp(const GuiObject* o, const std::string& id) { return o->engine()->skin().bitmap(id, {}, o->bmp_limit); }
} // namespace

bool Frame::apply_param(const std::string& n, const std::string& v) {
    // ScriptFrame::setXuiParam (top= / bottom=, height=, maxheight=, minheight= are the same parameters)
    if (n == "orientation") {
        if (iequals(v, "v") || iequals(v, "vertical")) vertical = true;
        if (iequals(v, "h") || iequals(v, "horizontal")) vertical = false;
    } else if (n == "left" || n == "top") {
        left_id = v;
    } else if (n == "right" || n == "bottom") {
        right_id = v;
    } else if (n == "from") {
        if (iequals(v, "l") || iequals(v, "left") || iequals(v, "t") || iequals(v, "top")) from_right = false;
        if (iequals(v, "r") || iequals(v, "right") || iequals(v, "b") || iequals(v, "bottom")) from_right = true;
    } else if (n == "width" || n == "height") {
        pos = parse_int(v);
    } else if (n == "resizable") {
        resizable = parse_int(v) != 0;
    } else if (n == "maxwidth" || n == "maxheight") {
        max_px = iequals(trim(v), "null") ? 0 : parse_int(v); // FrameWnd::setMaxWidth: 0 is no limit
        no_max = max_px == 0;
    } else if (n == "minwidth" || n == "minheight") {
        min_px = parse_int(v);
    } else if (n == "vbitmap") {
        v_bitmap = v;
    } else if (n == "vgrabber") {
        v_grabber = v;
    } else if (n == "image") {
        return ignored(n, "not a Frame parameter: vbitmap is"); // Quinto_5.4's, the default divider named
    } else {
        return Group::apply_param(n, v);
    }
    if (side[0] || side[1]) {
        if (m_parent) update_rect(m_parent->rect());
        invalidate();
    }
    return true;
}

std::wstring Frame::config_key() const { return widen(id) + L",p"; }

void Frame::build() {
    if (!m_engine) return;
    // FrameWnd::setDividerPos: the position kept under the frame's id, else width=
    if (!id.empty()) {
        const std::wstring v = m_engine->host().get_private(L"FrameWnd", config_key(), std::to_wstring(pos));
        pos = std::clamp(int(wcstol(v.c_str(), nullptr, 10)), 0, 65536);
    }
    // ScriptFrame::onInit: the groups by their groupdef ids (group_create: findObject finds them by it)
    for (int i = 0; i < 2; ++i) {
        const std::string gid = trim(i ? right_id : left_id);
        const XmlNode* def = gid.empty() ? nullptr : m_engine->groupdef(gid);
        if (!def) continue;
        Ref<Group> g(new Group(m_engine, cls::Group, this));
        g->groupdef_id = to_lower(gid);
        g->tag = "group";
        g->id = gid;
        for (const auto& [k, v] : def->attrs)
            if (k != "id" && k != "xuitag") g->set_param(k, v);
        m_engine->fill_group(*g, *def);
        for (const char* k : {"x", "y", "w", "h", "relatx", "relaty", "relatw", "relath"}) g->set_param(k, "0");
        g->on_init();
        side[i] = g.get();
        children.push_back(g);
    }
    // FrameWnd::onInit: the side the position counts from in front
    if (side[0] && side[1] && !from_right) std::swap(children[0], children[1]);
}

void Frame::set_position(int p, bool save) {
    pos = std::max(0, p);
    if (m_parent) update_rect(m_parent->rect());
    invalidate();
    if (save && m_engine && !id.empty()) m_engine->host().set_private(L"FrameWnd", config_key(), std::to_wstring(pos));
}

void Frame::update_rect(const RECT& p) {
    GuiObject::update_rect(p);
    // FrameWnd::onResize (squish mode), in the frame's own coordinates
    const int fw = width(), fh = height();
    auto place = [](Group* g, int gx, int gy, int gw, int gh) {
        if (!g) return;
        g->drop_window_move();
        g->x = gx, g->y = gy, g->w = gw, g->h = gh;
        g->rx = g->ry = g->rw = g->rh = 0;
        g->w_set = g->h_set = true;
    };
    sizer = {};
    if (!side[0] || !side[1]) {
        place(side[0] ? side[0] : side[1], 0, 0, fw, fh);
    } else {
        const int sw = resizable ? 8 : 0; // SIZERWIDTH
        const int whole = vertical ? fw : fh;
        int w = pos;
        switch (pos) { // FrameWnd's PULLBAR_* proportions
        case 65536: w = whole; break;
        case 32768: w = whole / 2; break;
        case 16384: w = whole / 4; break;
        case 49152: w = whole - whole / 4; break;
        case 8192: w = whole / 8; break;
        default: break;
        }
        if (from_right) {
            w = whole - w;
            if (max_px < 1 && w < -max_px) w = -max_px;
        } else {
            if (max_px < 1 && w > whole + max_px) w = whole + max_px;
            if (w < min_px) w = min_px;
        }
        const int l = m_rect.left, t = m_rect.top;
        if (!vertical) {
            place(side[0], 0, 0, fw, w);
            place(side[1], 0, w + sw, fw, fh - (w + sw));
            sizer = {l, t + w, l + fw, t + w + sw};
        } else if (!from_right) {
            place(side[0], 0, 0, w, fh);
            place(side[1], w + sw, 0, fw - (w + sw), fh);
            sizer = {l + w, t, l + w + sw, t + fh};
        } else {
            place(side[0], 0, 0, w - sw, fh);
            place(side[1], w, 0, fw - w, fh);
            sizer = {l + w - sw, t, l + w, t + fh};
        }
    }
    for (auto& c : children) c->update_rect(m_rect);
}

void Frame::paint(Surface& s, int a) {
    // FrameWnd::onPaint: the divider over the sizer (2 px past its ends), its grabber centred on it, under the groups
    if (resizable && side[0] && side[1] && m_engine) {
        RECT r = sizer;
        if (vertical) r.top -= 2, r.bottom += 2;
        else r.left -= 2, r.right += 2;
        if (BitmapRef d = frame_bmp(this, vertical ? v_bitmap : "wasabi.framewnd.horizontaldivider")) s.draw(d, r, a);
        if (BitmapRef g = frame_bmp(this, vertical ? v_grabber : "wasabi.framewnd.horizontalgrabber")) {
            RECT rr = sizer;
            if (vertical) {
                const int h = sizer.bottom - sizer.top, gh = g.height();
                if (h > gh) {
                    rr.top += (h - gh) / 2;
                    rr.bottom -= (h - gh) / 2;
                    s.draw(g, rr, a);
                }
            } else {
                const int w = sizer.right - sizer.left, gw = g.width();
                if (w > gw) {
                    rr.left += (w - gw) / 2;
                    rr.right -= (w - gw) / 2;
                    s.draw(g, rr, a);
                }
            }
        }
    }
    Group::paint(s, a);
}

GuiObject* Frame::hit_child(POINT p) {
    if (!visible) return nullptr;
    if (resizable && side[0] && side[1] && PtInRect(&sizer, p)) return this;
    return Group::hit_child(p);
}

int Frame::size_cursor(POINT p) const {
    // FrameWnd::getCursorType
    if (!resizable || !side[0] || !side[1] || !PtInRect(&sizer, p)) return 0;
    return vertical ? 1 : 2;
}

bool Frame::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b != MouseButton::left || !resizable || !side[0] || !side[1] || !PtInRect(&sizer, p)) return false;
    dragging = true;
    snap_off = vertical ? p.x - m_rect.left : p.y - m_rect.top;
    return true;
}

void Frame::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    if (!dragging || !alive()) return;
    // FrameWnd::onMouseMove (snap 1)
    const int size = vertical ? width() : height();
    int m = vertical ? p.x - m_rect.left : p.y - m_rect.top;
    if (m == snap_off || size <= 0) return;
    snap_off = m;
    m = std::clamp(m, 0, size);
    int np = from_right ? size - m : m;
    // the minimum: minwidth= (negative: from the frame's height, as Wasabi has it either way), else an eighth
    const int real_min = min_px ? (min_px < 0 ? height() + min_px : min_px) : size / 8;
    auto shade = [&](int which, bool on) {
        if (shaded[which] == on || !side[which]) return;
        shaded[which] = on;
        side[which]->set_visible(!on);
    };
    if (!from_right) {
        if (np < real_min) np = real_min; // a group never offers to windowshade
    } else if (np < real_min) {
        np = 0;
        shade(1, true);
    } else {
        shade(1, false);
    }
    if (!shaded[0] && !shaded[1]) {
        int real_max = size / 2;
        if (max_px || no_max) real_max = max_px < 0 || no_max ? size + max_px : max_px;
        if (np > real_max) np = real_max;
    }
    if (np != pos) set_position(np, false);
}

void Frame::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    if (!dragging) return;
    dragging = false;
    if (m_engine && !id.empty()) m_engine->host().set_private(L"FrameWnd", config_key(), std::to_wstring(pos));
}

} // namespace wsz::modern
