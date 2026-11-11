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
    next = m_engine->now() + std::max(delay, 10) / 1000.0;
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

void ConfigAttributeObject::set(const std::wstring& v, bool notify) {
    if (v == data) return;
    data = v;
    if (m_engine) {
        m_engine->host().set_private(L"config:" + item->name, name, v);
        if (notify) m_engine->fire(this, "ondatachanged", nullptr, 0);
    }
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

// --- Wasabi stand-ins --------------------------------------------------------------------------

bool WasabiObject::apply_param(const std::string& n, const std::string& v) {
    if (n == "text" || n == "label") text = widen(v);
    else if (n == "action") action = to_lower(v);
    else if (n == "param") param = v;
    else if (n == "checked") checked = parse_bool(v);
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

int WasabiObject::auto_height() const { return 16; }

void WasabiObject::paint(Surface& s, int a) {
    // Plain flat look: only interactive kinds draw anything; frames and titlebars stay transparent.
    if (kind == "button") {
        s.fill(m_rect, premul(uint8_t(160 * a / 255), 60, 60, 60));
        const RECT r = m_rect;
        s.fill(RECT{r.left, r.top, r.right, r.top + 1}, premul(uint8_t(a), 120, 120, 120));
        s.fill(RECT{r.left, r.bottom - 1, r.right, r.bottom}, premul(uint8_t(a), 20, 20, 20));
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial";
            style.font_size = 13;
            style.align = "center";
            style.color = RGB(230, 230, 230);
            m_engine->draw_text(s, m_rect, text, style, a, 0);
        }
    } else if (kind == "checkbox") {
        const RECT box{m_rect.left, m_rect.top + 2, m_rect.left + 12, m_rect.top + 14};
        s.fill(box, premul(uint8_t(a), 40, 40, 40));
        if (checked) s.fill(RECT{box.left + 3, box.top + 3, box.right - 3, box.bottom - 3}, premul(uint8_t(a), 220, 220, 220));
        if (!text.empty() && m_engine) {
            Text style(m_engine, cls::Text, nullptr);
            style.font = "Arial";
            style.font_size = 13;
            style.color = RGB(220, 220, 220);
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
    return kind == "button" || kind == "checkbox";
}

void WasabiObject::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    if (!pressed || !hit(p)) {
        pressed = false;
        return;
    }
    pressed = false;
    if (kind == "checkbox") {
        checked = !checked;
        invalidate();
        fire("ontoggle", {Value::of_int(checked ? 1 : 0)});
    } else if (kind == "button") {
        fire("onleftclick");
        if (!action.empty() && m_engine) m_engine->host().action(action, param, layout());
    }
}

} // namespace wsz::modern
