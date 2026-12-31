#include "modern/engine.h"
#include "modern/archive.h"
#include "modern/objects.h"

#include <algorithm>
#include <functional>
#include <ctime>
#include <cwctype>

namespace wsz::modern {

namespace {

Value default_value(const MethodSig* sig) {
    if (!sig) return Value::of_int(0);
    switch (sig->ret) {
    case VType::String: return Value::of_string({});
    case VType::Object: return Value::null_object();
    case VType::Float: return Value::of_float(0);
    case VType::Double: return Value::of_double(0);
    case VType::Bool: return Value::of_bool(false);
    default: return Value::of_int(0);
    }
}

struct TagClass {
    const char* tag;
    ClassId cls;
};

} // namespace

Engine::Engine(Host& host, std::unique_ptr<SkinData> skin) : m_host(host), m_skin(std::move(skin)) {
    register_all_methods();
    QueryPerformanceFrequency(&m_freq);
    QueryPerformanceCounter(&m_t0);
}

Engine::~Engine() { stop(); }

void Engine::use_simulated_clock() {
    m_sim_now = 0;
    m_rand = 1;
}

int Engine::random() {
    m_rand = m_rand * 214013u + 2531011u;
    return int(m_rand >> 16 & 0x7fff);
}

int Engine::time_of_day_ms() const {
    // Maki's getTimeOfDay (SystemObject::vcpu_getTimeOfDay): the time of day in whole seconds, plus the tick count
    // since the first reading in that second (its statics, shared by every script): a second's first reading has
    // no milliseconds whatever the time's are (Nokia_6600_AWK's analog clock, which moves its hands once 1000 ms
    // have passed since their last move, went a second or two ahead of Winamp's with exact times)
    const int exact = [&] {
        // simulated time sums 10 ms steps in a double (1 s comes out a hair short): to the nearest ms, not truncated
        if (m_sim_now >= 0) return int((m_sim_start_ms + std::llround(clock_sim_now() * 1000)) % (24 * 3600 * 1000));
        if (m_wall_ms >= 0) return int((m_wall_ms + static_cast<long long>((wall_now() - m_wall_at) * 1000)) % (24 * 3600 * 1000));
        SYSTEMTIME st;
        GetLocalTime(&st);
        return ((st.wHour * 60 + st.wMinute) * 60 + st.wSecond) * 1000 + st.wMilliseconds;
    }();
    const uint32_t tc = uint32_t(tick_count());
    int v = exact / 1000 * 1000;
    const int tv = v;
    if (v == m_tod_lastv) {
        m_tod_total += int(tc - m_tod_lasttc);
        v += m_tod_total;
    } else {
        m_tod_total = 0;
    }
    m_tod_lasttc = tc;
    m_tod_lastv = tv;
    return v;
}

int Engine::unix_time() const {
    if (m_sim_now >= 0) return int(1767225600 + (m_sim_start_ms + std::llround(clock_sim_now() * 1000)) / 1000); // 2026-01-01 (12:00:00 UTC by default)
    if (m_wall_ms >= 0) return int(1767225600 + m_wall_ms / 1000 + (wall_now() - m_wall_at)); // 2026-01-01 00:00:00 UTC + time
    return int(time(nullptr));
}

tm Engine::date_fields(int t) const {
    tm r{};
    const time_t tt = t;
    if (m_sim_now >= 0 || m_wall_ms >= 0) gmtime_s(&r, &tt);
    else localtime_s(&r, &tt);
    return r;
}

int Engine::tick_count() const {
    if (m_sim_now >= 0) return int(1000000 + std::llround(clock_sim_now() * 1000));
    if (m_virt) return int(m_virt_tick0 + DWORD(now() * 1000));
    return int(GetTickCount());
}

void Engine::use_virtual_time() {
    if (m_wall_ms >= 0) m_wall_at -= real_now(); // a wall clock set before: from virtual time 0 on
    m_virt = true;
    m_exact_ticks = true;
    m_virt_from = m_virt_to = 0;
    m_virt_real_at = real_now();
    m_virt_tick0 = GetTickCount();
    m_rand = 1; // as the test Winamp's (gen_skintest): Maki's random the same in both
}

void Engine::advance_virtual_time(double to_seconds) {
    if (!m_virt) return;
    m_virt_from = now();
    m_virt_real_at = real_now();
    m_virt_to = to_seconds;
}

double Engine::now() const {
    if (m_sim_now >= 0) return m_sim_now;
    if (m_virt) {
        const double v = m_virt_from + std::max(0.0, real_now() - m_virt_real_at);
        return m_virt_to < 0 ? v : std::min(v, std::max(m_virt_to, m_virt_from));
    }
    return real_now();
}

double Engine::real_now() const {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart - m_t0.QuadPart) / double(m_freq.QuadPart);
}

void Engine::log(const std::string& msg) { m_host.log(msg); }
void Engine::log_debug(const std::string& msg) { m_host.log_debug(msg); }
void Engine::log_gap(const std::string& key, const std::string& msg) {
    if (winamp_inert_script(key)) log_debug(msg);
    else log(msg);
}

Container* Engine::find_container(const std::string& id) const {
    for (const auto& c : m_containers)
        if (iequals(c->id, id)) return c.get();
    return nullptr;
}

Container* Engine::new_container(const std::string& id) {
    // SkinParser::newDynamicContainer: a new instance of the skin's last <container> with that id (any case), its
    // layouts and scripts, hidden until shown (Ebonite's sc.alphaframe: a desktop-alpha frame per component
    // window, standardframe.m); none without one
    const XmlNode* tmpl = nullptr;
    for (const auto* all : {&m_skin->containers(), &m_skin->nested_containers()})
        for (auto it = all->rbegin(); it != all->rend() && !tmpl; ++it)
            if (iequals((*it)->get("id"), id)) tmpl = *it;
    if (!tmpl) return nullptr;
    Ref<Container> c = build_container(*tmpl);
    c->dynamic = true;
    c->script_made = true;
    c->default_visible = false;
    m_containers.push_back(c);
    for (const auto& l : c->layouts) l->layout_now();
    const std::vector<Ref<Layout>> layouts = c->layouts;
    for (const auto& l : layouts) start_scripts(*l);
    return c.get();
}

Layout* Engine::new_group_layout(const std::string& group) {
    // SystemObject::newGroupAsLayout: GroupMgr::instantiate(GROUP_LAYOUTGROUP), started hidden, its instance the
    // script's (deletable). Ours: in a container of its own, as the tooltip's.
    const XmlNode* def = m_skin->groupdef(group);
    if (!def) return nullptr;
    Ref<Container> c(new Container(this));
    c->id = group;
    c->dynamic = true;
    c->script_made = true;
    c->default_visible = false;
    Ref<Layout> l(new Layout(this, c.get()));
    l->tag = "layout";
    l->id = group;
    for (const auto& [k, v] : def->attrs)
        if (k != "id" && k != "xuitag" && k != "embed_xui") l->set_param(k, v);
    const size_t saved_limit = std::exchange(m_groupdef_limit, SIZE_MAX);
    fill_group(*l, *def);
    m_groupdef_limit = saved_limit;
    l->on_init();
    if (!l->w_set && l->default_w > 0) l->w = l->default_w;
    if (!l->h_set && l->default_h > 0) l->h = l->default_h;
    l->w_set = l->h_set = true;
    c->layouts.push_back(l);
    m_containers.push_back(c);
    m_instances.emplace_back(l.get());
    l->layout_now();
    start_scripts(*l);
    return l->alive() ? l.get() : nullptr;
}

static Layout* layout_by_ref(const Engine& e, const std::string& ref) {
    const size_t comma = ref.find(',');
    if (comma == std::string::npos) return nullptr;
    Container* c = e.find_container(trim(ref.substr(0, comma)));
    return c ? c->get_layout(trim(ref.substr(comma + 1))) : nullptr;
}

Layout* Engine::locked_to(const Layout& l) const {
    if (l.lock_to.empty()) return nullptr;
    Layout* t = layout_by_ref(*this, l.lock_to);
    return t != &l ? t : nullptr;
}

Layout* Engine::owner_of(const Layout& l) const {
    if (l.owner.empty() || l.no_parent) return nullptr;
    Layout* t = layout_by_ref(*this, l.owner);
    return t != &l ? t : nullptr;
}

bool Engine::has_tooltip_group() const { return m_skin->groupdef("wasabi.tooltip.group") != nullptr; }

bool Engine::open_tooltip(const std::wstring& text, POINT mouse) {
    close_tooltip();
    const XmlNode* def = m_skin->groupdef("wasabi.tooltip.group"); // the skin's own only (Winamp's art otherwise)
    if (!def) return false;
    Ref<Container> c(new Container(this));
    c->id = "wasabi.tooltip";
    c->dynamic = true;
    c->script_made = true;
    c->default_visible = false;
    Ref<Layout> l(new Layout(this, c.get()));
    l->tag = "layout";
    l->id = "tooltip";
    for (const auto& [k, v] : def->attrs)
        if (k != "id" && k != "xuitag" && k != "embed_xui") l->set_param(k, v);
    // a tooltip: always on top, never activated, docked or in the taskbar (GroupTips: setTopmost; the group's
    // noactivation="1")
    for (const char* k : {"noparent", "ontop", "noactivation", "nodock"}) l->set_param(k, "1");
    l->set_param("move", "0");
    const size_t saved_limit = std::exchange(m_groupdef_limit, SIZE_MAX);
    fill_group(*l, *def);
    m_groupdef_limit = saved_limit;
    l->on_init();
    // GroupTips::spawnTooltip: the group's own size (Group::getPreferences), above the mouse, kept in its viewport
    if (!l->w_set) l->w = l->default_w > 0 ? l->default_w : 100;
    if (!l->h_set) l->h = l->default_h > 0 ? l->default_h : 17;
    l->w_set = l->h_set = true;
    const RECT vp = m_host.viewport_at(mouse);
    const int w = from_script(l->w), h = from_script(l->h);
    int x = mouse.x, y = mouse.y - h;
    if (x + w > vp.right) x = vp.right - w;
    if (x < vp.left) x = vp.left;
    if (y + h > vp.bottom) y = vp.bottom - h;
    if (y < vp.top) y = vp.top;
    l->screen_x = x;
    l->screen_y = y;
    c->layouts.push_back(l);
    m_containers.push_back(c);
    m_tooltip = c;
    l->layout_now();
    start_scripts(*l);
    if (!m_tooltip || !m_tooltip->alive() || !l->alive()) return false;
    // its text (C_Text::setText: the script's onTextChanged sizes and places it, Winamp's own tooltips.m)
    if (auto* t = dynamic_cast<Text*>(l->find_object("tooltip.text"))) {
        t->text = text;
        t->invalidate();
        t->notify_text_changed();
    }
    if (!m_tooltip || !m_tooltip->alive()) return false;
    l->placed_by_switch = true; // shown where placed (not at a saved or default position, 0,0)
    m_tooltip->show();
    return true;
}

void Engine::close_tooltip() {
    if (Ref<Container> c = std::exchange(m_tooltip, Ref<Container>())) destroy_container(c.get());
}

void Engine::destroy_container(Container* c) {
    if (!c || !c->alive()) return;
    c->hide();
    if (std::none_of(m_doomed.begin(), m_doomed.end(), [&](const Ref<Container>& d) { return d.get() == c; })) m_doomed.emplace_back(c);
}

namespace {
// Every event the engine and the UI fire (keep in step with their fire()/fire_system() calls).
bool engine_fires(const std::string& lname) {
    static const char* const fired[] = {
        "onactivate", "oncolorthemechanged", "ondatachanged", "ondoubleclick", "onitemselection", "onenterarea", "oneqbandchanged", "oneqchanged",
        "oneqpreampchanged", "onframe", "onhidelayout", "onleavearea", "onleftbuttondblclk", "onleftbuttondown",
        "onleftbuttonup", "onleftclick", "onmousemove", "onnotify", "onpause", "onplay", "onpostedposition", "onresize",
        "onresume", "onselect", "onrightbuttondown", "onrightbuttonup", "onrightclick", "onscriptloaded", "onscriptunloading",
        "onabort", "onaction", "onendmove", "onmove", "onscale", "oneditupdate", "onenter", "onidleeditupdate", "onseek", "onsetfinalposition", "onsetposition", "onsetvisible", "onsetxuiparam", "onshowlayout", "onuserresize", "onsnapadjustchanged", "onstartup", "onstop",
        "onswitchtolayout", "onbeforeswitchtolayout", "oninfochange", "ontargetreached", "ontextchanged", "ontimer", "ontitlechange", "ontoggle",
        "onvolumechanged", "fx_oninit", "fx_onframe", "fx_ongetpixelr", "fx_ongetpixeld", "fx_ongetpixelx",
        "fx_ongetpixely", "fx_ongetpixela", "onloaded", "onshownotification", "ongetcancelcomponent", "onlookforcomponent", "onopenmenu", "onclosemenu",
        "onenable", "onalbumartloaded", "onviewportchanged", "onurlchange", "parser_oncallback", "parser_onclosecallback"};
    return std::any_of(std::begin(fired), std::end(fired), [&](const char* f) { return lname == f; });
}
} // namespace

std::unique_ptr<Script> Engine::load_script(const XmlNode& node, Group* group) {
    const std::string file = node.get("file");
    const auto* data = m_skin->file(file, node.dir);
    if (!data) {
        m_skin->warn("missing script: " + file);
        return nullptr;
    }
    try {
        auto s = std::make_unique<Script>(*this, *data, file);
        s->param = widen(node.get("param"));
        s->group = group;
        Ref<ScriptObject> sys(new SystemObject(this, s.get()));
        s->set_system(sys.get());
        // Handlers of events we never fire (scripts may still call them themselves): reported as gaps.
        for (const auto& [c, name] : s->event_handlers())
            // onKeyDown: fired on layouts (their window's WM_KEYDOWN) and System (Engine::key_down), not on objects;
            // onAccelerator on System only (GuiObject's, a window's own accelerator section, is not)
            if (!engine_fires(name) && !(name == "onkeydown" && (c == cls::Layout || c == cls::System)) &&
                !(name == "onaccelerator" && c == cls::System)) {
                const std::string key = std::string(c >= 0 ? class_info(c).name : "?") + "." + name;
                if (declined_script(key)) continue;
                if (const char* why = ignored_script(key)) {
                    if (m_unknown_logged.insert("ignored:" + key).second) log_debug("ignored: " + key + " (" + why + ")");
                    continue;
                }
                if (m_unknown_logged.insert("event:" + key).second && m_unknown_logged.size() < 600) log_gap(key, "event not fired: " + key);
            }
        // Functions we don't have that code of it which can run calls (a call reports the same key); events
        // called like methods fire the handlers.
        for (const auto& [c, name] : s->called_methods())
            if (name.compare(0, 2, "on") != 0 && name.compare(0, 5, "fx_on") != 0 && !method_implemented(c, name)) {
                const std::string key = std::string(class_info(c).name) + "." + name;
                if (const char* why = ignored_script(key)) {
                    if (m_unknown_logged.insert("ignored:" + key).second) log_debug("ignored: " + key + " (" + why + ")");
                } else if (!declined_script(key) && m_unknown_logged.insert(key).second && m_unknown_logged.size() < 600) {
                    log_gap(key, "not implemented: " + key);
                }
            }
        // No-ops its code calls, run or not (note_noop reports those that run, by the object's class).
        for (const auto& [c, name] : s->called_methods())
            if (method_noop(c, name)) {
                const std::string key = std::string(class_info(c).name) + "." + name;
                if (const char* why = ignored_script(key)) {
                    if (m_unknown_logged.insert("ignored:" + key).second) log_debug("ignored: " + key + " (" + why + ")");
                } else if (!declined_script(key) && m_unknown_logged.insert("noop:" + key).second && m_unknown_logged.size() < 600)
                    log_gap(key, "no-op: " + key);
            }
        return s;
    } catch (const std::exception& e) {
        m_skin->warn("script " + file + ": " + e.what());
        return nullptr;
    }
}

bool Engine::check_script(const std::string& file) {
    XmlNode n;
    n.tag = "script";
    n.set("file", file);
    return load_script(n, nullptr) != nullptr;
}

const XmlNode* Engine::groupdef(const std::string& id) const {
    const XmlNode* d = m_groupdef_limit == SIZE_MAX ? m_skin->groupdef(id) : m_skin->groupdef_before(id, m_groupdef_limit);
    if (!d)
        if (const SkinData* sys = SkinData::system()) d = sys->groupdef(id); // Winamp's own groups: the system skin's
    return d;
}

// gen_ff's onTweakContainerNameW (Container::setName): a container named after one of Winamp's embedded windows
// takes that window's title, "Avs" "Visualizations" and "Media Library", "Winamp Library" or "Library"
// "Media Library" (any case)
static std::wstring tweak_container_name(const std::wstring& name) {
    if (_wcsicmp(name.c_str(), L"Avs") == 0) return L"Visualizations";
    for (const wchar_t* l : {L"Media Library", L"Winamp Library", L"Library"})
        if (_wcsicmp(name.c_str(), l) == 0) return L"Media Library";
    return name;
}

Ref<Container> Engine::build_container(const XmlNode& cn) {
    Ref<Container> c(new Container(this));
    c->id = cn.get("id");
    c->name = tweak_container_name(widen(cn.get("name", c->id)));
    c->named = !cn.get("name").empty();
    c->default_x = cn.get_int("default_x", -1);
    c->default_y = cn.get_int("default_y", -1);
    // The player window ("main") is always shown, like Winamp.
    // Dynamic containers are templates opened on demand.
    const bool made_on_demand = parse_bool(cn.get("dynamic", "0"));
    c->component = window_alias(cn.get("component"));
    // A dynamic container for Winamp's playlist (component="guid:pl") is the skin's playlist window: Winamp's
    // playlist is open at start, and gen_ff makes the container holding it then (DDtank_Glass_Winamp_Skin's
    // "Pledit"). Ours: a window of its own like a static one, built as a dynamic one (made_on_demand).
    c->dynamic = made_on_demand && c->component != "pledit";
    c->video = window_alias(c->id) == "video" || c->component == "video";
    c->nomenu = parse_bool(cn.get("nomenu", "0"));
    // A dynamic one only with default_visible="1": Wasabi makes it when the skin loads, the first time
    // (SkinParser: "never been created, create it now since it has default_visible"; later its saved state, as ours);
    // Kitties' notifier, shown at start with its XML's default texts. Not one holding a component (guid:): that
    // window follows its component (Quinto's and Washed's Media Library, closed at Winamp's start)
    c->default_visible = iequals(c->id, "main") ||
        (c->dynamic ? c->component.empty() && parse_bool(cn.get("default_visible", "0"), false)
                    : parse_bool(cn.get("default_visible", "1"), true));
    // its layouts, and those of containers nested in it (Wasabi: not containers of their own, SkinData::collect)
    std::vector<const XmlNode*> layouts;
    auto gather = [&](auto&& self, const XmlNode& n) -> void {
        for (const auto& ch : n.children) {
            if (ch->tag == "layout") layouts.push_back(ch.get());
            else if (ch->tag == "container") self(self, *ch);
        }
    };
    gather(gather, cn);
    for (const XmlNode* ln : layouts) {
        // a static container's layout is made at its </layout>, with the groupdefs (and bitmaps) read so far
        // (SkinParser::_onXmlEndElement: curLayout->init); a dynamic one later, with all of them
        const size_t saved_limit = std::exchange(m_groupdef_limit, made_on_demand ? SIZE_MAX : m_skin->doc_end(*ln));
        Ref<Layout> l(new Layout(this, c.get()));
        l->tag = "layout";
        for (const auto& [k, v] : ln->attrs) l->set_param(k, v);
        // A layout may name a groupdef as its content.
        if (const XmlNode* def = m_skin->groupdef(ln->get("id"))) {
            (void)def;
        }
        const Group* saved_static = std::exchange(m_static_layout, made_on_demand ? nullptr : l.get());
        fill_group(*l, *ln);
        m_static_layout = saved_static;
        l->on_init();
        m_groupdef_limit = saved_limit;
        // no size: its default (a background's size), else Wasabi's suggested 320x200 (BaseWnd; Layout takes it
        // when w or h is unset), then the minimum/maximum
        // a dynamic container's (opened from scratch, Layout::onInit): Group::getPreferences(SUGGESTED_*), its
        // default_w/default_h, or its background's size (January_29's playlist: 20x20, so its minimum 310x120), else
        // BaseWnd's 320x200 (the generic holders, without a background)
        if (!l->w_set) l->w = (made_on_demand ? (l->default_w_given || l->base_texture()) : true) && l->default_w > 0 ? l->default_w : 320;
        if (!l->h_set) l->h = (made_on_demand ? (l->default_h_given || l->base_texture()) : true) && l->default_h > 0 ? l->default_h : 200;
        // the layout's own minimum/maximum bound the initial size, a dynamic container's too: Group::getPreferences
        // clamps SUGGESTED_W/H to them (Catwoman's, CocaCola's playlist holders: 320x200 -> 375x270, 320x300)
        if (l->min_w > 0 && l->w < l->min_w) l->w = l->min_w;
        if (l->min_h > 0 && l->h < l->min_h) l->h = l->min_h;
        if (l->max_w > 0 && l->w > l->max_w) l->w = l->max_w;
        if (l->max_h > 0 && l->h > l->max_h) l->h = l->max_h;
        l->w_set = l->w > 0;
        l->h_set = l->h > 0;
        // Wasabi inits the layouts in order, each one's onResize resizing the layout its linkwidth/linkheight names when
        // that one exists already (Xbox_Amp's playlist: normal, 320 wide by default, takes its later shade's 275); not
        // in a dynamic container, made when opened (Bach's playlist keeps its normal's 275, its shade's 320 aside).
        // Layout::resize, held to the layout's minimum/maximum only with min/max enforcers (BaseWnd::resize), as a
        // script's resize: Jpod's normal (minimum_w 486) takes its shade's 352 until its own script widens it a second
        // later, which its volume script sees (the glow's end caps hidden).
        auto link = [&](const std::string& id, bool width) {
            if (id.empty() || l->unlinked || made_on_demand) return;
            for (const auto& o : c->layouts)
                if (iequals(o->id, id) && !o->unlinked) {
                    int nw = width ? l->w : o->w, nh = width ? o->h : l->h;
                    if (o->has_size_enforcers()) o->clamp_size(nw, nh);
                    nw = std::max(nw, 1);
                    nh = std::max(nh, 1);
                    o->w = nw;
                    o->h = nh;
                }
        };
        link(l->link_width, true);
        link(l->link_height, false);
        c->layouts.push_back(l);
    }
    if (!c->layouts.empty()) c->current = c->layouts.front().get();
    return c;
}

const XmlNode& Engine::generic_container(bool status) {
    if (m_generic[status]) return *m_generic[status];
    auto node = [](const char* tag, std::initializer_list<std::pair<const char*, const char*>> attrs) {
        auto n = std::make_unique<XmlNode>();
        n->tag = tag;
        for (const auto& [k, v] : attrs) n->attrs.emplace_back(k, v);
        return n;
    };
    auto holder = node("windowholder", {{"x", "0"}, {"y", "0"}, {"w", "0"}, {"h", "0"}, {"relatw", "1"}, {"relath", "1"}, {"hold", "@ALL@"}});
    // As Winamp's built-in resizable_status/nostatus containers (freeform/xml/wasabi/xml/components.xml):
    // minimum 275x116 at 275,0; no size given, so BaseWnd's suggested 320x200.
    auto layout = node("layout", {{"id", "normal"}, {"minimum_w", "275"}, {"minimum_h", "116"}, {"default_w", "320"}, {"default_h", "200"}});
    const bool has_status = m_skin->groupdef("wasabi.standardframe.statusbar") != nullptr;
    const bool has_plain = m_skin->groupdef("wasabi.standardframe.nostatusbar") != nullptr;
    const char* frame = (status ? has_status : !has_plain && has_status) ? "wasabi:standardframe:status"
                        : has_plain                                     ? "wasabi:standardframe:nostatus"
                                                                        : nullptr;
    if (frame) {
        // the skin's frame, the element as its content: content="component.content.group" - the skin's own when it
        // defines one (the last definition: Urban_Terror_2_6's, a <component> inset at 4,13), else Winamp's (a
        // WindowHolder over the whole client area)
        std::string content_id = "component.content.group";
        if (!m_skin->groupdef(content_id)) {
            content_id = std::string("fb2k.component.content") + (status ? ".status" : "");
            auto content = node("groupdef", {{"id", content_id.c_str()}});
            content->children.push_back(std::move(holder));
            m_skin->add_groupdef(std::move(content));
        }
        layout->children.push_back(node(frame, {{"x", "0"}, {"y", "0"}, {"w", "0"}, {"h", "0"}, {"relatw", "1"}, {"relath", "1"},
                                                {"content", content_id.c_str()}}));
    } else {
        // No frame in the skin (Winamp would use its own system frame art, which isn't ours to copy):
        // our drawn frame - dark body, 1 px border, title bar with the window's name (drags the window),
        // close button and a resize grip; the element inside. Its colors: the system skin's wsz.frame.*.
        auto add = [&](const char* tag, std::initializer_list<std::pair<const char*, const char*>> attrs) {
            layout->children.push_back(node(tag, attrs));
        };
        add("rect", {{"x", "0"}, {"y", "0"}, {"w", "0"}, {"h", "0"}, {"relatw", "1"}, {"relath", "1"}, {"filled", "1"}, {"color", "wsz.frame.background"}});
        add("rect", {{"x", "1"}, {"y", "1"}, {"w", "-2"}, {"h", "14"}, {"relatw", "1"}, {"filled", "1"}, {"color", "wsz.frame.titlebar"}});
        add("rect", {{"x", "0"}, {"y", "0"}, {"w", "0"}, {"h", "0"}, {"relatw", "1"}, {"relath", "1"}, {"color", "wsz.frame.border"}});
        add("layer", {{"id", "mousetrap"}, {"x", "0"}, {"y", "0"}, {"w", "-16"}, {"h", "16"}, {"relatw", "1"}, {"move", "1"}});
        add("text", {{"id", "window.titlebar.title"}, {"x", "6"}, {"y", "1"}, {"w", "-26"}, {"h", "14"}, {"relatw", "1"}, {"default", ":componentname"},
                     {"font", "Tahoma"}, {"fontsize", "13"}, {"color", "wsz.frame.title"}, {"valign", "center"}, {"ghost", "1"}});
        add("button", {{"id", "close"}, {"x", "-16"}, {"y", "1"}, {"w", "15"}, {"h", "14"}, {"relatx", "1"}, {"action", "CLOSE"}, {"tooltip", "Close"}});
        add("text", {{"x", "-16"}, {"y", "1"}, {"w", "15"}, {"h", "14"}, {"relatx", "1"}, {"default", "x"}, {"font", "Tahoma"}, {"fontsize", "13"},
                     {"color", "wsz.frame.close"}, {"align", "center"}, {"valign", "center"}, {"ghost", "1"}});
        holder->attrs = {{"x", "4"}, {"y", "17"}, {"w", "-8"}, {"h", status ? "-35" : "-21"}, {"relatw", "1"}, {"relath", "1"}, {"hold", "@ALL@"}};
        layout->children.push_back(std::move(holder));
        // With a status bar, as Winamp's own frame (standardframe.xml: 4,-17 w -23 h 15): it holds the playlist's
        // buttons, which Winamp shows nowhere else.
        if (status)
            add("layoutstatus", {{"id", "standardframe.layoutstatus"}, {"x", "4"}, {"y", "-17"}, {"w", "-23"}, {"h", "15"}, {"relaty", "1"},
                                 {"relatw", "1"}, {"exclude", "{system}"}});
        // resize grip: three dots in the corner, over the element's edge
        for (const char* xy : {"-5,-5", "-8,-5", "-5,-8"}) {
            const std::string s = xy;
            const std::string x = s.substr(0, s.find(',')), y = s.substr(s.find(',') + 1);
            layout->children.push_back(node("rect", {{"x", x.c_str()}, {"y", y.c_str()}, {"w", "2"}, {"h", "2"}, {"relatx", "1"}, {"relaty", "1"},
                                                     {"filled", "1"}, {"color", "wsz.frame.grip"}}));
        }
        add("layer", {{"id", "resizer"}, {"x", "-12"}, {"y", "-12"}, {"w", "12"}, {"h", "12"}, {"relatx", "1"}, {"relaty", "1"}, {"resize", "bottomright"}});
    }
    m_generic[status] = node("container", {{"id", "fb2k.component"}, {"dynamic", "1"}, {"default_x", "275"}, {"default_y", "0"}});
    m_generic[status]->children.push_back(std::move(layout));
    return *m_generic[status];
}

Container* Engine::open_component(const std::string& id, const std::wstring& name, bool status) {
    if (Container* c = find_container(id)) return c;
    // As SkinParser::loadContainerForWindowHolder with gen_ff's WASABI_DEFAULT_STDCONTAINER: the last container
    // with that id - the skin's "resizable_status" (or, without a status bar, "resizable_nostatus"), else Winamp's
    // own (freeform/xml/wasabi/xml/components.xml, always loaded: generic_container). A skin's other generic
    // (hold="@all@") containers come after that id, so they're never used here (Anexa's "Component", minimum
    // 303x232: Winamp's 320x200 instead).
    const char* preferred = status ? "resizable_status" : "resizable_nostatus";
    const XmlNode* tmpl = nullptr;
    const auto& all = m_skin->containers();
    for (auto it = all.rbegin(); it != all.rend(); ++it)
        if (iequals((*it)->get("id"), preferred)) { // GuiTree::getContainerById: by id alone
            tmpl = *it;
            break;
        }
    if (!tmpl) tmpl = &generic_container(status);
    Ref<Container> c = build_container(*tmpl);
    if (!status) { // a skin template with a status bar anyway: hide it (not a frame's system-buttons one)
        std::function<void(Group&)> hide = [&](Group& g) {
            for (const auto& o : g.children) {
                if (o->is_a(cls::LayoutStatus) && to_lower(o->get_param("includeonly")).find("{system}") == std::string::npos)
                    o->set_visible(false);
                else if (auto* sub = dynamic_cast<Group*>(o.get())) hide(*sub);
            }
        };
        for (const auto& l : c->layouts) hide(*l);
    }
    c->id = id;
    c->name = tweak_container_name(name);
    c->dynamic = true;
    c->default_visible = false;
    m_containers.push_back(c);
    for (const auto& l : c->layouts) l->layout_now();
    const std::vector<Ref<Layout>> layouts = c->layouts;
    for (const auto& l : layouts) start_scripts(*l);
    return c.get();
}

void Engine::start() {
    if (m_started) return;
    m_started = true;
    m_last_title = m_host.title(); // gen_ff's Core takes it before the scripts (its constructor's gotCallback)
    for (const auto& g : m_skin->gaps()) m_param_gaps.insert(g); // definitions we don't apply
    // The color theme chosen for this skin last time.
    const std::wstring theme = m_host.get_private(L"foo_winamp_skins", L"colortheme:" + m_skin->file_name(), L"");
    for (const auto& s : m_skin->gamma_sets())
        if (!theme.empty() && iequals(s.id, narrow(theme))) m_skin->set_gamma_set(s.id);
    // Containers and layouts.
    for (const XmlNode* cn : m_skin->containers()) {
        Ref<Container> c = build_container(*cn);
        // a later window under an id already taken (SkinData::collect keeps it when its name differs): keyed apart
        // ("<id>_2", ...) for its saved state and the tests; a script's getContainer(id) finds the first, as
        // Wasabi's SkinParser::getContainer does
        if (!c->id.empty() && find_container(c->id))
            for (int n = 2;; ++n)
                if (!find_container(c->id + "_" + std::to_string(n))) {
                    c->id += "_" + std::to_string(n);
                    break;
                }
        m_containers.push_back(c);
    }
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) {
            l->layout_now();
            m_host.initial_place(*l);
        }

    // Scripts: group scripts (inner groups first), then skin-level ones. Scripts may add containers.
    const std::vector<Ref<Container>> initial = m_containers;
    // Each window in the layout it showed last time, before the scripts look at it.
    for (const auto& c : initial)
        if (Layout* l = c->get_layout(m_host.initial_layout(c->id)); l && !c->visible) c->current = l;
    for (const auto& c : initial) {
        const std::vector<Ref<Layout>> layouts = c->layouts;
        for (const auto& l : layouts) start_scripts(*l);
    }
    for (const XmlNode* sn : m_skin->scripts()) {
        if (auto s = load_script(*sn, nullptr)) {
            Script* raw = s.get();
            m_skin_scripts.push_back(std::move(s));
            start_script(*raw);
        }
    }
    for (const auto& c : initial)
        if (!c->visible && m_host.initial_visible(c->id, c->default_visible)) c->show();
    // The skin part iterator moves once the skin's windows are built: every text color then filtered again (an RGB
    // one set after a fetch included); what's made or set later keeps the Text::color_raw rule
    std::function<void(Group&)> refilter = [&](Group& g) {
        for (const auto& o : g.children) {
            if (auto* t = dynamic_cast<Text*>(o.get())) t->color_raw = false;
            if (auto* sub = dynamic_cast<Group*>(o.get())) refilter(*sub);
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) refilter(*l);
    // SColorMgr::skincb_onLoaded: the skin is loaded (Ebonite's colour changer sets its colour theme groups there)
    fire_instances(cls::ColorMgr, "onloaded");
    // Winamp reloads cfgattrib= buttons from their config items once the skin is up (its items' change callbacks,
    // ToggleButton::onReloadConfig), not at later layout shows: Ebonite's SHUF, lit by its main layout's onSetVisible
    // from its own "shuffle" attribute (1 by default), is off at start but lit after a switch to compact or stick.
    sync_cfg_objects();
}

void Engine::stop() {
    if (!m_started) return;
    close_about();
    fire_system("onscriptunloading");
    const std::vector<Ref<Container>> all = m_containers;
    for (const auto& c : all)
        for (const auto& l : c->layouts)
            if (l->shown) hide(l.get());
    for (const auto& c : all) {
        for (const auto& l : c->layouts) l->kill();
        c->kill();
    }
    // the scripts' variables hold their groups' objects, and the groups own the scripts: let go, or every scripted
    // group outlives the engine (each harness probe's whole skin, bitmaps and all)
    for (const auto& c : all)
        for (const auto& l : c->layouts) {
            std::vector<Script*> ss;
            collect_scripts(*l, ss);
            for (Script* s : ss) s->release_objects();
        }
    for (const auto& s : m_skin_scripts) s->release_objects();
    m_containers.clear();
    m_skin_scripts.clear();
    m_live_scripts.clear();
    m_timers.clear();
    m_instances.clear();
    config_items.clear();
    m_started = false;
}

bool Engine::LiveOrder::operator()(const Script* a, const Script* b) const { return a->live_seq < b->live_seq; }

void Engine::start_script(Script& s) {
    s.live_seq = ++m_live_seq;
    m_live_scripts.insert(&s);
    Value none;
    Script* prev = m_current;
    m_current = &s;
    s.fire(s.system(), "onscriptloaded", nullptr, 0);
    m_current = prev;
    // The attributes the group doesn't know itself reach its scripts after load (Wasabi's Group::startScripts
    // sends its xuiparams, which Group::onUnknownXuiParam collects: x, y, w, h and the other GuiObject
    // parameters stay with the group, e.g. Prakrit's GlowButton frames keep their own width)
    if (s.group) {
        const std::vector<std::pair<std::string, std::string>> params = s.group->unknown_params;
        for (const auto& [k, v] : params) {
            Value args[2] = {Value::of_string(widen(k)), Value::of_string(widen(v))};
            m_current = &s;
            s.fire(s.system(), "onsetxuiparam", args, 2);
        }
        m_current = prev;
    }
}

void Engine::group_unknown_param(Group& g, const std::string& name, const std::string& value) {
    std::vector<Script*> live;
    for (const auto& s : g.scripts)
        if (m_live_scripts.count(s.get())) live.push_back(s.get());
    if (live.empty()) {
        g.unknown_params.emplace_back(name, value);
        return;
    }
    Ref<GuiObject> keep(&g);
    Value args[2] = {Value::of_string(widen(name)), Value::of_string(widen(value))};
    for (Script* s : live) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        s->fire(s->system(), "onsetxuiparam", args, 2);
        m_current = prev;
    }
}

void Engine::collect_scripts(Group& g, std::vector<Script*>& out) {
    for (const auto& c : g.children)
        if (auto* sub = dynamic_cast<Group*>(c.get())) collect_scripts(*sub, out);
    for (const auto& s : g.scripts) out.push_back(s.get());
}

// Wasabi's order (Group::reloadDefaults): inner groups first, then the group's scripts, then each child's
// onStartup and its notify values (guiobject_onStartup); a layout's own after its init (SkinParser).
void Engine::start_group_scripts(Group& g) {
    g.scripts_started = true;
    const std::vector<Ref<GuiObject>> kids = g.children;
    std::vector<Group::DeferredActuator> acts = std::exchange(g.deferred_actuators, {});
    size_t next = 0;
    auto act_until = [&](size_t at) {
        for (; next < acts.size() && acts[next].at <= at; ++next)
            for (const auto& o : acts[next].targets)
                if (o->alive()) perform_actuator(*o, *acts[next].node);
    };
    for (size_t i = 0; i < kids.size(); ++i) {
        act_until(i);
        if (auto* sub = dynamic_cast<Group*>(kids[i].get())) start_group_scripts(*sub);
    }
    act_until(SIZE_MAX);
    // SEQBand / SEQPreamp::onInit: an EQ slider takes the band's value (no event) before the group's scripts
    // load, so their onScriptLoaded reads it (Prakrit's bands size their cover from getPosition)
    for (const auto& c : kids)
        if (auto* sl = dynamic_cast<Slider*>(c.get()); sl && (sl->action == "eq_band" || sl->action == "eq_preamp"))
            sl->sync_from_player();
    std::vector<Script*> own;
    for (const auto& s : g.scripts) own.push_back(s.get());
    Group* prev_init = std::exchange(init_group, &g);
    for (Script* s : own)
        if (!m_live_scripts.count(s)) start_script(*s);
    for (const auto& c : kids)
        if (c->alive()) send_notifies(*c);
    init_group = prev_init;
}

bool Engine::not_created_yet(const GuiObject& o) const {
    if (!init_group) return false;
    std::vector<const GuiObject*> a, b; // from the window down
    for (const GuiObject* p = &o; p; p = p->parent()) a.insert(a.begin(), p);
    for (const GuiObject* p = init_group; p; p = p->parent()) b.insert(b.begin(), p);
    if (a.front() != b.front()) return false; // another window's
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    if (i == a.size() || i == b.size()) return false; // an ancestor of the group, or in it
    const auto* parent = dynamic_cast<const Group*>(a[i - 1]);
    if (!parent) return false;
    int ia = -1, ib = -1;
    for (size_t k = 0; k < parent->children.size(); ++k) {
        if (parent->children[k].get() == a[i]) ia = int(k);
        if (parent->children[k].get() == b[i]) ib = int(k);
    }
    // a later sibling itself exists (Group::onInit's fillGroup made it); what's in it doesn't until its own init
    return ia > ib && ib >= 0 && i + 1 < a.size();
}

void Engine::send_notifies(GuiObject& o) {
    // GuiObjectI::guiobject_onStartup: the object's onStartup, then its notify values
    fire(&o, "onstartup", nullptr, 0);
    if (!o.alive()) return;
    const std::vector<std::string> list = std::move(o.notify_list);
    o.notify_list.clear();
    for (const auto& n : list) {
        if (!o.alive()) return;
        Value args[4] = {Value::of_string(widen(n)), Value::of_string(L""), Value::of_int(0), Value::of_int(0)};
        fire(&o, "onnotify", args, 4);
    }
}

bool Engine::unplaced(const GuiObject& o) const {
    if (!starting || o.class_id() == cls::Layout) return false; // a layout is a real window, sized at its init
    for (const GuiObject* p = &o; p; p = p->parent())
        if (p == starting) return true;
    return false;
}

void Engine::start_scripts(Group& g) {
    Ref<GuiObject> keep(&g);
    Group* prev = std::exchange(starting, &g);
    // a layout's inner groups load their scripts in its Group::onInit, before Layout::loadSavedState sizes the window
    // to SUGGESTED_W/H held to the minimum/maximum: a limit a script sets then still bounds the first size
    // (PionNer3's standardframe_behavior: ColorThemes' minimum_w 270 -> 335)
    auto* lay = dynamic_cast<Layout*>(&g);
    const int lim[4] = {lay ? lay->min_w : 0, lay ? lay->min_h : 0, lay ? lay->max_w : 0, lay ? lay->max_h : 0};
    start_group_scripts(g);
    starting = prev;
    if (lay && lay->alive() && !lay->shown &&
        (lay->min_w != lim[0] || lay->min_h != lim[1] || lay->max_w != lim[2] || lay->max_h != lim[3])) {
        int nw = lay->w, nh = lay->h;
        if (lay->min_w > 0) nw = std::max(nw, lay->min_w);
        if (lay->min_h > 0) nh = std::max(nh, lay->min_h);
        if (lay->max_w > 0) nw = std::min(nw, lay->max_w);
        if (lay->max_h > 0) nh = std::min(nh, lay->max_h);
        if (nw != lay->w || nh != lay->h) lay->set_size(nw, nh, false);
    }
    if (g.is_a(cls::Layout) && g.alive()) send_notifies(g);
}

void Engine::stop_scripts(Group& g) {
    std::vector<Script*> list;
    collect_scripts(g, list);
    for (Script* s : list) {
        if (!m_live_scripts.count(s)) continue;
        s->fire(s->system(), "onscriptunloading", nullptr, 0);
        m_live_scripts.erase(s);
    }
}

bool Engine::handles(ScriptObject* obj, std::string_view lname) const {
    for (Script* s : m_live_scripts)
        if (s->handles(obj, lname)) return true;
    return false;
}

Value Engine::fire(ScriptObject* obj, std::string_view lname, const Value* args, int nargs) {
    Value ret = Value::of_int(0);
    last_fire_handled = last_fire_complete = false;
    if (!obj) return ret;
    Ref<ScriptObject> keep(obj);
    bool any = false;
    // Snapshot: handlers may load or unload scripts.
    std::vector<Script*> scripts;
    scripts.reserve(m_live_scripts.size());
    for (Script* s : m_live_scripts) scripts.push_back(s);
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        bool handled = false;
        Value r = s->fire(obj, lname, args, nargs, &handled);
        m_current = prev;
        if (handled) {
            ret = std::move(r);
            any = true;
            if (s->completed()) last_fire_complete = true;
        }
    }
    last_fire_handled = any;
    return ret;
}

void Engine::fire_instances(ClassId c, std::string_view lname, std::initializer_list<Value> args) {
    const std::vector<Ref<ScriptObject>> objs = m_instances;
    const std::vector<Value> a(args);
    for (const auto& o : objs)
        if (o->alive() && o->is_a(c)) fire(o.get(), lname, a.data(), int(a.size()));
}

void Engine::set_color_theme(const std::string& id, bool force) {
    if (iequals(m_skin->gamma_set(), id) && !force) return;
    m_skin->set_gamma_set(id);
    m_skin->gamma_changed();
    for (const auto& c : std::vector<Ref<Container>>(m_containers))
        for (const auto& l : std::vector<Ref<Layout>>(c->layouts)) l->reload_images();
    m_host.set_private(L"foo_winamp_skins", L"colortheme:" + m_skin->file_name(), widen(id));
    m_host.color_theme_changed();
    fire_system("oncolorthemechanged", {Value::of_string(widen(id))});
    fire_instances(cls::ColorMgr, "oncolorthemechanged", {Value::of_string(widen(id))});
}

std::string window_alias(std::string p) {
    p = to_lower(trim(p));
    if (const size_t semi = p.find(';'); semi != std::string::npos) p = trim(p.substr(0, semi)); // "guid:{...};name"
    if (p.rfind("guid:", 0) == 0) p = p.substr(5);
    static const std::pair<const char*, const char*> aliases[] = {
        {"pl", "pledit"}, {"pledit", "pledit"}, {"{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}", "pledit"},
        {"eq", "eq"},
        {"ml", "library"}, {"{6b0edf80-c9a5-11d3-9f26-00c04f39ffc6}", "library"},
        {"avs", "vis"}, {"vis", "vis"}, {"{0000000a-000c-0010-ff7b-01014263450c}", "vis"},
        {"vid", "video"}, {"video", "video"}, {"{f0816d7b-fffc-4343-80f2-e8199aa15cc3}", "video"},
        {"{b397a4ce-455a-4d62-8bf6-d0f91acb70e6}", "preferences"},
        {"{8dda9d48-b915-4320-a888-831a1d837516}", "about"},
        {"{53de6284-7e88-4c62-9f93-22ed68e6a024}", "colorthemes"}, // gen_ff's colorthemes_guid
        // gen_ff's lightning_bolt_guid: WINAMP_LIGHTNING_CLICK, Winamp's About (the Media Library instead when its
        // "attach to lightning bolt" option is on, off by default)
        {"{d6201408-476a-4308-bf1b-7baca1124b12}", "about"},
    };
    for (const auto& [from, to] : aliases)
        if (p == from) return to;
    return {};
}

std::string component_guid(const std::string& alias) {
    if (alias == "pledit") return "{45F3F7C1-A6F3-4EE6-A15E-125E92FC3F8D}";
    if (alias == "library") return "{6B0EDF80-C9A5-11D3-9F26-00C04F39FFC6}";
    if (alias == "vis") return "{0000000A-000C-0010-FF7B-01014263450C}";
    if (alias == "video") return "{F0816D7B-FFFC-4343-80F2-E8199AA15CC3}";
    return {};
}

std::string Engine::claimed_alias(const GuiObject* holder) const {
    for (const auto& [alias, h] : m_component_holders)
        if (h.get() == holder && h->alive()) return alias;
    return {};
}

static std::string holder_alias(const GuiObject& h) {
    for (const char* p : {"hold", "param", "component"})
        if (std::string a = window_alias(h.get_param(p)); !a.empty()) return a;
    return {};
}

bool Engine::component_visible(const std::string& alias) const {
    if (alias.empty()) return false;
    for (const auto& [a, h] : m_component_holders)
        if (a == alias && h->alive() && h->is_visible() && h->layout() && h->layout()->shown) return true;
    std::function<bool(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children) {
            if (!c->visible) continue;
            if (auto* sub = dynamic_cast<const Group*>(c.get())) {
                if (walk(*sub)) return true;
                continue;
            }
            if (c->is_a(cls::WindowHolder) && holder_alias(*c) == alias) return true;
        }
        return false;
    };
    for (const auto& c : m_containers) {
        const bool own = c->component == alias || window_alias(c->id) == alias;
        for (const auto& l : c->layouts) {
            if (!l->shown) continue;
            if (own || walk(*l)) return true;
        }
    }
    return false;
}

namespace {
// SkinParser::getComponentGuid (nsGUID::fromCharW): "{...}", "guid:{...}" or Wasabi's guid: names; lowercase, else ""
std::string param_guid(std::string p) {
    p = to_lower(trim(p));
    if (p.rfind("guid:{", 0) == 0) p = p.substr(5);
    static const std::pair<const char*, const char*> names[] = {
        {"guid:avs", "{0000000a-000c-0010-ff7b-01014263450c}"},
        {"guid:pl", "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}"}, {"guid:playlist", "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}"},
        {"guid:ml", "{6b0edf80-c9a5-11d3-9f26-00c04f39ffc6}"}, {"guid:musiclibrary", "{6b0edf80-c9a5-11d3-9f26-00c04f39ffc6}"},
        {"guid:library", "{6b0edf80-c9a5-11d3-9f26-00c04f39ffc6}"},
    };
    for (const auto& [from, to] : names)
        if (p == from) return to;
    if (p.size() == 38 && p.front() == '{' && p.back() == '}') return p;
    return {};
}
} // namespace

void Engine::notify_window_toggled(Container& c, bool shown) {
    // its contents' GUIDs: its own component, the ones its layouts' holders show
    std::vector<std::string> guids;
    auto add = [&](const std::string& alias) {
        if (std::string g = to_lower(component_guid(alias)); !g.empty()) guids.push_back(g);
    };
    add(c.component);
    std::function<void(const Group&)> holders = [&](const Group& g) {
        for (const auto& ch : g.children) {
            if (auto* sub = dynamic_cast<const Group*>(ch.get())) holders(*sub);
            else if (ch->is_a(cls::WindowHolder)) add(holder_alias(*ch));
        }
    };
    for (const auto& l : c.layouts) holders(*l);
    for (const auto& [a, h] : m_component_holders)
        if (h->alive() && h->layout() && h->layout()->container == &c) add(a);
    std::vector<Ref<Button>> hit;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& ch : g.children) {
            if (auto* sub = dynamic_cast<Group*>(ch.get())) walk(*sub);
            auto* b = dynamic_cast<Button*>(ch.get());
            if (!b || trim(b->param).empty()) continue;
            bool match = iequals(trim(b->param), c.id);
            if (!match) {
                const std::string g2 = param_guid(b->param);
                match = !g2.empty() && std::find(guids.begin(), guids.end(), g2) != guids.end();
            }
            if (match && b->activated != shown) hit.emplace_back(b);
        }
    };
    for (const auto& k : m_containers)
        for (const auto& l : k->layouts) walk(*l);
    for (const auto& b : hit) {
        if (!b->alive() || b->activated == shown) continue;
        b->activated = shown;
        b->invalidate();
        b->fire("onactivate", {Value::of_int(shown ? 1 : 0)});
    }
}

void Engine::hide_component(const std::string& alias) {
    if (alias.empty()) return;
    std::vector<Ref<GuiObject>> holders;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            else if (c->visible && c->is_a(cls::WindowHolder) && holder_alias(*c) == alias) holders.emplace_back(c);
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts)
            if (l->shown) walk(*l);
    for (const auto& h : holders)
        if (h->alive()) h->set_visible(false);
    for (const auto& c : std::vector<Ref<Container>>(m_containers))
        if (c->visible && (c->component == alias || window_alias(c->id) == alias)) c->hide();
}

bool Engine::playlist_in_holder() const {
    std::function<bool(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<const Group*>(c.get())) {
                if (walk(*sub)) return true;
                continue;
            }
            if (!dynamic_cast<const Placeholder*>(c.get()) || !c->is_a(cls::WindowHolder) || !c->is_visible()) continue;
            const std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
            if (ref.find("45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d") != std::string::npos || ref.find("guid:pl") != std::string::npos)
                return true;
        }
        return false;
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts)
            if (l->shown && walk(*l)) return true;
    return false;
}

Engine::ComponentHook Engine::hook_component_toggle(const std::string& alias, bool is_open) {
    const std::string guid = component_guid(alias);
    if (guid.empty()) return ComponentHook::none;
    // a holder a script gave it, still shown: the window open there
    GuiObject* held = nullptr;
    if (const auto it = m_component_holders.find(alias); it != m_component_holders.end()) {
        Layout* l = it->second->alive() ? it->second->layout() : nullptr;
        if (l && l->shown) held = it->second.get();
        else m_component_holders.erase(it);
    }
    const bool open = is_open || held;
    // the first script returning true cancels (checkAbortShowHideWindow)
    const Value cancel_args[] = {Value::of_string(widen(guid)), Value::of_bool(!open)};
    std::vector<Script*> scripts(m_live_scripts.begin(), m_live_scripts.end());
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        bool handled = false;
        const Value r = s->fire(s->system(), "ongetcancelcomponent", cancel_args, 2, &handled);
        m_current = prev;
        if (handled && r.type != VType::Object && r.to_bool()) return ComponentHook::cancelled;
    }
    if (held) {
        // SkinEmbedder::destroy: the window taken out, its container closed unless it's the main one
        m_component_holders.erase(alias);
        Layout* l = held->layout();
        if (l && l->container && !iequals(l->container->id, "main")) l->container->hide();
        return ComponentHook::closed;
    }
    if (open) return ComponentHook::none;
    // the first script returning a WindowHolder hosts it
    const Value look_args[] = {Value::of_string(widen(guid))};
    scripts.assign(m_live_scripts.begin(), m_live_scripts.end());
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        bool handled = false;
        const Value r = s->fire(s->system(), "onlookforcomponent", look_args, 1, &handled);
        m_current = prev;
        auto* h = handled && r.type == VType::Object ? dynamic_cast<GuiObject*>(r.obj()) : nullptr;
        if (!h || !h->alive() || !h->is_a(cls::WindowHolder)) continue;
        Layout* l = h->layout();
        if (!l || !l->container) continue;
        m_component_holders[alias] = h;
        h->set_param("param", "guid:" + guid); // what it shows (find_playlist_holders, holder_element)
        if (l->container->current != l) l->container->switch_to(l);
        if (!l->container->visible) l->container->show();
        return ComponentHook::hosted;
    }
    return ComponentHook::none;
}

void Engine::note_toggle_gaps() {
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            auto* b = dynamic_cast<Button*>(c.get());
            if (!b) continue;
            // gen_ff's menu actions (menuactions.cpp): SYSMENU is the right-click menu (appContextMenu's
            // triggerPopupMenu), as ours; CONTROLMENU the window options: their Opacity and Scaling as ours (Docked
            // Toolbar only for layouts with appbar=, a gap of its own); MENU/presets the EQ presets menu.
            if (b->action == "menu" && !iequals(trim(b->param), "presets"))
                note_param_gap("value", *b, "param", "menu:" + to_lower(b->param));
            if (b->action != "toggle") continue;
            const std::string alias = window_alias(b->param);
            // the playlist, library, video and visualization have stand-ins (generic windows, chosen in
            // Options), preferences and about foobar2000's; the EQ only the skin's
            // an empty one: no component and no container (SkinParser::toggleContainer), nothing toggles in Winamp
            if (trim(b->param).empty()) continue;
            // a name neither a GUID (nsGUID::fromCharW: "{...}", "guid:...") nor a container's id toggles nothing in
            // Winamp either (SkinParser::toggleContainer): Smokin_Aces' "openeq", whose script opens the panel itself
            const std::string lp = to_lower(trim(b->param));
            const bool guid = lp.rfind("{", 0) == 0 || lp.rfind("guid:", 0) == 0;
            if ((alias == "eq" && !find_container("eq")) || (alias.empty() && guid && !find_container(trim(b->param))))
                note_param_gap("value", *b, "param", "toggle:" + to_lower(b->param));
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
}

namespace {
ConfigAttributeObject* script_cfg_attr(Engine& e, const std::string& key) {
    const auto sep = key.find(';');
    if (sep == std::string::npos) return nullptr;
    ConfigItemObject* item = config_item(e, widen(key.substr(0, sep)), false);
    ConfigAttributeObject* a = item ? item->find(widen(key.substr(sep + 1))) : nullptr;
    // Winamp_Modern's checkbox names its attribute "... opacity = 100%", its scripts "... opacity < 100%": linked to
    // the scripts' one (by decision; in Winamp the checkbox doesn't reach the setting)
    if (item && !a && key.compare(sep + 1, std::string::npos, "animate video/vis drawer (disabled if opacity = 100%)") == 0)
        a = item->find(L"Animate Video/Vis Drawer (disabled if opacity < 100%)");
    return a && a->declared ? a : nullptr;
}
constexpr wchar_t options_menu_item[] = L"{1828d28f-78dd-4647-8532-eba504b8fc04}"; // skin_declares_options
} // namespace

bool Engine::cfg_known(const std::string& key) { return key == cfg_desktop_alpha || cfg_attrib_supported(key) || script_cfg_attr(*this, key); }

bool Engine::cfg_get_string(const std::string& key, std::wstring& value) {
    if (cfg_attrib_supported(key) || key == cfg_desktop_alpha) {
        int v = 0;
        if (!cfg_get(key, v)) return false;
        value = std::to_wstring(v);
        return true;
    }
    ConfigAttributeObject* a = script_cfg_attr(*this, key);
    if (!a) return false;
    value = a->get();
    return true;
}

void Engine::cfg_set_string(const std::string& key, const std::wstring& value) {
    if (cfg_attrib_supported(key)) cfg_set(key, _wtoi(value.c_str()));
    else if (ConfigAttributeObject* a = script_cfg_attr(*this, key)) a->set(value, true);
}

bool Engine::cfg_get(const std::string& key, int& value) {
    if (key == cfg_desktop_alpha) {
        value = 1;
        return true;
    }
    if (cfg_attrib_supported(key)) return m_host.cfg_attrib(key, value);
    ConfigAttributeObject* a = script_cfg_attr(*this, key);
    if (!a) return false;
    value = _wtoi(a->data.c_str());
    return true;
}

void Engine::cfg_set(const std::string& key, int value) {
    if (key == cfg_desktop_alpha) return;
    if (cfg_attrib_supported(key)) m_host.set_cfg_attrib(key, value);
    else if (ConfigAttributeObject* a = script_cfg_attr(*this, key)) a->set(std::to_wstring(value), true);
}

void Engine::sync_cfg_objects() {
    // Script config attributes mapped to foobar2000's settings: onDataChanged when those change.
    for (const auto& [k, o] : config_items)
        for (const auto& a : static_cast<ConfigItemObject*>(o.get())->attrs)
            if (cfg_attrib_supported(a->key())) {
                const std::wstring v = a->get();
                if (v != a->data) {
                    a->data = v;
                    fire(a.get(), "ondatachanged", nullptr, 0);
                }
            }
    // As Wasabi's SAWnd: every Vis takes the global analyser mode when it changes.
    int sa = 1;
    const bool sa_changed = m_host.cfg_attrib(cfg_sa_mode, sa) && sa != m_sa_mode_seen;
    if (sa_changed) m_sa_mode_seen = sa;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            if (auto* vis = dynamic_cast<Vis*>(c.get()); vis && sa_changed && vis->mode != sa) {
                vis->mode = sa;
                vis->invalidate();
            }
            int v = 0;
            if (c->cfgattrib.empty() || !cfg_get(c->cfgattrib, v)) continue;
            if (auto* b = dynamic_cast<Button*>(c.get()); b && b->toggle) b->set_cfg_value(v);
            else if (auto* w = dynamic_cast<WasabiObject*>(c.get()); w && w->checked != w->checked_by(v)) {
                w->checked = w->checked_by(v);
                w->invalidate();
            }
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
}

void Engine::sync_cfg_sliders(const std::string& key) {
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            else if (auto* s = dynamic_cast<Slider*>(c.get()); s && s->cfgattrib == key) s->sync_from_player();
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
}

void Engine::set_every_vis_mode(int mode) {
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            if (auto* vis = dynamic_cast<Vis*>(c.get()); vis && vis->mode != mode) {
                vis->mode = mode;
                vis->invalidate();
            }
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
}

void Engine::note_cfg_gaps() {
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            if (c->cfgattrib.empty() || cfg_known(c->cfgattrib)) continue;
            // Winamp3's playlist option: gen_ff's "Playlist Editor" item has only Shuffle and Repeat (wa2cfgitems.cpp);
            // no ";attribute" (shark5's "guid:{...}"): GuiObjectI::setCfgAttr links nothing.
            if (c->cfgattrib == "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d};show numbers in playlist" ||
                c->cfgattrib.find(';') == std::string::npos)
                m_param_gaps.insert("param ignored: " + to_lower(c->tag.empty() ? std::string(c->class_name()) : c->tag) + ".cfgattrib=" +
                                    c->cfgattrib.substr(0, 60) + " (no effect in Winamp 5)");
            else note_param_gap("value", *c, "cfgattrib", c->cfgattrib);
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
    // Script config attributes read from Winamp's items (not declared by the skin, not ours).
    for (const auto& [k, o] : config_items) {
        auto* item = static_cast<ConfigItemObject*>(o.get());
        if (_wcsicmp(item->ident().c_str(), options_menu_item) == 0) continue;
        for (const auto& a : item->attrs) {
            const std::string key = a->key();
            if (a->declared || key == cfg_desktop_alpha || key == cfg_text_ticker_speed || key == cfg_find_open_rect || cfg_attrib_supported(key) ||
                declined_feature(key))
                continue;
            // Wasabi's skinned popup menu (its alpha) isn't built into Winamp 5: its menus are Win32 ones.
            if (key == "{9149c445-3c30-4e04-8433-5a518ed0fdde};popup menu alpha") m_param_gaps.insert("param ignored: config " + key + " (no effect in Winamp 5)");
            else m_param_gaps.insert("param config: " + key.substr(0, 80));
        }
    }
}

void Engine::note_noop(const ScriptObject& self, const char* lname) {
    const std::string key = std::string(self.class_name()) + "." + lname;
    if (const char* why = ignored_script(key)) {
        if (m_unknown_logged.insert("ignored:" + key).second) log_debug("ignored: " + key + " (" + why + ")");
    } else if (!declined_script(key) && m_unknown_logged.insert("noop:" + key).second && m_unknown_logged.size() < 400)
        log_gap(key, "no-op: " + key);
}

std::string cfg_key(const std::string& item, const std::string& attr) {
    std::string i = to_lower(trim(item));
    if (i == "options") i = "{280876cf-48c0-40bc-8e86-73ce6bb462e5}";              // Wasabi's Options
    else if (i == "playlist editor") i = "{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}"; // gen_ff's
    else if (i == "skins and ui tweaks") i = "{9149c445-3c30-4e04-8433-5a518ed0fdde}"; // Wasabi's UIOptions
    return i + ";" + to_lower(trim(attr));
}

// Crossfading; gen_ff's AVS "Random" (the vis plug-in's random presets: foobar2000's hosted vis element has none we
// could drive).
bool declined_feature(const std::string& s) {
    return s.find("crossfad") != std::string::npos || s.find("{0000000a-000c-0010-ff7b-01014263450c};random") != std::string::npos ||
           s.find(";prevent video") != std::string::npos; // gen_ff's SkinTweaks video options: foobar2000 plays no video
}

bool declined_script(const std::string& key) {
    static const char* const declined[] = {
        // The embedded web browser: shown as its address only, by decision.
        "System.navigateurlbrowser", "System.popmainbrowser", "System.getmainbrowser",
        // Video: foobar2000 plays none (System.isvideo is 0).
        "System.hasvideosupport", "System.getidealvideowidth", "System.getidealvideoheight",
        "System.setvideofullscreen",
        // Docked toolbars (layout appbar=): declined, superseded by Windows 7's Aero Snap.
        "Layout.ondock", "Layout.onundock"};
    if (_strnicmp(key.c_str(), "Browser.", 8) == 0) return true;
    return std::any_of(std::begin(declined), std::end(declined), [&](const char* d) { return _stricmp(key.c_str(), d) == 0; });
}

bool winamp_inert_script(const std::string& key) {
    // nothing in Winamp 5 calls SystemObject::onQuit; no QueryList in Winamp 5; init: a method, never fired as an
    // event; Wac.sendCommand: a dummy (wacobj.cpp); System.getWac: null (no WASABI_COMPILE_COMPONENTS);
    // System.setMenuTransparency: Winamp 3 only (WA3COMPATIBILITY); Slider.lock/unlock: empty (PSliderWnd::lock)
    static const char* const inert[] = {"System.onquit", "QueryList.onresetquery", "Wac.sendcommand", "System.getwac",
                                        "System.setmenutransparency", "Slider.lock", "Slider.unlock"};
    if (key.size() > 5 && _stricmp(key.c_str() + key.size() - 5, ".init") == 0) return true;
    return std::any_of(std::begin(inert), std::end(inert), [&](const char* i) { return _stricmp(key.c_str(), i) == 0; });
}

bool winamp_lacks_tag(const std::string& tag) {
    const std::string t = to_lower(tag);
    // no such tag in Winamp (LayoutStatus misspelt; its browser is <browser>); Wasabi's SvcWnd and media library
    // database widgets, not built into Winamp 5; a plug-in's objects, not Winamp's
    static const char* const none[] = {"layoutstatu", "winamp:browser", "svc", "querydrag", "queryline", "queryresults",
                                       "filterlist", "modernsongticker", "medialibrary:addmusic", "shoutcast:add"};
    if (std::any_of(std::begin(none), std::end(none), [&](const char* n) { return t == n; })) return true;
    // a tag its author turned off with a leading underscore (CardiumII's <_grid>): no XUI object of that name
    if (!t.empty() && t[0] == '_') return true;
    return t.rfind("sc:", 0) == 0 || t.rfind("centro:", 0) == 0 || t.rfind("classicpro2:", 0) == 0;
}

const char* ignored_script(const std::string& key) {
    if (_stricmp(key.c_str(), "System.getalbumart") == 0) return "Winamp's online cover lookup, disabled in Winamp since 2012";
    if (_stricmp(key.c_str(), "System.getlanguageid") == 0) return "Winamp's language pack; foobar2000 has none";
    // Winamp's EQ band set (classic or ISO) switched in Preferences; foobar2000's equalizer bands are fixed
    if (_stricmp(key.c_str(), "System.oneqfreqchanged") == 0) return "foobar2000 has no EQ frequency setting";
    // SystemObject::browsercb_onOpenURL: Winamp's browser service asked to open a page (Media Library online
    // services, menu links), which a script may take over (Bento's Browser panel); foobar2000 has no player browser
    // declared in std.mi ("Requires 5.5") but not among Wasabi's System events (systemobj.cpp): Winamp never fires it
    if (_stricmp(key.c_str(), "System.oncurrenttrackrated") == 0) return "never fired by Winamp";
    // GuiObject's onAccelerator (guiobject_onAccelerator): nothing in Winamp 5 calls it; System.onAccelerator is
    // fired (Alpha_Media_Player_X5's Layout.onAccelerator)
    if (key.size() > 14 && _stricmp(key.c_str() + key.size() - 14, ".onaccelerator") == 0 && _strnicmp(key.c_str(), "System.", 7) != 0)
        return "never fired by Winamp (only System.onAccelerator is)";
    if (_stricmp(key.c_str(), "System.onopenurl") == 0) return "foobar2000 has no player browser to open pages in";
    // BaseWnd::setFocus: the keyboard focus to the vis's window; SAWnd takes no keys
    if (_stricmp(key.c_str(), "Vis.setfocus") == 0) return "no effect in Winamp 5";
    // SliderWnd::onKeyDown: a focused slider takes Left/Right/Home/End (Beat-Sugar); keyboard focus declined
    if (_stricmp(key.c_str(), "Slider.setfocus") == 0) return "keyboard focus not supported (by decision)";
    // Only Quinto_5.4 calls it, on the paths its HTML pages (Browser objects) give back: we have no nested browser
    if (_stricmp(key.c_str(), "System.urldecode") == 0) return "only reached through a skin's Browser pages; no nested browser";
    return nullptr;
}

bool cfg_attrib_supported(const std::string& key) {
    return key == cfg_always_on_top || key == cfg_repeat || key == cfg_shuffle || key == cfg_sa_mode || key == cfg_tooltips ||
           key == cfg_docking;
}

// VIS_*: the hosted vis element's presets, full screen and menu: foobar2000 has no such interface.
bool declined_action(const std::string& a) {
    return a.rfind("mb_", 0) == 0 || a.rfind("vid_", 0) == 0 || a.rfind("vis_", 0) == 0;
}

static int pe_menu(const std::string& a) {
    static const char* const names[] = {"pe_add", "pe_rem", "pe_sel", "pe_misc", "pe_list"};
    for (int i = 0; i < 5; ++i)
        if (a == names[i]) return i;
    return -1;
}

bool is_supported_button_action(const std::string& a) {
    if (a.rfind("menu:", 0) == 0 && menu_supported(a.substr(5))) return true; // gen_ff's MENU:WA5:* actions
    static const char* const known[] = {
        // the UI (ModernUI::action)
        "play", "pause", "stop", "prev", "next", "eject", "close", "close_window", "minimize", "toggle", "switch", "menu",
        "sysmenu", "windowmenu", "controlmenu", "main_menu", "prefs", "preferences", "about", "eq_toggle", "eq_auto",
        "view_file_info", "trackinfo", "toggle_always_on_top", "volume_up", "volume_down", "reload_skin", "repeat", "shuffle",
        "toggle_repeat", "toggle_shuffle", "pe_add", "pe_rem", "pe_sel", "pe_misc", "pe_list", "rewind_5s", "ffwd_5s",
        "vid_misc", // the video options button: our main menu (foobar2000 plays no video)
        "vis_menu", // the AVS options button: our main menu too
        "wa5:prefs", // Preferences at Winamp's page dblclickparam= / param= names (ModernUI::action)
        "eject_dir", "eject_url", "eq_reset", // Add folder, Add location; bands to 0 dB
        "pe_listoflists", // the library's playlists: foobar2000's playlists to switch to
        "ml_sendto",      // the library's Send to menu for the current entry: foobar2000's context menu of the track
        "vis_cfg",  // the same button set to open the configuration: Preferences, the Modern page (the vis element)
        // Button itself (ComponentBucket scrolling) and action_target objects (color themes list)
        "cb_prev", "cb_next", "cb_prevpage", "cb_nextpage", "colorthemes_switch", "colorthemes_next", "colorthemes_previous"};
    return std::any_of(std::begin(known), std::end(known), [&](const char* k) { return a == k; });
}

bool winamp_knows_action(const std::string& a) {
    // SkinParser's action list (skinparse.cpp; "none" is ACTION_NONE: nothing) and the actions gen_ff registers
    // (wa2coreactions.cpp, menuactions.cpp). Anything else finds no svc_action: the click does nothing in Winamp.
    static const char* const known[] = {
        "about", "mb_forward", "mb_back", "mb_url", "mb_home", "mb_stop", "mb_refresh", "text_larger", "text_smaller",
        "preferences", "view_file_info", "doublesize", "add_bookmark", "menu", "sysmenu", "windowmenu", "controlmenu",
        "cb_next", "cb_prev", "cb_prevpage", "cb_nextpage", "endmodal", "minimize", "maximize", "close", "close_window",
        "switch", "toggle", "reload_skin", "enforce_minmax", "toggle_always_on_top",
        "prev", "play", "pause", "stop", "next", "eject", "eject_url", "eject_dir", "seek", "volume", "pan", "volume_up",
        "volume_down", "rewind_5s", "ffwd_5s", "toggle_repeat", "toggle_shuffle", "toggle_crossfader", "mute", "eq_toggle",
        "eq_preamp", "eq_band", "eq_auto", "eq_reset", "play_cd1", "play_cd2", "play_cd3", "play_cd4", "wa5:prefs",
        "menu:wa5:file", "menu:wa5:play", "menu:wa5:options", "menu:wa5:windows", "menu:wa5:help", "menu:wa5:pe_file",
        "menu:wa5:pe_playlist", "menu:wa5:pe_sort", "menu:wa5:pe_help", "menu:wa5:ml_file", "menu:wa5:ml_view",
        "menu:wa5:ml_help", "pe_add", "pe_rem", "pe_sel", "pe_misc", "pe_list", "pe_listoflists", "vid_fs", "vid_1x",
        "vid_2x", "vid_tv", "vid_misc", "vis_next", "vis_prev", "vis_fs", "vis_cfg", "vis_menu", "trackinfo", "trackmenu",
        "ml_sendto"};
    return std::any_of(std::begin(known), std::end(known), [&](const char* k) { return a == k; });
}

void Engine::run_action(GuiObject& from, const std::string& action, const std::string& param) {
    const std::string target = from.get_param("action_target");
    // As Wasabi's Button: an action_target found gets the action alone (screen coordinates of the click).
    if (!target.empty())
        if (Layout* l = from.layout())
            if (GuiObject* t = l->find_object(target)) {
                const POINT c = m_host.cursor_pos();
                send_action(*t, action, param, to_script(c.x), to_script(c.y), 0, 0, &from);
                return;
            }
    // MENU:WA5:File...: the menu a Menu object of that name opens, under the button
    if (const std::string la = to_lower(action); la.rfind("menu:", 0) == 0 && menu_supported(la.substr(5))) {
        if (Layout* l = from.layout()) m_host.player_menu(la.substr(5), *l, from.rect());
        return;
    }
    if (iequals(action, "pe_listoflists")) {
        if (Layout* l = from.layout()) m_host.playlists_popup(*l, from.rect());
        return;
    }
    if (const int m = pe_menu(to_lower(action)); m >= 0) {
        if (Layout* l = from.layout()) m_host.playlist_menu(m, l, from.rect());
        return;
    }
    m_host.action(action, param, from.layout());
}

int Engine::send_action(GuiObject& target, const std::string& action, const std::string& param, int x, int y, int p1,
                        int p2, GuiObject* source) {
    Ref<ScriptObject> keep(&target);
    target.on_action(action, param);
    if (target.alive())
        target.fire("onaction", {Value::of_string(widen(action)), Value::of_string(widen(param)), Value::of_int(x),
                                Value::of_int(y), Value::of_int(p1), Value::of_int(p2),
                                source && source->alive() ? Value::of_object(source) : Value::null_object()});
    return 1;
}

void Engine::fire_system(std::string_view lname, std::initializer_list<Value> args) {
    std::vector<Script*> scripts(m_live_scripts.begin(), m_live_scripts.end());
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        s->fire(s->system(), lname, args.begin(), int(args.size()));
        m_current = prev;
    }
}

bool Engine::key_down(Layout& l, const std::string& key) {
    if (key.empty()) return false;
    for (const std::string section : {to_lower(l.id), std::string("general")}) {
        if (section.empty()) continue;
        const std::string* found = m_skin->accelerator(section, key);
        if (!found) continue;
        const std::string action = *found;
        // SystemObject::onAccelerator: every script's handler until one completes, their int results or'ed
        int r = 0;
        const Value args[] = {Value::of_string(widen(action)), Value::of_string(widen(section)), Value::of_string(widen(key))};
        Ref<Layout> keep(&l);
        std::vector<Script*> scripts(m_live_scripts.begin(), m_live_scripts.end());
        for (Script* s : scripts) {
            if (!m_live_scripts.count(s) || s->disabled) continue;
            Script* prev = m_current;
            m_current = s;
            const Value v = s->fire(s->system(), "onaccelerator", args, 3);
            m_current = prev;
            if (v.type == VType::Int || v.type == VType::Bool) r |= v.i;
            if (s->completed()) break;
        }
        // Main::doAction(SkinParser::getAction): a skin action name, as a button's action=
        if (r == 0 && l.alive()) {
            const std::string a = to_lower(action);
            if (is_supported_button_action(a)) m_host.action(a, "", &l);
        }
        return true;
    }
    // SystemObject::onKeyDown: every script's handler until one completes
    const Value arg = Value::of_string(widen(key));
    std::vector<Script*> scripts(m_live_scripts.begin(), m_live_scripts.end());
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        Script* prev = m_current;
        m_current = s;
        s->fire(s->system(), "onkeydown", &arg, 1);
        m_current = prev;
        if (s->completed()) return true;
    }
    return false;
}

Value Engine::call(Script* s, ScriptObject* self, ClassId declared, const std::string& lname, const MethodSig* sig,
                   const Value* args, int nargs) {
    if (!self || !self->alive()) {
        // ours: the null came from something we lack (report: script errors); else the skin's own, Winamp's too
        const bool ours = self == nullptr && std::exchange(m_self_null_ours, false);
        if (m_unknown_logged.insert((ours ? "null:" : "nullw:") + lname).second && m_unknown_logged.size() < 600)
        {
            const std::string m = "script " + (s ? s->name() : std::string()) + ": " + lname + "() called on a null object";
            if (ours) log(m);
            else log_debug(m + " (Winamp's too)");
        }
        return default_value(sig);
    }
    m_self_null_ours = false;
    NativeFn fn = find_method(self->class_id(), lname);
    if (!fn && declared >= 0) fn = find_method(declared, lname);
    if (!fn && lname.size() > 2 && lname[0] == 'o' && lname[1] == 'n') {
        // Calling an event like a method triggers the script handlers.
        return fire(self, lname, args, nargs);
    }
    if (!fn) {
        const std::string key = std::string(self->class_name()) + "." + lname;
        if (const char* why = ignored_script(key)) {
            if (m_unknown_logged.insert("ignored:" + key).second) log_debug("ignored: " + key + " (" + why + ")");
        } else if (!declined_script(key) && m_unknown_logged.insert(key).second && m_unknown_logged.size() < 600) {
            log_gap(key, "not implemented: " + key);
        }
        Value d = default_value(sig ? sig : find_signature(self->class_id(), lname));
        d.null_ours = d.type == VType::Object;
        return d;
    }
    Ref<ScriptObject> keep(self);
    Script* prev = m_current;
    if (s) m_current = s;
    Value r = fn(*this, *self, args, nargs);
    m_current = prev;
    if (r.type == VType::Object && !r.obj()) {
        // a no-op's made-up null, or a lookup of an object of the skin's we didn't make: ours
        if (method_noop(self->class_id(), lname)) r.null_ours = true;
        else if ((lname == "findobject" || lname == "getobject") && nargs > 0 && args[0].type == VType::String)
            r.null_ours = m_skipped_ids.count(to_lower(narrow(args[0].s))) != 0;
    }
    return r;
}

ScriptObject* Engine::instantiate(ClassId c, Script*) {
    if (c < 0 || c == cls::Container) return nullptr;
    if (class_derives(c, cls::GuiObject)) {
        // NEW of a GUI class (GuiObject_ScriptMethods::init): a detached object, which the script sets up with
        // setXmlParam and attaches with init(group), e.g. Nitrous_Audio_CTI's "DEMO VERSION" text.
        Ref<GuiObject> g;
        switch (c) {
        case cls::Text: g = new Text(this, c, nullptr); g->tag = "text"; break;
        case cls::Layer: g = new Layer(this, c, nullptr); g->tag = "layer"; break;
        case cls::AnimatedLayer: g = new AnimatedLayer(this, c, nullptr); g->tag = "animatedlayer"; break;
        case cls::Button: g = new Button(this, c, nullptr); g->tag = "button"; break;
        case cls::ToggleButton: {
            auto* b = new Button(this, c, nullptr);
            b->toggle = true;
            g = b;
            g->tag = "togglebutton";
            break;
        }
        case cls::Slider: g = new Slider(this, c, nullptr); g->tag = "slider"; break;
        // a list the script only keeps items in (Beat-Sugar's artist.m: its logos' names, looked up with findItem)
        case cls::DropDownList: g = new DropDownListObject(this, nullptr); g->tag = "wasabi:dropdownlist"; break;
        default: return nullptr;
        }
        g->on_init();
        m_instances.emplace_back(g.get());
        return g.get();
    }
    ScriptObject* o = nullptr;
    switch (c) {
    case cls::Timer: o = new Timer(this); break;
    case cls::Map: o = new MapObject(this); break;
    case cls::Region: o = new RegionObject(this); break;
    case cls::List: o = new ListObject(this); break;
    case cls::XmlDoc: o = new XmlDocObject(this); break;
    case cls::BitList: o = new BitListObject(this); break;
    case cls::PopupMenu: o = new PopupMenuObject(this); break;
    default: o = new GenericObject(this, c); break;
    }
    m_instances.emplace_back(o);
    return o;
}

void Engine::destroy_instance(ScriptObject* o) {
    if (!o) return;
    auto it = std::find_if(m_instances.begin(), m_instances.end(), [&](const Ref<ScriptObject>& r) { return r.get() == o; });
    if (it == m_instances.end()) return; // only NEW'd objects can be deleted
    Ref<ScriptObject> keep = *it;
    m_instances.erase(it);
    // a newGroupAsLayout layout: its window goes with it (its container of its own)
    if (auto* l = dynamic_cast<Layout*>(o); l && l->container && l->container->script_made && l->container->layouts.size() == 1) {
        destroy_container(l->container); // killed with it at the next tick
        return;
    }
    if (auto* g = dynamic_cast<GuiObject*>(o); g && g->parent()) {
        g->invalidate();
        auto& c = g->parent()->children;
        c.erase(std::remove_if(c.begin(), c.end(), [&](const Ref<GuiObject>& r) { return r.get() == g; }), c.end());
    }
    o->kill();
}

void Engine::register_timer(Timer* t) {
    if (std::find(m_timers.begin(), m_timers.end(), t) == m_timers.end()) m_timers.push_back(t);
}

void Engine::unregister_timer(Timer* t) { m_timers.erase(std::remove(m_timers.begin(), m_timers.end(), t), m_timers.end()); }

void Engine::invalidate_area(GuiObject* o) {
    if (!o) return;
    if (Layout* l = o->layout(); l && l->shown) m_host.invalidate_area(l, o->rect());
}

void Engine::invalidate(GuiObject* o) {
    if (!o) return;
    if (Layout* l = o->layout(); l && l->shown) m_host.invalidate(l);
}

static std::wstring scale_key(const SkinData& skin, const std::string& id) { return L"scale:" + skin.file_name() + L":" + widen(id); }

double Engine::scale(const Layout* l) const {
    if (const Layout* t = l ? locked_to(*l) : nullptr; t && !locked_to(*t)) return scale(t); // updateLockedLayouts: its ratio
    const double linked = std::clamp(m_host.linked_scale(), 0.1, 10.0);
    if (!l || !l->container || m_host.scale_linked()) return linked;
    const std::string id = to_lower(l->container->id);
    auto it = m_scales.find(id);
    if (it == m_scales.end()) {
        const std::wstring sc = m_host.get_private(L"foo_winamp_skins", scale_key(*m_skin, id), L"");
        it = m_scales.emplace(id, sc.empty() ? linked : std::clamp(_wtof(sc.c_str()), 0.1, 10.0)).first;
    }
    return it->second;
}

void Engine::set_scale(Layout* l, double s, bool script) {
    s = std::clamp(s, 0.1, 10.0);
    if (std::abs(s - scale(l)) < 1e-6) return;
    // Layout.setScale: BaseWnd::setRenderRatio "snaps" a ratio within 0.02 of 1.0 to 1.0, after Layout's own
    // same-ratio test and still with onScale given the value asked (Bubble_Tea_-_Updated's cup scale slider, 127 of
    // 255 * 2 = 0.996 on load: Winamp's windows stay unscaled)
    const double asked = s;
    if (script && std::abs(s - 1.0) <= 0.02) s = 1.0;
    if (std::abs(s - scale(l)) < 1e-6) {
        for (const auto& c : std::vector<Ref<Container>>(m_containers)) {
            if (l && l->container && !m_host.scale_linked() && c.get() != l->container) continue;
            for (const auto& lay : std::vector<Ref<Layout>>(c->layouts))
                if (lay->alive()) lay->fire("onscale", {Value::of_double(asked)});
        }
        return;
    }
    Container* only = nullptr;
    if (m_host.scale_linked() || !l || !l->container) {
        m_host.set_linked_scale(s);
    } else {
        only = l->container;
        const std::string id = to_lower(only->id);
        m_scales[id] = s;
        wchar_t buf[32];
        swprintf_s(buf, L"%g", s);
        m_host.set_private(L"foo_winamp_skins", scale_key(*m_skin, id), buf);
    }
    m_host.scale_changed(only);
    // Layout::setRenderRatio: each window's onScale.
    const std::vector<Ref<Container>> containers = m_containers;
    for (const auto& c : containers) {
        if (only && c.get() != only) continue;
        const std::vector<Ref<Layout>> layouts = c->layouts;
        for (const auto& lay : layouts)
            if (lay->alive()) lay->fire("onscale", {Value::of_double(asked)});
    }
}

void Engine::set_every_scale(double s) {
    for (const auto& c : std::vector<Ref<Container>>(m_containers))
        for (const auto& l : std::vector<Ref<Layout>>(c->layouts))
            if (l->alive()) set_scale(l.get(), s, true);
}

static std::string opacity_id(const Layout& l) { return to_lower(l.container->id) + "/" + to_lower(l.id); }
static std::wstring opacity_key(const SkinData& skin, const std::string& id) { return L"opacity:" + skin.file_name() + L":" + widen(id); }

int Engine::opacity_pct(const Layout* l) const {
    const int linked = std::clamp(m_host.linked_opacity(), 10, 100);
    if (!l || !l->container || m_host.opacity_linked()) return linked;
    const std::string id = opacity_id(*l);
    auto it = m_opacities.find(id);
    if (it == m_opacities.end()) {
        const std::wstring v = m_host.get_private(L"foo_winamp_skins", opacity_key(*m_skin, id), L"");
        it = m_opacities.emplace(id, v.empty() ? linked : std::clamp(_wtoi(v.c_str()), 10, 100)).first;
    }
    return it->second;
}

int Engine::opacity(const Layout* l) const {
    if (l && l->no_parent) return std::clamp(l->alpha, 0, 255);
    return (opacity_pct(l) * 255 + 50) / 100; // gen_ff's controlOpacity: v / 100 * 255 + 0.5
}

void Engine::set_opacity(Layout* l, int pct) {
    pct = std::clamp(pct, 10, 100);
    if (pct == opacity_pct(l)) return;
    if (m_host.opacity_linked() || !l || !l->container) {
        m_host.set_linked_opacity(pct);
    } else {
        const std::string id = opacity_id(*l);
        m_opacities[id] = pct;
        m_host.set_private(L"foo_winamp_skins", opacity_key(*m_skin, id), std::to_wstring(pct));
    }
    m_host.opacity_changed();
}

void Engine::opacity_link_changed() {
    if (m_host.opacity_linked()) {
        m_opacities.clear(); // read again when unlinked
    } else {
        const int linked = std::clamp(m_host.linked_opacity(), 10, 100);
        for (const auto& c : m_containers)
            for (const auto& l : c->layouts) {
                const std::string id = opacity_id(*l);
                m_opacities[id] = linked;
                m_host.set_private(L"foo_winamp_skins", opacity_key(*m_skin, id), std::to_wstring(linked));
            }
    }
    m_host.opacity_changed();
}

void Engine::fonts_changed() {
    for (const auto& c : std::vector<Ref<Container>>(m_containers))
        for (const auto& l : std::vector<Ref<Layout>>(c->layouts)) l->layout_now();
}

void Engine::scale_link_changed() {
    if (m_host.scale_linked()) {
        m_scales.clear(); // read again when unlinked
    } else {
        // every window stays as it is: at the linked scale
        const double linked = std::clamp(m_host.linked_scale(), 0.1, 10.0);
        wchar_t buf[32];
        swprintf_s(buf, L"%g", linked);
        for (const auto& c : m_containers) {
            const std::string id = to_lower(c->id);
            m_scales[id] = linked;
            m_host.set_private(L"foo_winamp_skins", scale_key(*m_skin, id), buf);
        }
    }
    m_host.scale_changed(nullptr);
}

void Engine::layout_changed(Layout* l) {
    if (l && l->shown) m_host.layout_geometry_changed(l);
}

void Engine::show(Layout* l) {
    if (!l || l->shown || (l->container && l->container->video)) return; // also a script's layout.show()
    l->shown = true;
    if (int sw = 0, sh = 0; !l->shown_once && m_host.saved_size(*l, sw, sh) && sw > 0 && sh > 0) {
        if (l->width() <= 0) l->layout_now();
        l->clamp_size(sw, sh, true);
        l->w = std::max(sw, 1);
        l->h = std::max(sh, 1);
        l->w_set = l->h_set = true;
    }
    l->layout_now();
    Ref<Layout> hold(l);
    // WindowHolderWnd::onInsert as the layout shows: the holder getting its window becomes a min/max enforcer
    // (BaseWnd::addMinMaxEnforcer), whose Group::onMinMaxEnforcerChanged resizes a layout outside its minimum/maximum
    // to its suggested size (the current one, held to them), the linked layouts following: Nebular's, D-Shock's and
    // Devay's playlist, linked to their narrower shade at load (no enforcer yet), 275 wide as Winamp shows it.
    if (l->holds_window()) {
        int nw = l->width(), nh = l->height();
        l->clamp_size(nw, nh);
        if (nw != l->width() || nh != l->height()) l->set_size(nw, nh);
    }
    // The window's first show sizes it (WM_SIZE): its scripts, loaded after it was made, get onResize
    // (and so do its groups, inner ones first: Catwoman's win.frame centres its title oval in onResize; and every
    // other object, as each of Wasabi's windows is resized: H2O_Liquid's resize.maki centres its frame's logo in a
    // layer's onResize, its group's width being 0 while the scripts load).
    if (!std::exchange(l->shown_once, true) && m_started) {
        std::function<void(Group*)> nested = [&](Group* g) {
            for (size_t i = 0; i < g->children.size(); ++i) {
                Ref<GuiObject> c = g->children[i];
                if (!c || !c->alive()) continue;
                Group* cg = dynamic_cast<Group*>(c.get());
                if (cg) nested(cg);
                if (!c->alive()) continue;
                const RECT r = c->rect(), p = g->rect();
                c->fire("onresize", {Value::of_int(r.left - p.left), Value::of_int(r.top - p.top),
                                       Value::of_int(r.right - r.left), Value::of_int(r.bottom - r.top)});
            }
        };
        nested(l);
        if (!l->alive()) return;
        l->fire("onresize", {Value::of_int(0), Value::of_int(0), Value::of_int(l->width()), Value::of_int(l->height())});
    }
    if (!l->alive()) return;
    m_host.show_layout(l);
    Value a = Value::of_object(l);
    fire_system("onshowlayout", {a});
    Ref<Layout> keep(l);
    m_showing_layout = true;
    l->notify_children_visible(true);
    m_showing_layout = false;
    if (l->alive()) l->fire("onsetvisible", {Value::of_bool(true)});
}

void Engine::hide(Layout* l) {
    if (!l || !l->shown) return;
    l->shown = false;
    m_host.hide_layout(l);
    Value a = Value::of_object(l);
    fire_system("onhidelayout", {a});
    Ref<Layout> keep(l);
    l->notify_children_visible(false);
    if (l->alive()) l->fire("onsetvisible", {Value::of_bool(false)});
}

Group* Engine::add_group(const XmlNode& def, Group& parent) {
    Ref<Group> g(new Group(this, cls::Group, &parent));
    g->groupdef_id = to_lower(def.get("id"));
    g->tag = "group";
    for (const auto& [k, v] : def.attrs)
        if (k != "id" && k != "xuitag" && k != "windowtype") g->set_param(k, v);
    fill_group(*g, def);
    g->on_init();
    if (!g->w_set) g->w = g->default_w;
    if (!g->h_set) g->h = g->default_h;
    parent.children.push_back(g);
    return g.get();
}

// An object made only as a stand-in (a Placeholder that draws and does nothing: scripts find it, its params and
// script calls go nowhere): reported once as unsupported, as a tag we don't make at all.
void Engine::warn_stub(const std::string& tag) {
    if (m_unknown_logged.insert("tag:" + tag).second) {
        if (winamp_lacks_tag(tag)) m_skin->warn_debug("unsupported object <" + tag + ">");
        else m_skin->warn("unsupported object <" + tag + ">");
    }
}

GuiObject* Engine::create_object(const XmlNode& n, Group* parent) {
    static const TagClass simple[] = {
        {"layer", cls::Layer},
        {"animatedlayer", cls::AnimatedLayer},
        {"button", cls::Button},
        {"togglebutton", cls::ToggleButton},
        {"nstatesbutton", cls::ToggleButton},
        {"slider", cls::Slider},
        {"text", cls::Text},
        {"vis", cls::Vis},
        {"status", cls::Status},
        {"grid", cls::GuiObject},
        {"progressgrid", cls::GuiObject},
    };
    const std::string& tag = n.tag;
    Ref<GuiObject> o;
    const XmlNode* content = nullptr; // children source for groups
    std::string xui_group = m_skin->xui_group(tag);
    // A static window is built as Winamp reads it (SkinParser: getXuiGroupDef at the tag): a skin's XUI tag defined
    // only further on isn't known yet (Alpine9243Ramp's frames: Winamp's own built-in one shows instead).
    if (!xui_group.empty() && m_groupdef_limit != SIZE_MAX && !m_skin->groupdef_before(xui_group, m_groupdef_limit)) xui_group.clear();
    // Wasabi:Text stays one Text (below), styled by the skin's wasabi.text.group: the dropdown list's text and the
    // checkbox's are looked up as Text objects (Classix_10k_Modern's "No Mod" vanished as a group)
    if (tag == "wasabi:text") xui_group.clear();
    // Winamp's own XML XUI objects (freeform/xml/wasabi/xml/xui) for skins without them: Wasabi:HSlider and VSlider
    // from our system skin (a notifier's Slider var = findObject: its slider.button, by embed_xui)
    if (xui_group.empty() && (tag == "wasabi:hslider" || tag == "wasabi:vslider"))
        if (const SkinData* sys = SkinData::system()) xui_group = sys->xui_group(tag);
    // Winamp's built-in standard frames: the skin provides the groups, Winamp the tag mapping.
    const char* frame_margins = nullptr;
    if (xui_group.empty() && tag.compare(0, 21, "wasabi:standardframe:") == 0) {
        static const struct {
            const char* kind;
            const char* group;
            const char* margins; // content x,y,w,h (relat 0,0,1,1)
        } frames[] = {
            {"status", "wasabi.standardframe.statusbar", "5,15,-10,-34"},
            {"nostatus", "wasabi.standardframe.nostatusbar", "5,15,-10,-20"},
            {"modal", "wasabi.standardframe.modal", "5,15,-10,-20"},
            {"static", "wasabi.standardframe.static", "5,15,-10,-20"},
        };
        for (const auto& f : frames)
            if (tag.compare(21, std::string::npos, f.kind) == 0 && groupdef(f.group)) {
                xui_group = f.group;
                frame_margins = f.margins;
            }
    }

    // A groupdef's attributes (background, sizes, ...) as SkinParser::parseGroup collects them and fillGroup
    // applies them: its ancestor (inherit_group, else the previous groupdef of its id: an earlier one in the skin,
    // else Winamp's built-in one) is parsed first when inherit_params (default 1) or inherit_content asks for
    // it, and the collected params are then set from the groupdef's own to the farthest ancestor's: an
    // ancestor's value wins. So a skin's standard frame takes Winamp's background="wasabi.frame.basetexture"
    // over its own (Turner_Classic_Movies' frame.middle, whose transparent holes don't cut Winamp's window).
    auto groupdef_attrs = [this](Group& g, const XmlNode& def) {
        // A step: a groupdef's params, or (builtin) those of Winamp's own standard frame groupdef of that id.
        struct Step {
            const XmlNode* node = nullptr;
            bool builtin_background = false;
        };
        std::vector<Step> steps; // farthest ancestor first, own last
        std::vector<const XmlNode*> seen;
        auto is_frame = [](const std::string& id) {
            return id == "wasabi.standardframe.statusbar" || id == "wasabi.standardframe.nostatusbar" || id == "wasabi.standardframe.modal" ||
                   id == "wasabi.standardframe.static";
        };
        // Winamp's built-in standard frames (freeform/xml/wasabi/xml/xui/standardframe/standardframe.xml):
        // statusbar and nostatusbar with background="wasabi.frame.basetexture" sysregion="1"; modal and static
        // with sysregion="1", inheriting nostatusbar.
        std::function<void(const std::string&, bool, int)> builtin;
        std::function<void(const XmlNode&, bool, int)> collect = [&](const XmlNode& d, bool take_params, int depth) {
            if (depth > 16 || std::find(seen.begin(), seen.end(), &d) != seen.end()) return;
            seen.push_back(&d);
            const std::string id = to_lower(d.get("id"));
            int flags = 0;
            bool by_group = false;
            const XmlNode* prior = groupdef_prior(d, flags, &by_group);
            // Winamp's own frames and title bar as the previous definition of their id: their params as Winamp has
            // them (builtin), not our system skin's stand-ins
            const SkinData* sys = SkinData::system();
            const bool own_frame = !by_group && (is_frame(id) || id == "wasabi.titlebar") && (!prior || (sys && !m_skin->owns_groupdef(*prior)));
            if (flags) {
                if (own_frame) builtin(id, (flags & 4) != 0, depth + 1);
                else if (prior) collect(*prior, (flags & 4) != 0, depth + 1);
                else if (const std::string og = to_lower(d.get("inherit_group")); is_frame(og) || og == "wasabi.titlebar") builtin(og, (flags & 4) != 0, depth + 1);
            }
            if (take_params) steps.push_back({&d, false});
        };
        builtin = [&](const std::string& id, bool take_params, int depth) {
            if (id == "wasabi.titlebar") {
                // Winamp's TitleBar (freeform/xml/wasabi/xml/xui/titlebar/titlebar.xml): xuitag="Wasabi:TitleBar"
                // embed_xui="window.titlebar.title", so a skin's own wasabi.titlebar passes the frame's params on to its
                // title (WoopieAMP3's fontsize="12")
                static const XmlNode titlebar = [] {
                    XmlNode n;
                    n.tag = "groupdef";
                    n.attrs.emplace_back("embed_xui", "window.titlebar.title");
                    return n;
                }();
                if (take_params) steps.push_back({&titlebar, false});
                return;
            }
            if (id == "wasabi.standardframe.modal" || id == "wasabi.standardframe.static") {
                // inherit_group="wasabi.standardframe.nostatusbar": the skin's latest one, else the built-in
                if (const XmlNode* n = groupdef("wasabi.standardframe.nostatusbar")) collect(*n, take_params, depth + 1);
                else builtin("wasabi.standardframe.nostatusbar", take_params, depth + 1);
                if (take_params) steps.push_back({nullptr, false});
            } else if (take_params) {
                steps.push_back({nullptr, true});
            }
        };
        collect(def, true, 0);
        for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
            if (it->node) {
                for (const auto& [k, v] : it->node->attrs)
                    if (k != "id" && k != "xuitag" && k != "inherit_group") g.set_param(k, v);
                continue;
            }
            g.set_param("sysregion", "1");
            if (!it->builtin_background) continue;
            // background="wasabi.frame.basetexture": the skin's own (component.basetexture is stored as it), else
            // Winamp's system skin art, ours instead
            if (m_skin->defines_bitmap("wasabi.frame.basetexture")) {
                g.set_param("background", "wasabi.frame.basetexture");
            } else if (BitmapRef own = m_skin->bitmap("wasabi.frame.basetexture")) { // the system skin's
                g.background_bmp = own;
                g.draw_background = true;
            }
        }
    };
    // Winamp's own TitleBar group (wasabi.titlebar, Wasabi:TitleBar) when the skin has none: the system skin's
    // (parts/skin.xml), laid out as Winamp's script does (TitleBar). Its streaks are the skin's wasabi.titlebar.*
    // bitmaps, else ours: then marked a stand-in (masked in comparisons with Winamp). Without our parts: an empty
    // group with the full-size "mousetrap" layer, which frame scripts look up (e.g. for shade="...") and which drags
    // the window.
    auto own_titlebar = [this, parent, &groupdef_attrs](const XmlNode*& def) -> Ref<Group> {
        const SkinData* sys = SkinData::system();
        def = sys ? sys->groupdef("wasabi.titlebar") : nullptr;
        Ref<Group> g(new TitleBar(this, cls::Group, parent));
        if (def) {
            g->groupdef_id = "wasabi.titlebar";
            groupdef_attrs(*g, *def);
            g->winamp_art_standin = !m_skin->defines_bitmap("wasabi.titlebar.center.active");
            return g;
        }
        g->winamp_art_standin = true;
        Ref<Layer> trap(new Layer(this, cls::Layer, g.get()));
        trap->tag = "layer";
        trap->id = "mousetrap";
        for (const auto& [k, v] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"x", "0"}, {"y", "0"}, {"w", "0"}, {"h", "0"}, {"relatw", "1"}, {"relath", "1"}, {"move", "1"}})
            trap->set_param(k, v);
        g->children.push_back(trap);
        return g;
    };
    if (tag == "group") {
        content = groupdef(n.get("id"));
        const SkinData* sys = SkinData::system();
        if (iequals(n.get("id"), "wasabi.titlebar") && (!content || (sys && content == sys->groupdef("wasabi.titlebar")))) {
            o = own_titlebar(content);
        } else {
            Ref<Group> g(new Group(this, cls::Group, parent));
            if (content) {
                g->groupdef_id = to_lower(n.get("id"));
                // A <group> of a static container's layout is made as Wasabi reads it (SkinParser::newDynamicGroup):
                // its attributes come from the groupdef of that id read so far, none if it comes later; the content
                // is filled at </layout> (Group::onInit, no params). Type-A's thinger.main: no background disc.
                const XmlNode* attrs = content;
                if (parent && parent == m_static_layout) {
                    const size_t at = m_skin->doc_start(n);
                    if (at != SIZE_MAX) {
                        attrs = m_skin->groupdef_before(n.get("id"), at);
                        // none of the skin's yet: Winamp's own, read before the skin (FreeAmp's manual frame)
                        if (!attrs)
                            if (const SkinData* own = SkinData::system()) attrs = own->groupdef(n.get("id"));
                    }
                }
                if (attrs) groupdef_attrs(*g, *attrs);
            }
            o = g;
        }
    } else if (!xui_group.empty()) {
        Ref<Group> g(new Group(this, cls::Group, parent));
        content = groupdef(xui_group);
        g->groupdef_id = xui_group;
        if (content) groupdef_attrs(*g, *content);
        for (const auto& [k, v] : n.attrs) g->xui_params[k] = v;
        o = g;
    } else if (tag == "wasabi:titlebar") {
        // the XUI tag makes the group wasabi.titlebar (Winamp's xuitag): the skin's own groupdef of that id when it has
        // one (Echo's: a left-aligned title in its ticker.font), else Winamp's (ours)
        const XmlNode* own = groupdef("wasabi.titlebar");
        const SkinData* sys = SkinData::system();
        if (own && !(sys && own == sys->groupdef("wasabi.titlebar"))) {
            content = own;
            Ref<Group> g(new Group(this, cls::Group, parent));
            g->groupdef_id = "wasabi.titlebar";
            groupdef_attrs(*g, *content);
            o = g;
        } else {
            o = own_titlebar(content);
        }
    } else if (tag == "layer") {
        o = new Layer(this, cls::Layer, parent);
    } else if (tag == "animatedlayer") {
        o = new AnimatedLayer(this, cls::AnimatedLayer, parent);
    } else if (tag == "albumart") {
        o = new Layer(this, cls::AlbumArtLayer, parent);
    } else if (tag == "button") {
        o = new Button(this, cls::Button, parent);
    } else if (tag == "togglebutton" || tag == "nstatesbutton") {
        auto* b = new Button(this, cls::ToggleButton, parent);
        b->toggle = true;
        b->nstates_tag = tag == "nstatesbutton";
        o = b;
    } else if (tag == "slider") {
        o = new Slider(this, cls::Slider, parent);
    } else if (tag == "text") {
        o = new Text(this, cls::Text, parent);
    } else if (tag == "songticker") {
        o = new SongTicker(this, parent);
    } else if (tag == "vis") {
        o = new Vis(this, cls::Vis, parent);
    } else if (tag == "status") {
        o = new Status(this, cls::Status, parent);
    } else if (tag == "grid" || tag == "progressgrid") {
        auto* g = new Grid(this, cls::GuiObject, parent);
        g->progress = tag == "progressgrid";
        o = g;
    } else if (tag == "titlebar") {
        o = new OldTitleBar(this, cls::GuiObject, parent);
    } else if (tag == "layoutstatus") {
        // the skin's own wasabi.statusbar group (Framy's statusbar.xml: its studio.statusbar.* bar) as the content,
        // as Wasabi's StatusBar has it; else Winamp's own, painted by the Placeholder
        const XmlNode* own = groupdef("wasabi.statusbar");
        const SkinData* sys = SkinData::system();
        if (own && !(sys && own == sys->groupdef("wasabi.statusbar"))) {
            Ref<Group> sb(new StatusBarGroup(this, cls::LayoutStatus, parent));
            Ref<Group> g(new Group(this, cls::Group, sb.get()));
            g->groupdef_id = "wasabi.statusbar";
            g->tag = "group";
            g->id = "wasabi.statusbar";
            for (const auto& [k, v] : own->attrs)
                if (k != "id" && k != "xuitag") g->set_param(k, v);
            fill_group(*g, *own);
            for (const char* k : {"x", "y", "w", "h"}) g->set_param(k, "0");
            g->set_param("relatw", "1");
            g->set_param("relath", "1");
            g->on_init();
            sb->children.push_back(g);
            o = sb;
        } else {
            o = new Placeholder(this, cls::LayoutStatus, parent);
        }
    } else if (tag == "eqvis") {
        o = new EqVis(this, cls::EqVis, parent);
    } else if (tag == "images") {
        o = new ImagesSlider(this, cls::GuiObject, parent);
    } else if (tag == "browser") {
        o = new Placeholder(this, cls::Browser, parent);
    } else if (tag == "edit" || tag == "wasabi:edit" || tag == "wasabi:editbox") {
        auto* eb = new EditBox(this, cls::Edit, parent);
        eb->framed = tag == "wasabi:editbox";
        o = eb;
    } else if (tag == "windowholder" || tag == "component") {
        o = new Placeholder(this, cls::WindowHolder, parent);
    } else if (tag == "playlisteditor") {
        // gen_ff's PlaylistEditor (wa2pledit.cpp): a list of the playlist (number, title, length, no headers) and
        // nothing else: hosted like the playlist component, without its command bar
        o = new Placeholder(this, cls::WindowHolder, parent);
        o->set_param("param", "guid:pl");
    } else if (tag == "componentbucket") {
        o = new ComponentBucket(this, parent);
    } else if (tag == "menu") {
        o = new Menu(this, parent);
    } else if (tag == "guiobject") {
        // Wasabi's plain GuiObject (guiobj.cpp's xml tag): nothing drawn, but clicks (move=, a script's events) and a
        // place scripts find (Ebonite's standardframe mousetrap, tabsheet content)
        o = new GuiObject(this, cls::GuiObject, parent);
    } else if (tag == "rect") {
        o = new RectObject(this, cls::GuiObject, parent);
    } else if (tag == "gradient") {
        o = new GradientObject(this, cls::GuiObject, parent);
    } else if (tag == "groupxfade") {
        o = new GroupXFade(this, parent);
    } else if (tag == "wasabi:frame") {
        o = new Frame(this, parent);
    } else if (tag == "frame") {
        o = new Placeholder(this, cls::GuiObject, parent);
        warn_stub(tag);
    } else if (tag == "playlistdirectory") {
        o = new PlaylistDirectory(this, parent); // gen_ff's PlDir: an element of foobar2000's shows the playlists
    } else if (tag == "colorthemes:list") {
        o = new ThemesList(this, parent);
    } else if (tag == "colorthemes:mgr") {
        o = new ColorThemesMgr(this, parent);
    } else if (tag == "list" || tag == "wasabi:list" || tag == "guilist") {
        o = new GuiList(this, parent);
    } else if (tag == "tree") {
        o = new Placeholder(this, cls::GuiTree, parent);
        warn_stub(tag);
    } else if (tag == "mouseredir") {
        o = new Placeholder(this, cls::MouseRedir, parent);
        warn_stub(tag);
    } else if (tag == "wasabi:text") {
        auto* t = new Text(this, cls::Text, parent);
        // Winamp's Wasabi:Text: Tahoma 14, white, wrapped, top-aligned.
        t->font = "Tahoma";
        t->font_size = 14;
        t->set_param("color", "white"); // the color id: a skin may redefine it (XForces: black)
        t->wrap = true;
        t->valign = "top";
        t->xui_group_size = true;
        // wasabi.text.group's h="12" is the instance's h, the tag's own params added to it: a tag with relath="1"
        // and no h is its parent's height + 12, not one line (Braun_CC_50's Info text, its 13 lines)
        t->h = 12;
        t->h_set = true;
        // what the group Winamp makes for the tag gives its text (wasabi.text.group's wasabi.text: the skin's own
        // definition, or its inherit_content="1" one's sendparams), before the tag's own params (embedded XUI)
        for (const auto& [k, v] : groupdef_object_params("wasabi.text.group", "wasabi.text"))
            if (k != "x" && k != "y" && k != "w" && k != "h" && k != "relatx" && k != "relaty" && k != "relatw" && k != "relath")
                t->set_param(k, v);
        o = t;
    } else if (tag == "wasabi:titlebox" || tag == "wasabi:tabsheet") {
        o = new WasabiContainer(this, tag == "wasabi:tabsheet" ? cls::TabSheet : cls::GuiObject, parent, tag.substr(7));
    } else if (tag == "customobject") {
        o = new CustomObject(this, parent);
    } else if (tag == "wasabi:dropdownlist") {
        o = new DropDownListObject(this, parent);
    } else if (tag == "wasabi:button" || tag == "wasabi:togglebutton") {
        auto* b = new WasabiButton(this, tag == "wasabi:button" ? cls::Button : cls::ToggleButton, parent);
        b->toggle = tag == "wasabi:togglebutton";
        o = b;
    } else if (tag.compare(0, 7, "wasabi:") == 0) {
        std::string kind = tag.substr(7);
        ClassId c = cls::GuiObject;
        if (kind == "checkbox") c = cls::CheckBox;
        else if (kind == "tabsheet") c = cls::TabSheet;
        else if (kind == "customdropdownlist") c = cls::DropDownList;
        o = new WasabiObject(this, c, parent, kind);
    } else {
        return nullptr;
    }
    (void)simple;
    o->tag = tag;
    if (auto* g = dynamic_cast<Group*>(o.get())) g->raw_param_names = n.raw_names;
    for (const auto& [k, v] : n.attrs) o->set_param(k, v);
    if (auto* g = dynamic_cast<Group*>(o.get())) {
        if (content) fill_group(*g, *content);
        // embed_xui="<id>": the object's other parameters go to that inner object, as in Winamp (also for a <group>
        // instance: Simplistic_Vision_2's wasabi.titlebar font= and color=).
        if (const std::string embed = !g->embed_xui.empty() ? g->embed_xui : content ? content->get("embed_xui") : std::string(); !embed.empty())
            if (g->embed_xui = embed; GuiObject* inner = g->find_object(embed)) {
                // (EmbeddedXuiObject::onUnknownXuiParam: only what the group itself doesn't know, GuiObjectWnd's
                // own staying on it: Ebonite's SC:WindowModeButton keeps its inner button's tooltip)
                static const char* const own[] = {"id", "x", "y", "w", "h", "relatx", "relaty", "relatw", "relath",
                                                  "visible", "alpha", "activealpha", "inactivealpha", "ghost", "move",
                                                  "sysregion", "xuitag", "tooltip", "cursor", "droptarget", "enabled",
                                                  "fitparent", "focusonclick", "nocontextmenu", "nodblclick",
                                                  "noleftclick", "nomousemove", "norightclick", "notify", "notify0",
                                                  "notify1", "notify2", "notify3", "notify4", "notify5", "notify6",
                                                  "notify7", "notify8", "notify9", "rectrgn", "regionop",
                                                  "renderbasetexture", "sysmetricsx", "sysmetricsy", "sysmetricsw",
                                                  "sysmetricsh", "taborder", "translate", "userdata", "wantfocus",
                                                  "x1", "x2", "y1", "y2"};
                for (const auto& [k, v] : n.attrs)
                    if (std::none_of(std::begin(own), std::end(own), [&](const char* n) { return iequals(k, n); }))
                        inner->set_param(k, v);
            }
        // Inline children of <group> / layouts.
        if (!n.children.empty()) fill_group(*g, n);
        if (!g->w_set) g->w = g->default_w;
        if (!g->h_set) g->h = g->default_h;
    }
    if (auto* wc = dynamic_cast<WasabiContainer*>(o.get())) wc->build();
    if (auto* fr = dynamic_cast<Frame*>(o.get())) fr->build();
    if (auto* dl = dynamic_cast<DropDownListObject*>(o.get())) dl->build();
    o->on_init();
    if (parent) parent->children.push_back(o);
    if (frame_margins) {
        if (auto* g = dynamic_cast<Group*>(o.get())) setup_standard_frame(*g, frame_margins);
    } else if (auto* g = dynamic_cast<Group*>(o.get())) {
        // Winamp3-style frames: <group id="wasabi.standardframe.*" notify="content,<groupdef>"/>. Winamp's frame
        // script handled that notify like the content XUI parameter, with the same client-area margins. A skin's
        // own frame script that handles onNotify places it itself (Engine::send_notifies).
        const std::string nt = n.get("notify");
        const bool script_places = std::any_of(g->scripts.begin(), g->scripts.end(),
                                               [](const auto& s) { return s->listens("onnotify"); });
        if (to_lower(nt).rfind("content,", 0) == 0 && !script_places) {
            const std::string gid = to_lower(n.get("id"));
            const char* margins = gid == "wasabi.standardframe.statusbar" ? "5,15,-10,-34"
                                  : gid.rfind("wasabi.standardframe.", 0) == 0 ? "5,15,-10,-20"
                                                                            : "0,0,0,0";
            // not as a XUI parameter: the skin's frame script would also try to add it
            setup_standard_frame(*g, margins, trim(nt.substr(8, nt.find(';') == std::string::npos ? std::string::npos : nt.find(';') - 8)));
        } else if (const std::string gid = to_lower(n.get("id")); gid.rfind("wasabi.standardframe.", 0) == 0 && n.has("content")) {
            // <group id="wasabi.standardframe.*" content="..."/>: the group's unknown content= goes to its scripts as
            // onSetXuiParam (Group::onUnknownXuiParam), and Winamp's frame script places it as for the frame tags
            // (Official_FreeAmp_Skin's manual). A skin's own frame script that handles it places it itself.
            const bool script_places = std::any_of(g->scripts.begin(), g->scripts.end(),
                                                   [](const auto& s) { return s->listens("onsetxuiparam"); });
            if (!script_places)
                setup_standard_frame(*g, gid == "wasabi.standardframe.statusbar" ? "5,15,-10,-34" : "5,15,-10,-20", trim(n.get("content")));
        }
    }
    return o.get();
}

void Engine::setup_standard_frame(Group& frame, const char* margins, const std::string& content_id) {
    auto param = [&](const char* k) {
        auto it = frame.xui_params.find(k);
        return it == frame.xui_params.end() ? std::string() : it->second;
    };
    // Winamp's frames place the content (and set up shade) from their script's onSetXuiParam, with the
    // client margins in the script's param: a skin's own frame script does it (start_script passes the XUI
    // params), so ours would be a second, wrongly placed copy. The margins here are Winamp's system frame's.
    if (content_id.empty())
        for (const auto& s : frame.scripts)
            if (s->listens("onsetxuiparam")) return;
    const std::string content = content_id.empty() ? param("content") : content_id;
    if (!content.empty()) {
        if (const XmlNode* def = groupdef(content)) {
            Ref<Group> g(new Group(this, cls::Group, &frame));
            g->groupdef_id = to_lower(content);
            g->tag = "group";
            g->id = content; // scripts find it by its groupdef id
            for (const auto& [k, v] : def->attrs)
                if (k != "id" && k != "xuitag") g->set_param(k, v);
            fill_group(*g, *def);
            const auto m = split(margins, ',');
            g->set_param("x", m[0]);
            g->set_param("y", m[1]);
            g->set_param("w", m[2]);
            g->set_param("h", m[3]);
            g->set_param("relatw", "1");
            g->set_param("relath", "1");
            g->on_init();
            frame.children.push_back(g);
        } else {
            m_skin->warn("standard frame content group not found: " + content);
        }
    }
    const std::string shade = param("shade");
    if (!shade.empty()) {
        if (GuiObject* trap = frame.find_object("mousetrap")) trap->set_param("dblclickaction", "switch;" + shade);
    }
}

const XmlNode* Engine::groupdef_prior(const XmlNode& def, int& flags, bool* by_inherit_group) const {
    flags = 0;
    if (by_inherit_group) *by_inherit_group = false;
    if (def.tag != "groupdef") return nullptr; // a layout's or an inline group's content: its own only
    const std::string id = to_lower(def.get("id"));
    std::string og = to_lower(def.get("inherit_group"));
    const std::string ic = to_lower(trim(def.get("inherit_content"))), ip = def.get("inherit_params");
    // parseGroupInheritance
    if (ic == "1") flags = 7;
    else if (ic != "0")
        for (const auto& t : split(ic, ';')) {
            const std::string s = trim(t);
            if (s == "xui") flags |= 1;
            if (s == "scripts") flags |= 2;
            if (s == "params") flags |= 4;
        }
    if (!og.empty() && ic.empty()) flags = 3;
    if (ip.empty() || parse_int(ip) != 0) flags |= 4;
    if (og == id) og.clear();
    if (!flags) return nullptr;
    const XmlNode* prior = nullptr;
    if (!og.empty()) {
        prior = groupdef(og);
        if (by_inherit_group) *by_inherit_group = true;
    } else if (m_skin->owns_groupdef(def)) {
        prior = m_skin->groupdef_ancestor(def);
        if (!prior)
            if (const SkinData* sys = SkinData::system()) prior = sys->groupdef(id); // Winamp's own, read before the skin
    } else if (const SkinData* sys = SkinData::system()) {
        prior = sys->groupdef_ancestor(def);
    }
    return prior == &def ? nullptr : prior;
}

void Engine::groupdef_content(const XmlNode& def, std::vector<const XmlNode*>& out, int flags, int depth) const {
    if (depth > 16) return;
    int inherit = 0;
    if (const XmlNode* prior = groupdef_prior(def, inherit)) groupdef_content(*prior, out, inherit, depth + 1);
    for (const auto& cp : def.children) {
        // <scripts> (no such tag: SkinParser skips it as unknown, its children made where it stands; WooHoo-FER's
        // anim.maki in its layout, plresize.maki in its frame)
        if (cp->tag == "scripts") {
            for (const auto& sc : cp->children)
                if (flags & (sc->tag == "script" ? 2 : 1)) out.push_back(sc.get());
            continue;
        }
        if (flags & (cp->tag == "script" ? 2 : 1)) out.push_back(cp.get());
    }
}

std::vector<std::pair<std::string, std::string>> Engine::groupdef_object_params(const std::string& group_id, const std::string& object_id) const {
    std::vector<std::pair<std::string, std::string>> out;
    const XmlNode* def = groupdef(group_id);
    if (!def) return out;
    std::vector<const XmlNode*> items;
    groupdef_content(*def, items);
    bool made = false; // sendparams reach objects made before them
    for (const XmlNode* c : items) {
        if (c->tag == "script") continue;
        if (c->tag == "sendparams") {
            if (!made) continue;
            for (const auto& t : split(c->get("target"), ';'))
                if (iequals(trim(t), object_id)) {
                    for (const auto& [k, v] : c->attrs)
                        if (k != "target") out.emplace_back(k, v);
                    break;
                }
        } else if (!made && iequals(c->get("id"), object_id)) {
            made = true;
            for (const auto& [k, v] : c->attrs)
                if (k != "id") out.emplace_back(k, v);
        }
    }
    return out;
}

std::string Engine::groupdef_param(const XmlNode& def, const std::string& key, const std::string& dflt) const {
    std::string v = dflt;
    bool found = false;
    std::function<void(const XmlNode&, bool, int)> walk = [&](const XmlNode& d, bool take, int depth) {
        if (depth > 16) return;
        int flags = 0;
        if (const XmlNode* p = groupdef_prior(d, flags)) walk(*p, (flags & 4) != 0, depth + 1);
        if (take && !found && d.has(key)) {
            v = d.get(key);
            found = true;
        }
    };
    walk(def, true, 0);
    return v;
}

bool Engine::apply_actuator(Group& g, const XmlNode& c, bool last_try) {
    // <sendparams target="a;b" param="value"/>: forward params to objects by id. HideObject's own attribute is hide=
    // (its parent ObjectActuator's target= too: the later one wins; azombiblood's static frames hide their Resizer
    // with hide=)
    std::string ids = c.get("target");
    if (c.tag == "hideobject")
        for (const auto& [k, v] : c.attrs)
            if (k == "hide" || k == "target") ids = v;
    bool all = true;
    Group* in = actuator_group(g, c);
    if (!in) return false;
    // <addparams> appends: done once, when all its targets are there or at its last try
    if (c.tag == "addparams" && !last_try)
        for (const auto& t : split(ids, ';'))
            if (!in->find_object_chain(trim(t))) return false;
    for (const auto& t : split(ids, ';')) {
        // ObjectActuator::performActions: found as findWindow does, beyond the group too (a frame's content group
        // moving the frame's button: Official_Skinit-net_Winamp_3_Skin's playlist minimize, x=-34)
        GuiObject* o = in->find_object_chain(trim(t));
        if (!o) {
            all = false;
            continue;
        }
        perform_actuator(*o, c);
    }
    return all;
}

Group* Engine::actuator_group(Group& g, const XmlNode& c) {
    // ObjectActuator::performActions: group= names the group its targets are looked for in (found from the
    // actuator's group: Winamp_Modern's titlebar sizes each of its two streak instances' pieces), else its own
    if (!c.has("group")) return &g;
    GuiObject* o = g.find_object_chain(trim(c.get("group")));
    if (!o) return &g; // not found: its own group (performActions keeps getParent())
    return dynamic_cast<Group*>(o);
}

void Engine::perform_actuator(GuiObject& o, const XmlNode& c) {
    if (c.tag == "hideobject") {
        o.set_visible(false);
        return;
    }
    // <addparams>: each value appended to the target's own (AddParams::actuator_onPerform: getXmlParamValue + value;
    // Compact's and JRS's status bars, exclude=";Add;Del;Playlist" after the frame's {system})
    if (c.tag == "addparams") {
        for (const auto& [k, v] : c.attrs)
            if (k != "target" && k != "group") o.set_param(k, o.get_param(k) + v);
        return;
    }
    for (const auto& [k, v] : c.attrs)
        if (k != "target" && k != "group") o.set_param(k, v); // the actuator's own attributes
}

void Engine::run_actuators(Group& g) {
    for (const XmlNode* c : std::exchange(g.pending_actuators, {})) apply_actuator(g, *c);
    for (const auto& ch : g.children)
        if (auto* sg = dynamic_cast<Group*>(ch.get())) run_actuators(*sg);
}

void Engine::fill_group(Group& g, const XmlNode& def, int depth) {
    // the content Winamp's parseGroup gives it: inherited objects and scripts first (inherit_group, inherit_content)
    (void)depth;
    std::vector<const XmlNode*> content;
    groupdef_content(def, content);
    // A <layout> inside a layout or group (Kyoko_Fukada's player-normal.xml, included into its layout) makes
    // nothing in Wasabi's skin parser, but its children are made in the enclosing one. In a layout its
    // </layout> closes the enclosing layout: later objects aren't made.
    std::vector<const XmlNode*> items;
    bool closed = false;
    std::function<void(const std::vector<const XmlNode*>&, int)> flatten = [&](const std::vector<const XmlNode*>& in, int d) {
        for (const XmlNode* cp : in) {
            if (cp->tag == "layout" && d < 16) {
                if (closed) continue;
                std::vector<const XmlNode*> sub;
                for (const auto& k : cp->children) sub.push_back(k.get());
                flatten(sub, d + 1);
                if (g.tag == "layout") closed = true;
            } else if (!closed || cp->tag == "script")
                items.push_back(cp);
        }
    };
    flatten(content, 0);
    for (const XmlNode* cp : items) {
        const XmlNode& c = *cp;
        if (c.tag == "script") {
            if (auto s = load_script(c, &g)) g.scripts.push_back(std::move(s));
        } else if (c.tag == "sendparams" || c.tag == "hideobject" || c.tag == "addparams") {
            // a group a script's newGroup makes has no parent yet: what it can't reach now waits for init()
            const Group* root = nullptr;
            for (const Group* p = &g; p && !root; p = p->parent())
                if (p->class_id() == cls::Layout) root = p;
            if (root && !root->scripts_started) {
                // the layout being built: it acts when start_group_scripts reaches it, after the scripts of the
                // groups before it (The_Control_Panel's titlebar script uppercases the title, then the layout's
                // sendparams default="Equalizer" sets it back without onTextChanged: equal ignoring case)
                Group::DeferredActuator d{g.children.size(), &c, {}};
                std::string ids = c.get("target");
                if (c.tag == "hideobject")
                    for (const auto& [k, v] : c.attrs)
                        if (k == "hide" || k == "target") ids = v;
                if (Group* in = actuator_group(g, c))
                    for (const auto& t : split(ids, ';'))
                        if (GuiObject* o = in->find_object_chain(trim(t))) d.targets.emplace_back(o);
                g.deferred_actuators.push_back(std::move(d));
            } else if (!apply_actuator(g, c, root != nullptr) && !root) g.pending_actuators.push_back(&c);
        } else if (c.tag == "snappoint") {
            // Wasabi's SnapPoint belongs to the layout being built (relatx/relaty aren't initialised
            // there; in practice non-zero: from the top-left)
            if (Layout* lay = g.layout()) {
                Layout::SnapPoint sp;
                sp.id = to_lower(trim(c.get("id")));
                sp.x = c.get_int("x");
                sp.y = c.get_int("y");
                if (c.has("relatx")) sp.from_left = c.get_int("relatx") != 0;
                if (c.has("relaty")) sp.from_top = c.get_int("relaty") != 0;
                for (const auto& [k, v] : c.attrs)
                    if (k != "id" && k != "x" && k != "y" && k != "relatx" && k != "relaty")
                        note_param_gap("unknown", *lay, "snappoint." + k);
                if (!sp.id.empty()) lay->snap_points.push_back(std::move(sp));
            }
        } else if (c.tag == "accelerators") {
            // the skin's keyboard shortcuts: not applied
            if (m_unknown_logged.insert("tag:" + c.tag).second) m_skin->warn("unsupported object <" + c.tag + ">");
        } else if (c.tag == "elements" || c.tag == "groupdef" || c.tag == "accelerator" || c.tag == "cursor" ||
                   c.tag == "layout" || c.tag == "syscmds" || c.tag == "bitmap" || c.tag == "truetypefont" ||
                   c.tag == "bitmapfont") {
            // definitions, not objects (SysCmds: an id-only Winamp 3 leftover, ignored by Winamp 5 too).
            // A <bitmap> or font in a layout or group (Barman_y_Ron, Moonkore; Nokia_7210_Amp's and Snow_AMp's
            // <truetypefont>) is neither: Wasabi's elements reader only takes them under <elements>, and the skin
            // parser has no object of that name, so nothing is made.
        } else if (c.tag == "menu" && !menu_supported(to_lower(trim(c.get("menu"))))) {
            // Wasabi's Menu object (xuimenu.cpp): a menubar entry opening one of gen_ff's menus; those we have no
            // equivalent of (the playlist's and the library's) aren't made
            const std::string m = to_lower(c.get("menu"));
            if (!c.get("id").empty()) m_skipped_ids.insert(to_lower(c.get("id")));
            if (m_unknown_logged.insert("tag:menu:" + m).second) m_skin->warn("unsupported object <menu menu=\"" + m + "\">");
        } else {
            if (!create_object(c, &g)) {
                if (!c.get("id").empty()) m_skipped_ids.insert(to_lower(c.get("id")));
                if (m_unknown_logged.insert("tag:" + c.tag).second) {
                    if (winamp_lacks_tag(c.tag)) m_skin->warn_debug("unsupported object <" + c.tag + ">");
                    else m_skin->warn("unsupported object <" + c.tag + ">");
                }
            }
        }
    }
}

void Engine::tick_hidden_animations(Group& g, double t) {
    std::vector<Ref<GuiObject>> kids = g.children;
    for (const auto& k : kids) {
        if (!k->alive()) continue;
        if (auto* a = dynamic_cast<AnimatedLayer*>(k.get())) a->tick(t);
        else if (auto* sg = dynamic_cast<Group*>(k.get())) tick_hidden_animations(*sg, t);
    }
}

// GuiObjectI::onTargetTimer runs on the multiplexer: onTargetReached in that tick (a timer its handler sets runs in it
// too: first_run_tick, AnimatedLayer::restart_timer, goto_target). Its timers run in the order they were set, so the
// moves step in their gotoTarget's order, not the skin's: two reaching their targets in one tick report it in that
// order (Celica_Amp's playop.maki on pause: playopbk's handler hides the options, playopframe's would show them). A
// move restarted by an earlier handler waits for its next tick (goto_target took this one's run). The timer runs
// whatever the visibility (Eeyore-toy1's shade blink, its anishade.maki's cycle from the skin's load).
bool Engine::step_targets(double t) {
    std::vector<std::pair<long long, Ref<GuiObject>>> moving;
    std::function<void(GuiObject&)> walk = [&](GuiObject& o) {
        if (!o.alive()) return;
        if (o.target.active) moving.emplace_back(o.target.seq, Ref<GuiObject>(&o));
        if (auto* g = dynamic_cast<Group*>(&o))
            for (const auto& k : g->children) walk(*k);
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
    if (Ref<Layout> about = m_about) walk(*about);
    std::stable_sort(moving.begin(), moving.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const long long tick = timer_tick_at(t);
    bool stepped = false;
    for (const auto& [seq, o] : moving) {
        if (!o->alive() || !o->target.active || o->target.seq != seq) continue;
        if (o->target.next_tick > tick) continue; // its timer doesn't run in this tick
        stepped = true;
        DispatchTick in_tick(*this, tick);
        const bool more = o->step_target(t);
        invalidate(o.get());
        if (!more) {
            o->fire("ontargetreached");
            if (o->alive() && o->class_id() == cls::Layout) m_host.redock(static_cast<Layout&>(*o), true);
        }
    }
    return stepped;
}

void Engine::tick_object(GuiObject& o, double t) {
    if (!o.alive()) return;
    // the object's type, found once (dynamic_casts on every object every 10 ms were most of a tick)
    enum { other, animated, text, vis, eqvis, slider, bucket, playlists, songticker, progressgrid, images };
    if (o.tick_kind < 0) {
        o.tick_layer = dynamic_cast<Layer*>(&o) != nullptr;
        o.tick_group = dynamic_cast<Group*>(&o) != nullptr;
        o.tick_kind = dynamic_cast<AnimatedLayer*>(&o) ? animated
                      : dynamic_cast<SongTicker*>(&o)  ? songticker
                      : dynamic_cast<Text*>(&o)        ? text
                      : dynamic_cast<Vis*>(&o)         ? vis
                      : dynamic_cast<EqVis*>(&o)       ? eqvis
                      : dynamic_cast<ImagesSlider*>(&o) ? images
                      : dynamic_cast<Slider*>(&o)      ? slider
                      : dynamic_cast<ComponentBucket*>(&o) ? bucket
                      : dynamic_cast<PlaylistsList*>(&o)   ? playlists
                      : dynamic_cast<Grid*>(&o) && static_cast<Grid*>(&o)->progress ? progressgrid
                                                           : other;
    }
    if (o.tick_layer)
        if (auto* ly = static_cast<Layer*>(&o); ly->fx_tick(t)) invalidate(ly); // fx_setRealtime's FX_TIMER
    switch (o.tick_kind) {
    case animated:
        if (auto* a = static_cast<AnimatedLayer*>(&o); a->tick(t)) invalidate_area(a); // a frame: its own rect
        break;
    case text:
        if (auto* tx = static_cast<Text*>(&o); tx->tick(t)) invalidate(tx);
        break;
    case songticker:
        if (auto* st = static_cast<SongTicker*>(&o); st->tick(t)) invalidate(st);
        break;
    case vis: // many times a second: only its own area drawn again
        if (auto* v = static_cast<Vis*>(&o); v->tick(t)) invalidate_area(v);
        break;
    case eqvis:
        if (auto* ev = static_cast<EqVis*>(&o); ev->tick()) invalidate_area(ev);
        break;
    case images:
        if (auto* im = static_cast<ImagesSlider*>(&o); im->tick()) invalidate_area(im);
        break;
    case slider:
        if (auto* s = static_cast<Slider*>(&o); !s->dragging) s->sync_from_player();
        break;
    case bucket:
        if (auto* cb = static_cast<ComponentBucket*>(&o); cb->is_visible() && cb->tick(t)) invalidate(cb);
        break;
    case playlists:
        if (auto* pl = static_cast<PlaylistsList*>(&o); pl->tick()) invalidate(pl);
        break;
    case progressgrid: // drawn from the position (Grid::paint): again when its length changes, only its own area
        if (auto* g = static_cast<Grid*>(&o); g->tick()) invalidate_area(g);
        break;
    }
    if (o.tick_group) {
        auto* g = static_cast<Group*>(&o);
        // children may change while iterating
        std::vector<Ref<GuiObject>> kids = g->children;
        for (const auto& k : kids) tick_object(*k, t);
    }
}

void Engine::tick() {
    // On exact ticks every multiplexer tick runs, objects included, at its own time, however late this call
    // comes (as gen_skintest drives the test Winamp's: its proc once per resolution of virtual time)
    if (m_exact_ticks) {
        const long long last = timer_tick_at(now());
        if (last > m_exact_done) {
            for (long long n = std::max(m_exact_done + 1, last - 100); n <= last; ++n) {
                m_exact_done = n;
                tick_at((double(n) + 0.5) * tick_ms() / 1000.0);
            }
            return;
        }
    }
    tick_at(now());
}

void Engine::tick_at(double t) {
    // destroy_container's (Ebonite's standardframe.m closes its frame each time its window hides, makes a new one
    // each time it shows)
    for (const auto& c : std::exchange(m_doomed, {})) {
        for (const auto& l : c->layouts) {
            m_host.forget_layout(l.get());
            l->kill();
        }
        c->kill();
        m_containers.erase(std::remove_if(m_containers.begin(), m_containers.end(), [&](const Ref<Container>& x) { return x.get() == c.get(); }),
                           m_containers.end());
    }
    poll_eq();
    if (m_info_pending) { // the play start's info, now known: INFOCHANGE (gen_ff's IPC_CB_MISC_INFO)
        m_info_pending = false;
        std::fill(std::begin(m_last_info), std::end(m_last_info), -1);
        on_info_changed();
        notify_texts();
    }
    // album art loads answered (refresh_album_art, on_album_art_loaded); a load still running waits for its art
    if (!m_art_due.empty() && m_host.album_art_state() >= 0) {
        const bool art = m_host.album_art_state() > 0;
        for (const Ref<Layer>& l : std::exchange(m_art_due, {})) {
            if (!l->alive()) continue;
            if (art) l->fire("onalbumartloaded", {Value::of_int(1)}); // isLoading still true there, as in gen_ff
            l->art_loading = false;
        }
    }
    // Timers, as Wasabi's multiplexer runs them (TimerMultiplexer::onServerTimer): each tick its slice's timers,
    // each rescheduled delay / resolution slices on (the next one when that is its own slice); every
    // slices / LOW_RES_DIV slices the low precision ones that are due. onTimer once per run (skips only counted).
    const long long last_tick = timer_tick_at(t);
    if (m_timer_tick < 0) m_timer_tick = last_tick - 1;
    for (long long n = std::max(m_timer_tick + 1, last_tick - 100); n <= last_tick; ++n) {
        m_timer_tick = n;
        // song_text_shown's title, on the tick it is due in (gen_skintest runs Winamp's timer 40 on the test clock)
        if (m_title_back_ms >= 0 && std::llround(double(n) * tick_ms()) >= m_title_back_ms) {
            m_title_back_ms = -1;
            if (!m_title_sent) on_title_changed(true);
        }
        // the tick's own time (onServerTimer's GetTickCount), not the time caught up to: ticks run late in a row
        // would find a low precision timer due ticks early (Nebular's 1000 ms drawer timer: at 990 ms, not 1221)
        const long long now_ms = std::min(static_cast<long long>(t * 1000.0), static_cast<long long>(std::llround(double(n) * tick_ms())));
        const bool low_res = (n % timer_slices) % (timer_slices / timer_low_res_div) == 0;
        // A move's target timer runs before the tick's script timers: a timer restarting a gotoTarget every tick
        // still lets it take one step a tick (measured on Winamp: OrbFace's eyes, a 25 ms timer's gotoTarget, creep
        // 1 px a tick towards smaller coordinates, the truncated step of one tick's ease; it would never move if
        // the restart came first). Which part of the multiplexer orders them so isn't found in its source.
        step_targets((double(n) + 0.5) * tick_ms() / 1000.0);
        std::vector<Ref<ScriptObject>> due;
        for (Timer* tm : m_timers) {
            if (!tm->running || !tm->alive()) continue;
            if (std::max(tm->delay, 0) >= timer_max_delay_ms ? low_res && tm->next_ms < now_ms : tm->next_tick <= n)
                due.emplace_back(tm);
        }
        for (const auto& r : due) {
            auto* tm = static_cast<Timer*>(r.get());
            if (!tm->running || !tm->alive()) continue;
            const int d = std::max(tm->delay, 0);
            if (d >= timer_max_delay_ms) {
                tm->lost += double((now_ms - tm->next_ms) / d);
                const int skip = int(tm->lost);
                tm->lost -= skip;
                tm->skipped = skip;
                tm->next_ms += static_cast<long long>(d) * (skip + 1);
                ++m_low_res_runs;
            } else {
                const int k = (d / timer_resolution_ms) % timer_slices;
                tm->next_tick = n + (k == 0 ? 1 : k);
                // TimerMultiplexer::runTimer: what the time since its last run is over its delay, in delays. A tick is
                // longer than the 33 ms it stands for, so a fast timer skips regularly (about.maki moves by it).
                // (delay 0: Winamp divides by it; none here)
                const long long late = tm->last_ms < 0 ? 0 : now_ms - tm->last_ms - d;
                if (late > 0 && d > 0) tm->lost += double(late) / d;
                tm->last_ms = now_ms;
                tm->skipped = int(tm->lost);
                tm->lost -= tm->skipped;
            }
            DispatchTick in_tick(*this, n, d >= timer_max_delay_ms);
            fire(tm, "ontimer", nullptr, 0);
        }
        // runCurSlice's loop: target timers the tick's callbacks set run in the same tick (GuiObject::goto_target)
        for (int pass = 0; pass < 16 && step_targets((double(n) + 0.5) * tick_ms() / 1000.0); ++pass) {}
    }
    // Objects
    step_targets(t);
    std::vector<Ref<Layout>> layouts, hidden;
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) (l->shown ? layouts : hidden).push_back(l);
    for (const auto& l : layouts) tick_object(*l, t);
    // Wasabi inits every layout as the skin loads (SkinParser), and an AnimatedLayer's timer runs from play()
    // whatever the visibility: a layout not shown yet shows the frame of the time since (Nintendo's mario-mad)
    for (const auto& l : hidden)
        if (l->alive()) tick_hidden_animations(*l, t);
    if (Ref<Layout> about = m_about; about && about->alive()) tick_object(*about, t); // open_about
}

void Engine::note_param_gap(const char* kind, const GuiObject& o, const std::string& name, const std::string& value,
                            const char* reason) {
    std::string tag = to_lower(o.tag.empty() ? std::string(o.class_name()) : o.tag);
    std::string line = std::string("param ") + kind + ": " + tag + "." + name;
    if (std::string(kind) == "value") line += "=" + value.substr(0, 60);
    if (reason) line += std::string(" (") + reason + ")";
    if (!declined_feature(to_lower(line))) m_param_gaps.insert(std::move(line));
}

std::vector<RECT> Engine::fallback_texture_area(Layout& l, const std::function<void(Surface&)>& after, bool all_parts) {
    std::vector<RECT> out;
    // ours, shared by every use: put back below
    std::vector<std::vector<uint32_t>*> imgs;
    if (const SkinData* sys = SkinData::system()) {
        if (all_parts) {
            Surface warm; // loads what the layout draws of ours
            render(l, warm);
            for (Bitmap* b : sys->loaded_images()) imgs.push_back(&b->px);
            for (Bitmap* b : m_skin->themed_system_images()) imgs.push_back(&b->px); // ours through the skin's theme
        } else if (const BitmapRef fb = sys->bitmap("wasabi.frame.basetexture"); fb.img) {
            imgs.push_back(&const_cast<Bitmap&>(*fb.img).px);
            if (const BitmapDef* d = sys->bitmap_def("wasabi.frame.basetexture"))
                for (Bitmap* b : m_skin->themed_system_images(d->file)) imgs.push_back(&b->px);
        }
    }
    // the stand-ins for Winamp's own groups, whole (their art isn't drawn at all)
    std::function<void(Group&)> standins = [&](Group& g) {
        for (const auto& c : g.children) {
            if (!c->visible || c->painting_alpha() <= 0) continue;
            if (auto* sub = dynamic_cast<Group*>(c.get())) {
                const RECT r = c->rect();
                if (sub->winamp_art_standin && r.right > r.left && r.bottom > r.top) out.push_back(r);
                else standins(*sub);
            }
        }
    };
    standins(l);
    if (imgs.empty() && !SkinData::system()) return out;
    std::vector<std::vector<uint32_t>> saved;
    for (auto* p : imgs) saved.push_back(*p);
    Surface a, b;
    for (auto* p : imgs) std::fill(p->begin(), p->end(), 0xFF000000u);
    m_own_font_fill = all_parts ? 0 : 0xFF000000u; // all_parts: art only, not text in our fonts
    m_own_art_fill = all_parts ? 0xFF000000u : 0;
    render(l, a);
    if (after) after(a);
    for (auto* p : imgs) std::fill(p->begin(), p->end(), 0xFFFFFFFFu);
    m_own_font_fill = all_parts ? 0 : 0xFFFFFFFFu;
    m_own_art_fill = all_parts ? 0xFFFFFFFFu : 0;
    render(l, b);
    m_own_font_fill = 0;
    m_own_art_fill = 0;
    if (after) after(b);
    for (size_t i = 0; i < imgs.size(); ++i) *imgs[i] = std::move(saved[i]);
    if (a.width() != b.width() || a.height() != b.height()) return out;
    std::vector<std::pair<int, int>> prev; // the previous row's runs, each the bottom row of an open rect in out
    std::vector<size_t> open;
    for (int y = 0; y < a.height(); ++y) {
        std::vector<std::pair<int, int>> runs;
        for (int x = 0; x < a.width();) {
            if (a.at(x, y) == b.at(x, y)) {
                ++x;
                continue;
            }
            const int x0 = x;
            while (x < a.width() && a.at(x, y) != b.at(x, y)) ++x;
            runs.emplace_back(x0, x);
        }
        std::vector<size_t> now;
        for (const auto& r : runs) {
            size_t idx = SIZE_MAX;
            for (size_t i = 0; i < prev.size(); ++i)
                if (prev[i] == r) idx = open[i];
            if (idx != SIZE_MAX) {
                out[idx].bottom = y + 1;
            } else {
                idx = out.size();
                out.push_back(RECT{r.first, y, r.second, y + 1});
            }
            now.push_back(idx);
        }
        prev = std::move(runs);
        open = std::move(now);
    }
    return out;
}

bool Engine::render_area(Layout& l, Surface& s, const RECT& area) {
    if (s.width() != std::max(1, l.width()) || s.height() != std::max(1, l.height())) return false;
    const RECT b{std::max<LONG>(area.left, 0), std::max<LONG>(area.top, 0), std::min<LONG>(area.right, s.width()), std::min<LONG>(area.bottom, s.height())};
    if (b.right <= b.left || b.bottom <= b.top) return true;
    for (int y = b.top; y < b.bottom; ++y) std::fill_n(s.data() + size_t(y) * s.width() + b.left, b.right - b.left, 0u);
    s.push_clip(b);
    s.area_render = true;
    paint_layout(l, s, b);
    s.area_render = false;
    s.pop_clip();
    return true;
}

void Engine::render(Layout& l, Surface& s, int max_w, int max_h) {
    int w = std::max(1, l.width()), h = std::max(1, l.height());
    if (max_w > 0) w = std::min(w, max_w);
    if (max_h > 0) h = std::min(h, max_h);
    if (s.width() != w || s.height() != h) s.resize(w, h);
    else s.clear();
    paint_layout(l, s, RECT{0, 0, s.width(), s.height()});
}

// render's drawing, of the pixels in bounds (the whole surface, or render_area's area, which is also the clip)
void Engine::paint_layout(Layout& l, Surface& s, const RECT& bounds) {
    l.paint(s, 255);
    // Objects that are real child windows in Wasabi (GuiObject::own_window) go on top of everything else.
    std::function<void(Group&, int)> windows = [&](Group& g, int a) {
        for (const auto& c : g.children) {
            const int pa = c->painting_alpha();
            if (!c->visible || pa <= 0) continue;
            const int ca = a * pa / 255;
            if (auto* sub = dynamic_cast<Group*>(c.get())) {
                windows(*sub, ca);
            } else if (c->own_window()) {
                const RECT& r = c->rect();
                if (r.right <= r.left || r.bottom <= r.top) continue;
                s.push_clip(r);
                c->paint(s, ca);
                s.pop_clip();
            }
        }
    };
    windows(l, 255);
    // Wasabi's subtracting region layers (sysregion -1/-2, e.g. a frame's rounded-corner masks): the
    // window is transparent where their image is opaque.
    bool composed = false; // the window region made of the groups' shapes (add_shape): "sub" (-1) layers cut there
    std::function<void(Group&)> cut = [&](Group& g) {
        for (const auto& c : g.children) {
            if (!c->visible) continue;
            if (auto* sub = dynamic_cast<Group*>(c.get())) {
                cut(*sub);
                continue;
            }
            auto* layer = dynamic_cast<Layer*>(c.get());
            if (!layer || !layer->region_subtract || !layer->image || (composed && layer->regionop == -1)) continue;
            const RECT& r = layer->rect();
            int lw = r.right - r.left, lh = r.bottom - r.top;
            // a relative size below zero (Nokia_3650's frame.cut.bot.middle, w="-331" in a 275 wide window): our rect
            // holds 0, Wasabi's the negative size - its region is scaled by it (mirrored to the left/up of the layer's
            // x/y) and clipped to that rect, which Windows normalises (CreateRectRgnIndirect)
            if (const Group* p = layer->parent()) {
                const RECT pr = p->rect();
                if (lw == 0 && layer->w_set && layer->rw == 1) lw = (pr.right - pr.left) + layer->w;
                if (lh == 0 && layer->h_set && layer->rh == 1) lh = (pr.bottom - pr.top) + layer->h;
            }
            const int iw = layer->image.width(), ih = layer->image.height();
            if (lw == 0 || lh == 0 || iw <= 0 || ih <= 0) continue;
            if (layer->tile && (lw < 0 || lh < 0)) continue; // Wasabi's tiling loop doesn't run: the bitmap's region, clipped away
            const int x_lo = std::max<int>(std::min<int>(r.left, r.left + lw), bounds.left), x_hi = std::min<int>(std::max<int>(r.left, r.left + lw), bounds.right);
            const int y_lo = std::max<int>(std::min<int>(r.top, r.top + lh), bounds.top), y_hi = std::min<int>(std::max<int>(r.top, r.top + lh), bounds.bottom);
            // Layer::getRegion: a stretched layer's bitmap region is scaled with RegionI::scale(w, h, TRUE) - each
            // rect's left/top (int)(v * s - 1), right/bottom (int)(v * s + 0.99999), on both axes even when only
            // one is stretched - then clipped to the layer; at its own size (or tiled) it is the bitmap's.
            const float sx = float(lw) / float(iw), sy = float(lh) / float(ih);
            if (lw > 0 && lh > 0 && (layer->tile || (sx == 1.0f && sy == 1.0f))) {
                for (int y = y_lo; y < y_hi; ++y)
                    for (int x = x_lo; x < x_hi; ++x)
                        if (layer->image.pixel((x - r.left) % iw, (y - r.top) % ih) >> 24) s.data()[size_t(y) * s.width() + x] = 0;
                continue;
            }
            // the region's rects as Windows keeps them: each band of equal rows, its runs of opaque pixels; scaled per
            // rect (per pixel would agree for positive factors only: a negative one truncates toward zero)
            auto runs_of = [&](int by) {
                std::vector<std::pair<int, int>> out;
                for (int bx = 0; bx < iw;) {
                    if (!(layer->image.pixel(bx, by) >> 24)) {
                        ++bx;
                        continue;
                    }
                    const int start = bx;
                    while (bx < iw && (layer->image.pixel(bx, by) >> 24)) ++bx;
                    out.emplace_back(start, bx);
                }
                return out;
            };
            for (int by = 0; by < ih;) {
                const auto runs = runs_of(by);
                int band_end = by + 1;
                while (band_end < ih && runs_of(band_end) == runs) ++band_end;
                const int ya = int(double(by) * sy - 1), yb = int(double(band_end) * sy + 0.99999);
                const int y0 = std::max<int>(y_lo, r.top + std::min(ya, yb));
                const int y1 = std::min<int>(y_hi, r.top + std::max(ya, yb));
                for (const auto& [rx0, rx1] : runs) {
                    if (y0 >= y1) break;
                    const int xa = int(double(rx0) * sx - 1), xb = int(double(rx1) * sx + 0.99999);
                    const int x0 = std::max<int>(x_lo, r.left + std::min(xa, xb));
                    const int x1 = std::min<int>(x_hi, r.left + std::max(xa, xb));
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x) s.data()[size_t(y) * s.width() + x] = 0;
                }
                by = band_end;
            }
        }
    };
    // Without desktop alpha Wasabi gives the window the region of the base texture's fully opaque pixels
    // (Layout::setBaseTexture: RegionI(..., minalpha 255)) and draws it without per-pixel alpha.
    // Children with a region op (sysregion) add their shapes (BaseWnd::computeComposedRegion). A detached group
    // (skin.about.group in Preferences: no container) is a Group, not a Layout: its region is its whole rect
    // (BaseWnd's rectrgn, on by default) plus its children's, so nothing is cut (Media_Whore's about page).
    const RECT area = bounds;
    const int aw = area.right - area.left;
    // a pixel of bounds in the surface, from its index in a mask over bounds
    const auto at = [&](size_t i) -> uint32_t& { return s.data()[size_t(area.top + int(i) / aw) * s.width() + area.left + int(i) % aw]; };
    if (!l.desktop_alpha_on() && l.container) {
        std::vector<uint8_t> mask(size_t(aw) * (area.bottom - area.top), 0);
        l.add_shape(mask, area, 255);
        const bool shaped = l.base_texture() || std::any_of(l.children.begin(), l.children.end(), [](const auto& c) { return c->region_op() != 0; });
        if (shaped) {
            composed = true;
            for (size_t i = 0; i < mask.size(); ++i) at(i) = mask[i] ? at(i) | 0xFF000000u : 0;
        } else {
            // neither a background nor children with a region op: no window region, the whole window drawn opaque (what's drawn may
            // leave its alpha below 255: Canvas::fillRectAlpha keeps or replaces it, Surface::fill_rect_alpha)
            for (size_t i = 0; i < mask.size(); ++i) at(i) |= 0xFF000000u;
        }
    } else if (l.container && l.alpha_background_bmp && l.has_web_page()) {
        // drawn opaque by Winamp (Layout::has_web_page): our alpha kept, but only within the window region Winamp gives
        // it, the background's fully opaque pixels and its children's region ops (Styx's main window: its background's
        // soft left edge isn't shown). Only with alphabackground= (seen in Winamp): a desktopalpha="1" layout isn't cut
        // so (Capped's and Cell's notifiers, The_WB_Winamp_5_Skin's browser, Boarding_House_Winamp3_Skin's normal2)
        std::vector<uint8_t> mask(size_t(aw) * (area.bottom - area.top), 0);
        l.add_shape(mask, area, 255);
        if (l.base_texture() || std::any_of(l.children.begin(), l.children.end(), [](const auto& c) { return c->region_op() != 0; })) {
            composed = true;
            for (size_t i = 0; i < mask.size(); ++i)
                if (!mask[i]) at(i) = 0;
        }
    }
    cut(l); // subtracted last (BaseWnd::updateWindowRegion)
}

POINT Engine::center_shift(const RECT& wa, const std::function<SIZE(const Layout&)>& size_of) const {
    // Wasabi's SkinParser::getSkinRect: every container, shown or not, at its default position (-1: 0) with its
    // current layout's size - not where the windows are (a script may have moved one: boxOr's notifier). A dynamic
    // one only once made (open): Wasabi keeps the others as templates, not containers (boxOr's Component)
    int x = 99999, y = 99999, x2 = -1, y2 = -1;
    for (const auto& c : m_containers) {
        const Layout* l = c->current;
        if (!l || (c->dynamic && !c->visible)) continue;
        const SIZE sz = size_of(*l);
        if (sz.cx < 0) continue; // left out by the caller
        const int cx = c->default_x != -1 ? from_script(c->default_x) : 0;
        const int cy = c->default_y != -1 ? from_script(c->default_y) : 0;
        x = std::min(x, cx);
        y = std::min(y, cy);
        x2 = std::max(x2, cx + int(sz.cx));
        y2 = std::max(y2, cy + int(sz.cy));
    }
    if (x2 <= 0 || y2 <= 0 || x == 99999 || y == 99999) return POINT{0, 0}; // no rect: not centred, as in Wasabi
    const RECT box{x, y, x2, y2};
    return POINT{wa.left + ((wa.right - wa.left) - (box.right - box.left)) / 2, wa.top + ((wa.bottom - wa.top) - (box.bottom - box.top)) / 2};
}

bool Engine::render_group(const std::string& id, int w, int h, Surface& s) {
    const XmlNode* def = m_skin->groupdef(id);
    if (!def || w <= 0 || h <= 0) return false;
    Ref<Layout> l(new Layout(this, nullptr)); // detached: no window, no container
    fill_group(*l, *def);
    l->w = w;
    l->h = h;
    l->w_set = l->h_set = true;
    l->layout_now();
    render(*l, s);
    l->kill();
    // Over black, opaque: the window hosting it starts each paint cleared to black (BaseWnd::prepareFrameBuffer),
    // so what the group leaves transparent shows black (premultiplied pixels over black: their colour as it is).
    for (size_t i = 0, n = size_t(s.width()) * s.height(); i < n; ++i) s.data()[i] |= 0xFF000000u;
    return true;
}

bool Engine::open_about(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (m_about && m_about->alive()) {
        if (m_about->w != w || m_about->h != h) {
            m_about->w = w;
            m_about->h = h;
            m_about->layout_now();
        }
        return true;
    }
    const XmlNode* def = m_skin->groupdef("skin.about.group");
    if (!def) return false;
    Ref<Layout> l(new Layout(this, nullptr)); // detached: no window, no container
    fill_group(*l, *def);
    l->w = w;
    l->h = h;
    l->w_set = l->h_set = true;
    l->layout_now();
    m_about = l;
    start_scripts(*l);
    // gen_ff's prefs_about: the group made start-hidden, init, then setVisible(1): onSetVisible(true) for its shown
    // children and the group (Laboratory_Clinical_Art's about.maki starts its glow timer there)
    if (l->alive()) {
        l->on_shown(true);
        l->notify_children_visible(true);
        if (l->alive()) l->fire("onsetvisible", {Value::of_bool(true)});
    }
    return m_about && m_about->alive();
}

bool Engine::render_about(Surface& s) {
    if (!m_about || !m_about->alive()) return false;
    render(*m_about, s);
    for (size_t i = 0, n = size_t(s.width()) * s.height(); i < n; ++i) s.data()[i] |= 0xFF000000u; // as render_group
    return true;
}

void Engine::close_about() {
    Ref<Layout> l = std::move(m_about);
    if (!l || !l->alive()) return;
    stop_scripts(*l);
    l->kill();
}

void Engine::on_play_status_changed() {
    const int st = m_host.play_status();
    const int prev = std::exchange(m_last_status, st);
    if (st == prev) return;
    // a play start: its info comes on the next tick (Graviton_1.1's displaycontent.maki writes its own bit rate and
    // sample rate text when onPlay finds getSongInfoText set, else retries on a timer its onPause stops; Winamp shows
    // the songinfo display's "320kbps stereo 44.1kHz" in the paused tracks state)
    m_info_pending = st == 1 && prev == 0;
    if (st == 1) fire_system(prev == -1 ? "onresume" : "onplay");
    else if (st == -1) fire_system("onpause");
    else fire_system("onstop");
    notify_texts();
}

bool Engine::show_notification() {
    // SystemObject::onShowNotification: the scripts from the last loaded, until one runs "complete" or returns a value
    std::vector<Script*> scripts(m_live_scripts.rbegin(), m_live_scripts.rend());
    for (Script* s : scripts) {
        if (!m_live_scripts.count(s) || s->disabled) continue;
        bool handled = false;
        Script* prev = m_current;
        m_current = s;
        const Value r = s->fire(s->system(), "onshownotification", nullptr, 0, &handled);
        m_current = prev;
        if (handled && (s->completed() || r.to_int() != 0)) return true;
    }
    return false;
}

void Engine::on_title_changed(bool force, const std::wstring* title) {
    // as gen_ff's Core (wa2core.cpp gotCallback): onTitleChange only when the title differs from the last (Baroque's
    // cover pictures step on each: a new track with the stopped list's title sends none)
    const std::wstring t = title ? *title : m_host.title();
    const auto same = [&](const std::wstring& a) {
        return a.size() == t.size() && std::equal(a.begin(), a.end(), t.begin(), [](wchar_t x, wchar_t y) { return towlower(x) == towlower(y); });
    };
    // URLCHANGE first, with the current file when it differs from the last (case aside), as gotCallback sends it
    // (Quinto_5.4's CD and vinyl record players, its playlist editor's cover lookup)
    const std::wstring url = m_host.play_item_string();
    if (force || !m_last_url || _wcsicmp(m_last_url->c_str(), url.c_str()) != 0) {
        m_last_url = url;
        fire_system("onurlchange", {Value::of_string(url)});
    }
    if (force || !m_last_title || !same(*m_last_title)) {
        m_title_sent = true;
        m_last_title = t;
        fire_system("ontitlechange", {Value::of_string(t)});
    }
    on_info_changed(); // Winamp's info callback follows the title's
    notify_texts();
}

// gen_ff's IPC_CB_MISC_INFO (wa2core.cpp): INFOCHANGE with the song info text when any of the three changed
void Engine::on_info_changed() {
    if (m_info_pending) return; // announced once known (tick_at)
    const int now[3] = {m_host.bitrate(), m_host.samplerate(), m_host.channels()};
    if (std::equal(now, now + 3, m_last_info)) return;
    std::copy(now, now + 3, m_last_info);
    fire_system("oninfochange", {Value::of_string(m_host.song_info())});
}

void Engine::notify_texts() {
    std::vector<Ref<Text>> texts;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            else if (auto* t = dynamic_cast<Text*>(c.get())) texts.emplace_back(t);
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
    for (const auto& t : texts)
        if (t->alive()) t->notify_text_changed();
}

void Engine::on_volume_changed() { fire_system("onvolumechanged", {Value::of_int(m_host.volume())}); }

void Engine::seek(int ms) {
    m_host.seek_ms(ms);
    fire_system("onseek", {Value::of_int(ms)});
}

void Engine::on_eq_changed() { poll_eq(); }

// gen_ff's AlbumArt loads the now-playing art on a thread and calls the layer back on the main thread (an APC), on
// every load: refresh() always, a track change when the layer is shown (not noautorefresh). onAlbumArtLoaded(1)
// only with art found: without, none comes (Winamp_Modern's notifier then shows by its own 3 s fallback timer).
void Engine::refresh_album_art(Layer& l) {
    l.art_loading = true;
    if (m_host.album_art_state() >= 0) m_art_due.push_back(Ref<Layer>(&l)); // loaded: answered at the next tick
}

void Engine::on_album_art_loaded() {
    std::vector<Ref<Layer>> arts;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* l = dynamic_cast<Layer*>(c.get()); l && l->is_a(cls::AlbumArtLayer) &&
                (l->art_loading || (!l->art_noautorefresh && l->is_visible())))
                arts.push_back(Ref<Layer>(l));
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
        }
    };
    for (const auto& c : m_containers)
        for (const auto& l : c->layouts) walk(*l);
    for (const Ref<Layer>& l : arts)
        if (std::none_of(m_art_due.begin(), m_art_due.end(), [&](const Ref<Layer>& d) { return d.get() == l.get(); })) m_art_due.push_back(l);
}

// Core::setEqBand / setEQPreamp (gen_ff wa2core.cpp): the value clamped to -127..127, kept as the current one
// (the poll after it then sees no change) and sent as onEqBandChanged / onEqPreAmpChanged at once, even when
// unchanged (skins re-set every band in onScriptLoaded to place their sliders, e.g. Apill).
void Engine::script_set_eq_band(int band, int value) {
    band = std::clamp(band, 0, 9);
    value = std::clamp(value, -127, 127);
    m_eq_seen[band] = value;
    m_host.set_eq_band(band, value);
    m_eq_seen[band] = m_host.eq_band(band);
    fire_system("oneqbandchanged", {Value::of_int(band), Value::of_int(value)});
}

void Engine::script_set_eq_preamp(int value) {
    value = std::clamp(value, -127, 127);
    // the preamp keeps the exact value (Core::m_lasteqpreamp), which getEqPreamp reads until the poll finds the
    // level's value differs (Scion's getEqPreamp() - 1, then + 1: back at 1, not the level's -3 + 1)
    m_host.set_eq_preamp(value);
    m_eq_seen[10] = value;
    m_eq_preamp_set = true;
    fire_system("oneqpreampchanged", {Value::of_int(value)});
}

// Core::getEQPreamp: the last value set or polled (m_lasteqpreamp), the player's before the first poll.
int Engine::script_eq_preamp() { return m_eq_on_seen < 0 && !m_eq_preamp_set ? m_host.eq_preamp() : m_eq_seen[10]; }

// As Winamp's core callbacks: one event per band / preamp that changed, and on/off on its own.
void Engine::poll_eq() {
    const bool first = m_eq_on_seen < 0;
    const int on = m_host.eq_enabled() ? 1 : 0;
    if (on != m_eq_on_seen) {
        m_eq_on_seen = on;
        if (!first) fire_system("oneqchanged", {Value::of_int(on)});
    }
    for (int b = 0; b < 11; ++b) {
        const int v = b < 10 ? m_host.eq_band(b) : m_host.eq_preamp();
        if (v == m_eq_seen[b] && !first) continue;
        m_eq_seen[b] = v;
        if (first) continue;
        if (b < 10) fire_system("oneqbandchanged", {Value::of_int(b), Value::of_int(v)});
        else fire_system("oneqpreampchanged", {Value::of_int(v)});
    }
}

} // namespace wsz::modern
