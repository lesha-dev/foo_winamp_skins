#include "modern/objects.h"
#include "modern/engine.h"

#include <algorithm>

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
    if (d >= Engine::timer_max_delay_ms) {
        next_ms = static_cast<long long>(t * 1000.0) + d;
        lost = 0;
    } else {
        next_tick = m_engine->timer_tick_at(t) + 1 + (d / Engine::timer_resolution_ms) % Engine::timer_slices;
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
    if (m_engine) data = m_engine->host().get_private(L"config:" + item->name, name, L"");
}

std::string ConfigAttributeObject::key() const { return cfg_key(narrow(item->name), narrow(name)); }

void ConfigAttributeObject::set(const std::wstring& v, bool notify) {
    // foobar2000's own (Repeat, Shuffle, Always on top): set there, not stored with the skin's.
    if (m_engine && cfg_attrib_supported(key())) {
        int cur = 0;
        const int nv = _wtoi(v.c_str());
        if (m_engine->host().cfg_attrib(key(), cur) && cur == nv) return;
        data = v;
        m_engine->host().set_cfg_attrib(key(), nv);
        if (notify) m_engine->fire(this, "ondatachanged", nullptr, 0);
        return;
    }
    if (v == data) return;
    data = v;
    if (m_engine) {
        m_engine->host().set_private(L"config:" + item->name, name, v);
        if (notify) m_engine->fire(this, "ondatachanged", nullptr, 0);
        if (declared) m_engine->sync_cfg_objects(); // cfgattrib= buttons linked to it
    }
}

std::wstring ConfigAttributeObject::get() const {
    int v = 0;
    if (m_engine && cfg_attrib_supported(key()) && m_engine->host().cfg_attrib(key(), v)) return std::to_wstring(v);
    return data;
}

ConfigAttributeObject* ConfigItemObject::find(const std::wstring& n) const {
    for (const auto& a : attrs)
        if (_wcsicmp(a->name.c_str(), n.c_str()) == 0) return a.get();
    return nullptr;
}

ConfigItemObject* config_item(Engine& e, const std::wstring& name, bool create) {
    std::wstring key = name;
    for (auto& c : key) c = towlower(c);
    auto it = e.config_items.find(key);
    if (it != e.config_items.end()) return static_cast<ConfigItemObject*>(it->second.get());
    if (!create) return nullptr;
    auto* item = new ConfigItemObject(&e, name);
    e.config_items[key] = item;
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

bool WasabiObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "text" || n == "label") text = widen(v);
    else if (n == "action") action = to_lower(v);
    else if (n == "param") param = v;
    else if (n == "action_target") return true; // read when clicked (Engine::run_action)
    else if (n == "checked") checked = parse_bool(v);
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

int WasabiObject::auto_height() const { return 16; }

void WasabiObject::paint(Surface& s, int a) {
    // Plain flat look: only interactive kinds draw anything; frames and titlebars stay transparent.
    // Our colors through the color theme: faces in "Buttons", text in "Text".
    auto themed = [&](COLORREF c, const char* group) { return m_engine ? m_engine->skin().filter_color(c, group) : c; };
    auto pm = [](int alpha, COLORREF c) { return premul(uint8_t(alpha), GetRValue(c), GetGValue(c), GetBValue(c)); };
    if (kind == "button") {
        // The same look as our playlist bar buttons: black outline, raised face, theme colors.
        const RECT r = m_rect;
        if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
        const bool down = kind == "button" && down_inside;
        const uint32_t black = premul(uint8_t(a), 0, 0, 0);
        const COLORREF face_c = m_engine ? m_engine->skin().button_face(GetSysColor(COLOR_BTNFACE), down) : GetSysColor(COLOR_BTNFACE);
        const uint32_t face = pm(a, face_c);
        // Winamp's: the skin's button art (drawSysObject); our flat face only without it.
        const bool art = m_engine && draw_button_art(m_engine->skin(), s, r, down, a);
        const uint32_t hilite = pm(a, themed(RGB(255, 255, 255), "buttons"));
        const uint32_t shade = pm(a, themed(GetSysColor(COLOR_BTNSHADOW), "buttons"));
        const uint32_t light = down ? shade : hilite, dark = down ? hilite : shade; // down: sunken
        if (!art) {
            s.fill(r, black);
            s.fill(RECT{r.left + 1, r.top + 1, r.right - 1, r.bottom - 1}, face);
            s.fill(RECT{r.left + 1, r.top + 1, r.right - 1, r.top + 2}, light);    // top
            s.fill(RECT{r.left + 1, r.top + 1, r.left + 2, r.bottom - 1}, light);  // left
            s.fill(RECT{r.left + 1, r.bottom - 2, r.right - 1, r.bottom - 1}, dark); // bottom
            s.fill(RECT{r.right - 2, r.top + 1, r.right - 1, r.bottom - 1}, dark);   // right
        }
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial"; // ButtonWnd: FontInfo's default face, DEFAULT_BUTTON_TEXT_SIZE
            style.font_size = 14;
            style.align = "center";
            style.valign = "center";
            style.color = m_engine->skin().button_text();
            RECT tr = m_rect;
            if (down) OffsetRect(&tr, 1, 1);
            m_engine->draw_text(s, tr, text, style, a, 0);
        }
    } else if (kind == "checkbox" && m_engine && m_engine->skin().bitmap("wasabi.button.checkbox")) {
        // Winamp's wasabi.checkbox.group: an 11x11 object frame at 2,4, the check button at 4,6 and a
        // Wasabi:Text (Tahoma 14, white) from 14,2.
        const SkinData& skin = m_engine->skin();
        const RECT r = m_rect;
        static const char* const parts[9] = {"top.left", "top", "top.right", "left", "center", "right", "bottom.left", "bottom", "bottom.right"};
        BitmapRef frame[9];
        for (int i = 0; i < 9; ++i) frame[i] = skin.bitmap(std::string("wasabi.objectframe.") + parts[i]);
        paint_grid(s, RECT{r.left + 2, r.top + 4, r.left + 13, r.top + 15}, frame, a);
        BitmapRef b = checked ? skin.bitmap("wasabi.button.checkbox.pressed") : BitmapRef{};
        if (!b) b = skin.bitmap("wasabi.button.checkbox");
        s.draw(b, RECT{r.left + 4, r.top + 6, r.left + 4 + b.width(), r.top + 6 + b.height()}, a);
        if (!text.empty()) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Tahoma";
            style.font_size = 14;
            style.color = RGB(255, 255, 255);
            style.wrap = true;
            style.valign = "top";
            m_engine->draw_text(s, RECT{r.left + 14, r.top + 2, r.right, r.top + 16}, text, style, a, 0);
        }
    } else if (kind == "checkbox") {
        const RECT box{m_rect.left, m_rect.top + 2, m_rect.left + 12, m_rect.top + 14};
        s.fill(box, pm(a, themed(RGB(40, 40, 40), "buttons")));
        if (checked) s.fill(RECT{box.left + 3, box.top + 3, box.right - 3, box.bottom - 3}, pm(a, themed(RGB(220, 220, 220), "buttons")));
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial";
            style.font_size = 13;
            style.color = themed(RGB(220, 220, 220), "text");
            m_engine->draw_text(s, RECT{m_rect.left + 16, m_rect.top, m_rect.right, m_rect.bottom}, text, style, a, 0);
        }
    } else if (kind == "text") {
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial";
            style.font_size = 13;
            style.color = RGB(220, 220, 220);
            m_engine->draw_text(s, m_rect, text, style, a, 0);
        }
    }
}

bool WasabiObject::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    pressed = b == MouseButton::left;
    down_inside = pressed;
    invalidate();
    return kind == "button" || kind == "checkbox";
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
        if (!cfgattrib.empty() && (!m_engine || !m_engine->cfg_known(cfgattrib))) return;
        checked = !checked;
        invalidate();
        if (!cfgattrib.empty()) m_engine->cfg_set(cfgattrib, checked ? 1 : 0);
        fire("ontoggle", {Value::of_int(checked ? 1 : 0)});
    } else if (kind == "button") {
        fire("onleftclick");
        if (!action.empty() && m_engine) m_engine->run_action(*this, action, param);
    }
}

// --- Wasabi:TitleBox / Wasabi:TabSheet -----------------------------------------------------------

bool WasabiContainer::apply_param(const std::string& n, const std::string& v) {
    if (n == "title") {
        title = widen(v);
        invalidate();
        return true;
    }
    if (n == "content" || n == "children") return true; // used by build()
    return Group::apply_param(n, v);
}

void WasabiContainer::build() {
    if (!m_engine) return;
    auto add_page = [&](const std::string& gid, int left, int top, int w, int h) -> Group* {
        const XmlNode* def = m_engine->skin().groupdef(trim(gid));
        if (!def) return nullptr;
        Ref<Group> g(new Group(m_engine, cls::Group, this));
        g->groupdef_id = to_lower(trim(gid));
        g->tag = "group";
        for (const auto& [k, v] : def->attrs)
            if (k != "id" && k != "xuitag") g->set_param(k, v);
        m_engine->fill_group(*g, *def);
        g->set_param("x", std::to_string(left));
        g->set_param("y", std::to_string(top));
        g->set_param("w", std::to_string(w));
        g->set_param("h", std::to_string(h));
        g->set_param("relatw", "1");
        g->set_param("relath", "1");
        g->on_init();
        children.push_back(g);
        return g.get();
    };
    if (kind == "titlebox") {
        add_page(get_param("content"), 8, 16, -16, -23); // Winamp's titlebox.content placement
    } else {
        for (const auto& gid : split(get_param("children"), ';')) {
            if (trim(gid).empty()) continue;
            const XmlNode* def = m_engine->skin().groupdef(trim(gid));
            if (Group* g = add_page(gid, 2, tab_h + 2, -4, -tab_h - 4)) { // under the tab bar, inside the 2 px panel border
                tab_names.push_back(widen(def->get("name", trim(gid))));
                g->visible = tab_names.size() == 1;
            }
        }
    }
}

void WasabiContainer::select_tab(int i) {
    if (i < 0 || i >= int(children.size()) || i == current_tab) return;
    current_tab = i;
    for (int k = 0; k < int(children.size()); ++k) children[k]->visible = k == i;
    invalidate();
}

void WasabiContainer::paint(Surface& s, int a) {
    const uint8_t al = uint8_t(a);
    const RECT r = m_rect;
    Text style(m_engine, cls::Text, nullptr);
    style.font = "Arial";
    style.font_size = 13;
    style.color = RGB(0, 0, 0);
    style.valign = "center";
    if (kind == "titlebox" && m_engine && m_engine->skin().bitmap("wasabi.groupbox.top.left")) {
        // Winamp's TitleBox from the skin's wasabi.groupbox.* bitmaps: 3 px corners, sides from 9 px down,
        // the top line 6 px down, broken by the title (Tahoma 14, wasabi.text.color) 6 px from the left.
        const SkinData& skin = m_engine->skin();
        auto bmp = [&](const char* id) { return skin.bitmap(std::string("wasabi.groupbox.") + id); };
        auto put = [&](const char* id, RECT d) {
            if (BitmapRef b = bmp(id); b && d.right > d.left && d.bottom > d.top) s.draw(b, d, a);
        };
        const BitmapRef tl = bmp("top.left"), tr = bmp("top.right"), bl = bmp("bottom.left"), br = bmp("bottom.right");
        const BitmapRef lt = bmp("left"), rt = bmp("right"), bt = bmp("bottom"), tp = bmp("top");
        put("bottom", RECT{r.left + 3, r.bottom - 3, r.right - 3, r.bottom - 3 + bt.height()});
        put("left", RECT{r.left, r.top + 9, r.left + lt.width(), r.bottom - 3});
        put("right", RECT{r.right - 3, r.top + 9, r.right - 3 + rt.width(), r.bottom - 3});
        put("bottom.left", RECT{r.left, r.bottom - 3, r.left + bl.width(), r.bottom - 3 + bl.height()});
        put("bottom.right", RECT{r.right - 3, r.bottom - 3, r.right - 3 + br.width(), r.bottom - 3 + br.height()});
        style.font = "Tahoma";
        style.font_size = 14;
        COLORREF tc = RGB(0, 0, 0);
        if (!skin.themed_color("wasabi.text.color", tc, "text")) tc = skin.filter_color(tc, "text");
        style.color = tc;
        const int tw = title.empty() ? 0 : m_engine->measure_text(title, style);
        // wasabi.titlebox.center.group: 6 px in, as wide as its Text wants (the text + 4), the Text 1 px above
        // the box and 13 px tall, drawing 2 px in from its left.
        const int title_l = r.left + 6, title_r = tw > 0 ? title_l + tw + 4 : title_l;
        put("top.left", RECT{r.left, r.top + 6, r.left + tl.width(), r.top + 6 + tl.height()});
        put("top", RECT{r.left + 3, r.top + 6, r.left + 6, r.top + 6 + tp.height()});
        put("top", RECT{title_r, r.top + 6, r.right - 3, r.top + 6 + tp.height()});
        put("top.right", RECT{r.right - 3, r.top + 6, r.right - 3 + tr.width(), r.top + 6 + tr.height()});
        if (tw > 0) m_engine->draw_text(s, RECT{title_l + 2, r.top - 1, title_r, r.top + 12}, title, style, a, 0);
    } else if (kind == "titlebox") {
        // No background behind the title, as in Winamp: the top line stops around it.
        const RECT f{r.left, r.top + title_h / 2, r.right, r.bottom};
        const uint32_t line = premul(al, 90, 90, 90);
        s.fill(RECT{f.left, f.bottom - 1, f.right, f.bottom}, line);
        s.fill(RECT{f.left, f.top, f.left + 1, f.bottom}, line);
        s.fill(RECT{f.right - 1, f.top, f.right, f.bottom}, line);
        const int tw = !title.empty() && m_engine ? m_engine->measure_text(title, style) : 0;
        if (tw > 0) {
            s.fill(RECT{f.left, f.top, r.left + 6, f.top + 1}, line);
            s.fill(RECT{std::min<int>(f.right, r.left + 10 + tw), f.top, f.right, f.top + 1}, line);
            m_engine->draw_text(s, RECT{r.left + 8, r.top, r.left + 10 + tw, r.top + title_h}, title, style, a, 0);
        } else {
            s.fill(RECT{f.left, f.top, f.right, f.top + 1}, line);
        }
    } else {
        // Minimal tabs: single-line edges; the selected tab is open at the bottom and has no fill, so it
        // merges with the page under it; the others sit 3 px lower, slightly darkened. Text colors come
        // from the skin's scheme.
        const uint32_t line = premul(al, 90, 90, 90);
        auto scheme = [&](std::initializer_list<const char*> ids, COLORREF def) {
            COLORREF c;
            for (const char* id : ids)
                if (m_engine && m_engine->skin().color(id, c)) return c;
            return def;
        };
        // Winamp's tab text: wasabi.text.color (white) when selected, 200,200,200 otherwise, both through
        // the color theme's "Text" group (e.g. Mini Me's default theme makes the inactive ones pink).
        const COLORREF text_sel = m_engine ? m_engine->skin().filter_color(scheme({"wasabi.text.color"}, RGB(255, 255, 255)), "text") : RGB(255, 255, 255);
        const COLORREF text_off = m_engine ? m_engine->skin().filter_color(RGB(200, 200, 200), "text") : RGB(200, 200, 200);
        const int bar = r.top + tab_h; // the page's top line
        int sel_l = 0, sel_r = 0;
        // Neighbours share their 1 px edge; the selected tab is drawn last, over its neighbours' edges.
        std::vector<int> lefts;
        for (int i = 0, x = r.left; i < int(tab_names.size()) && m_engine; ++i) {
            lefts.push_back(x);
            x += m_engine->measure_text(tab_names[i], style) + 16 - 1;
        }
        std::vector<int> order;
        for (int i = 0; i < int(lefts.size()); ++i)
            if (i != current_tab) order.push_back(i);
        if (current_tab >= 0 && current_tab < int(lefts.size())) order.push_back(current_tab);
        for (int i : order) {
            const int x = lefts[i];
            const int tw = m_engine->measure_text(tab_names[i], style) + 16;
            const bool sel = i == current_tab;
            const RECT t{x, sel ? r.top : r.top + 3, x + tw, bar};
            if (!sel) s.fill(RECT{t.left + 1, t.top + 1, t.right - 1, t.bottom}, premul(uint8_t(al * 28 / 255), 0, 0, 0));
            s.fill(RECT{t.left, t.top, t.right, t.top + 1}, line);
            s.fill(RECT{t.left, t.top, t.left + 1, sel ? bar + 1 : bar}, line);
            s.fill(RECT{t.right - 1, t.top, t.right, sel ? bar + 1 : bar}, line);
            if (sel) sel_l = t.left + 1, sel_r = t.right - 1;
            style.align = "center";
            style.color = sel ? text_sel : text_off;
            m_engine->draw_text(s, RECT{t.left, t.top + (sel ? 0 : 1), t.right, bar + (sel ? 0 : 1)}, tab_names[i], style, a, 0);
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
    if (kind == "tabsheet" && p.y >= m_rect.top && p.y < m_rect.top + tab_h && p.x >= m_rect.left && p.x < m_rect.right)
        return this;
    return Group::hit_child(p);
}

bool WasabiContainer::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (kind != "tabsheet" || b != MouseButton::left || !m_engine) return false;
    Text style(m_engine, cls::Text, nullptr);
    style.font = "Arial";
    style.font_size = 13;
    int x = m_rect.left;
    for (int i = 0; i < int(tab_names.size()); ++i) {
        const int tw = m_engine->measure_text(tab_names[i], style) + 16;
        if (p.x >= x && p.x < x + tw) {
            select_tab(i);
            return true;
        }
        x += tw - 1; // shared edge, as painted
    }
    return true;
}

} // namespace wsz::modern
