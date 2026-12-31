// Native implementations of MAKI methods.
#include "modern/engine.h"
#include "modern/objects.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <locale.h>

namespace wsz::modern {

namespace {

const Value& arg(const Value* a, int n, int i) {
    static const Value none;
    return i < n ? a[i] : none;
}

#define FN [](Engine & e, ScriptObject & self, const Value* a, int n) -> Value

static void zorder_near(GuiObject& w, GuiObject* o, int add) {
    Group* p = w.parent();
    if (!p || !o) return;
    auto& c = p->children;
    auto at = [&](GuiObject* x) { return std::find_if(c.begin(), c.end(), [&](const Ref<GuiObject>& r) { return r.get() == x; }); };
    const auto bi = at(o), wi = at(&w);
    if (bi == c.end() || wi == c.end()) return;
    const int n = int(c.size()), pos = int(bi - c.begin()) + add, idx = n - pos - 1;
    if (idx < 0 || idx > n - 1) return;
    Ref<GuiObject> keep = *wi;
    c.erase(wi);
    c.insert(c.begin() + idx, keep);
    w.invalidate();
}

#define A(i) arg(a, n, i)
#define UNUSED (void)e, (void)self, (void)a, (void)n

namespace {
// System.getViewport*FromPoint(x, y)
RECT viewport_at(Engine& e, const Value* a, int n) {
    return e.host().viewport_at(POINT{e.from_script(arg(a, n, 0).to_int()), e.from_script(arg(a, n, 1).to_int())});
}
// System.getMonitor*FromPoint(x, y)
RECT monitor_at(Engine& e, const Value* a, int n) {
    return e.host().monitor_at(POINT{e.from_script(arg(a, n, 0).to_int()), e.from_script(arg(a, n, 1).to_int())});
}
// System.getViewport*FromGuiObject / getMonitor*FromGuiObject(obj): the monitor of obj's window (Wasabi::Std::
// getViewport on its root window's handle); no object: the monitor at 0,0
RECT screen_of(Engine& e, const Value* a, int n, bool full) {
    auto* g = dynamic_cast<GuiObject*>(arg(a, n, 0).obj());
    return e.host().screen_of(g ? g->layout() : nullptr, full);
}
} // namespace

Value str(std::wstring s) { return Value::of_string(std::move(s)); }
Value num(int v) { return Value::of_int(v); }
Value obj(ScriptObject* o) { return Value::of_object(o); }
Value none() { return Value::of_int(0); }
// A GammaGroup object's group (looked up by set and name), null without one
GammaGroup* gamma_of(Engine& e, ScriptObject& self) {
    const auto& g = static_cast<GammaGroupObject&>(self);
    return e.skin().gamma_group(g.set, g.group);
}
// An argument's raw idata (the VCPU passes arguments unconverted): a float's bits, a double's low 32 bits
int raw_idata(const Value& v) { return v.type == VType::Double || v.type == VType::Float ? v.i : v.to_int(); }

std::string sa(const Value& v) { return narrow(v.type == VType::String ? v.s : v.to_string()); }

// A WinampConfigGroup item: setBool's value, else Winamp's default (WinampAttributes.cpp); 0 for an unknown one.
// Item names are case-sensitive as in Winamp.
int winamp_config_value(Engine& e, ScriptObject& self, const std::string& item) {
    const std::string& g = static_cast<WinampConfigGroupObject&>(self).group;
    if (auto it = e.winamp_config.find(g + "/" + item); it != e.winamp_config.end()) return it->second;
    static const std::map<std::string, int> defaults = {
        {"eq/frequencies", 0}, {"eq/type", 0}, {"eq/limiter", 1},
        {"video/overlay", 1}, {"video/YV12", 1}, {"video/vsync", 1}, {"video/ddraw", 1}, {"video/gdiplus", 0},
        {"video/autoopen", 1}, {"video/autoclose", 1}, {"video/auto_fs", 0},
    };
    auto d = defaults.find(g + "/" + item);
    return d != defaults.end() ? d->second : 0;
}

SystemObject& sys(ScriptObject& s) { return static_cast<SystemObject&>(s); }
GuiObject& gui(ScriptObject& s) { return static_cast<GuiObject&>(s); }

// nu/regexp's Match, as Winamp's XML reader tests a callback's pattern against the whole element path: '*' any run
// (across elements too), '?' any one character ([sets] aside)
bool glob_match(const wchar_t* p, const wchar_t* t) {
    for (; *p; ++p, ++t) {
        if (*p == L'*') {
            while (p[1] == L'*') ++p;
            if (!p[1]) return true;
            for (; *t; ++t)
                if (glob_match(p + 1, t)) return true;
            return false;
        }
        if (!*t || (*p != L'?' && *p != *t)) return false;
    }
    return !*t;
}

// SXmlDoc::startParsing: each element whose path (uppercase, Winamp's case-insensitive reader) a pattern matches
// gets parser_onCallback(path, tag, names, values) at its start and parser_onCloseCallback(path, tag) at its end; the
// path with '/' between elements, as the script gave its patterns
void xmldoc_walk(Engine& e, XmlDocObject& doc, const XmlNode& n, std::wstring path) {
    for (const auto& c : n.children) {
        if (!c || c->tag.empty() || c->tag[0] == '#') continue;
        std::wstring p = path.empty() ? widen(c->tag) : path + L"/" + widen(c->tag);
        for (auto& ch : p) ch = towupper(ch);
        const bool hit = std::any_of(doc.patterns.begin(), doc.patterns.end(), [&](const std::wstring& m) { return glob_match(m.c_str(), p.c_str()); });
        const std::wstring tag = widen(c->tag); // our reader keeps tags lowercase
        if (hit) {
            Ref<ListObject> names(new ListObject(&e)), values(new ListObject(&e));
            for (const auto& [k, v] : c->attrs) {
                names->items.push_back(Value::of_string(widen(c->raw_name(k))));
                values->items.push_back(Value::of_string(widen(v)));
            }
            const Value args[4] = {Value::of_string(p), Value::of_string(tag), Value::of_object(names.get()), Value::of_object(values.get())};
            e.fire(&doc, "parser_oncallback", args, 4);
        }
        if (!doc.alive()) return;
        xmldoc_walk(e, doc, *c, p);
        if (hit && doc.alive()) {
            const Value args[2] = {Value::of_string(p), Value::of_string(tag)};
            e.fire(&doc, "parser_onclosecallback", args, 2);
        }
        if (!doc.alive()) return;
    }
}

std::wstring time_str(int secs, bool long_form) {
    wchar_t buf[48];
    if (secs < 0) secs = 0;
    if (long_form || secs >= 3600) swprintf(buf, 48, L"%d:%02d:%02d", secs / 3600, (secs / 60) % 60, secs % 60);
    else swprintf(buf, 48, L"%d:%02d", secs / 60, secs % 60);
    return buf;
}

// Wasabi's getLeft/getTop: the position in the layout (its objects are virtual windows placed in the
// layout window's coordinates), the same coordinates as mouse events, also inside nested groups.
int layout_left(GuiObject& g) { return g.rect().left; }
int layout_top(GuiObject& g) { return g.rect().top; }

GuiObject* find_in(GuiObject& g, const std::string& id) {
    if (auto* grp = dynamic_cast<Group*>(&g)) return grp->find_object(id);
    return nullptr;
}

void key_lower(std::wstring& s) {
    for (auto& c : s) c = towlower(c);
}

// Layer.setRegionFromMap / Region.loadFromMap (RegionI::alphaToRegionRect, threshold mode): a map pixel is
// inside when it isn't fully transparent and each of its (premultiplied) channels is >= the byte, or <= it
// when inversed.
static uint8_t map_pixel_in(uint32_t p, int byte, bool inversed) {
    if (!(p >> 24)) return 0;
    const int thr = byte & 0xFF;
    const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
    return (inversed ? r <= thr && g <= thr && b <= thr : r >= thr && g >= thr && b >= thr) ? 1 : 0;
}

void register_system() {
    register_method(cls::System, "getscriptgroup", FN {
        UNUSED;
        return obj(sys(self).script ? sys(self).script->group : nullptr);
    });
    // Winamp 3 components (WACs): none in Winamp 5, getWac gives null; Wac's own methods are Wasabi's deprecated
    // no-ops (wacobj.cpp)
    register_method(cls::System, "getwac", FN { UNUSED; return Value::null_object(); });
    for (const char* m : {"sendcommand", "show", "hide", "isvisible", "onshow", "onhide", "setstatusbar", "getstatusbar"})
        register_method(cls::Wac, m, FN { UNUSED; return none(); });
    register_method(cls::System, "getparam", FN { UNUSED; return str(sys(self).script ? sys(self).script->param : L""); });
    register_method(cls::System, "messagebox", FN {
        UNUSED;
        // MsgBox::run: with a notanymore id, the answer kept in public config "msgbox_defaultvalue_<id>" (-1: none)
        // is given without asking; ticking "Do not show this message anymore" keeps the button pressed there
        const std::wstring id = A(3).type == VType::String ? A(3).s : L"";
        const std::wstring key = L"msgbox_defaultvalue_" + id;
        if (!id.empty()) {
            const int kept = int(wcstol(e.host().get_private(L"public", key, L"-1").c_str(), nullptr, 10));
            if (kept != -1) return num(kept);
        }
        bool not_anymore = false;
        const int r = e.host().message_box(A(0).s, A(1).s, A(2).to_int(), !id.empty(), not_anymore);
        if (!id.empty() && not_anymore) e.host().set_private(L"public", key, std::to_wstring(r));
        return num(r);
    });
    register_method(cls::System, "integertostring", FN { UNUSED; return str(std::to_wstring(A(0).to_int())); });
    register_method(cls::System, "stringtointeger", FN { UNUSED; return num(A(0).to_int()); });
    register_method(cls::System, "floattostring", FN {
        UNUSED;
        // SystemObject::vcpu_floatToString: "%f" (C locale), then cut to digits= decimals (not rounded:
        // Itemskin's 1.40886 MB is "1.40"), zeros added up to it; 0 or less: no dot
        wchar_t buf[400];
        _snwprintf_s(buf, 400, _TRUNCATE, L"%f", A(0).to_double());
        std::wstring s = buf;
        const int digits = A(1).to_int();
        const size_t dot = s.find(L'.');
        if (dot != std::wstring::npos) {
            if (digits > 0) {
                const int have = int(s.size() - dot - 1);
                if (have < digits) s.append(size_t(std::min(digits, 272) - have), L'0');
                else s.resize(dot + 1 + digits);
            } else s.resize(dot);
        } else if (digits > 0) s += L"." + std::wstring(size_t(std::min(digits, 272)), L'0');
        return str(s);
    });
    register_method(cls::System, "stringtofloat", FN { UNUSED; return Value::of_float(A(0).to_float()); });
    register_method(cls::System, "integertotime", FN { UNUSED; return str(time_str(A(0).to_int() / 1000, false)); });
    register_method(cls::System, "integertolongtime", FN { UNUSED; return str(time_str(A(0).to_int() / 1000, true)); });
    // SystemObject::dateToTime / dateToLongTime: a getDate time's local "H:MM" / "H:MM:SS"
    register_method(cls::System, "datetotime", FN {
        UNUSED;
        const tm t = e.date_fields(A(0).to_int());
        wchar_t buf[32];
        swprintf(buf, 32, L"%d:%02d", t.tm_hour, t.tm_min);
        return str(buf);
    });
    register_method(cls::System, "datetolongtime", FN {
        UNUSED;
        const tm t = e.date_fields(A(0).to_int());
        wchar_t buf[32];
        swprintf(buf, 32, L"%d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
        return str(buf);
    });
    register_method(cls::System, "gettimeofday", FN { UNUSED; return num(e.time_of_day_ms()); });
    register_method(cls::System, "getdate", FN { UNUSED; return num(e.unix_time()); });
    // getDateYear .. getDateDst: localtime's tm fields of a getDate time (year since 1900, month and weekday from 0)
    register_method(cls::System, "getdateyear", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_year); });
    register_method(cls::System, "getdatemonth", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_mon); });
    register_method(cls::System, "getdateday", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_mday); });
    register_method(cls::System, "getdatedow", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_wday); });
    register_method(cls::System, "getdatedoy", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_yday); });
    register_method(cls::System, "getdatehour", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_hour); });
    register_method(cls::System, "getdatemin", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_min); });
    register_method(cls::System, "getdatesec", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_sec); });
    // SystemObject::formatLongDate: wcsftime's "%#c" in Winamp's C locale (it sets LC_NUMERIC only), e.g. "Tuesday,
    // December 29, 2026 15:04:05" (Quinto_5.4's exported color theme's "Generated by" line)
    // formatDate: "%c", e.g. "12/29/26 15:04:05" (Azenis_2's date line)
    static const auto format_date = [](Engine& e, int when, const wchar_t* fmt) {
        const tm t = e.date_fields(when);
        wchar_t buf[256] = {};
        _locale_t c = _create_locale(LC_ALL, "C");
        _wcsftime_l(buf, 256, fmt, &t, c);
        _free_locale(c);
        return std::wstring(buf);
    };
    register_method(cls::System, "formatlongdate", FN { UNUSED; return str(format_date(e, A(0).to_int(), L"%#c")); });
    register_method(cls::System, "formatdate", FN { UNUSED; return str(format_date(e, A(0).to_int(), L"%c")); });
    register_method(cls::System, "getdatedst", FN { UNUSED; return num(e.date_fields(A(0).to_int()).tm_isdst); });
    register_method(cls::System, "gettickcount", FN { UNUSED; return num(e.tick_count()); });
    register_method(cls::System, "gettoken", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        const std::wstring& sep = A(1).s;
        int idx = A(2).to_int();
        if (sep.empty()) return str(idx == 0 ? s : L"");
        size_t start = 0;
        for (;;) {
            const size_t p = s.find(sep, start);
            if (idx == 0) return str(s.substr(start, p == std::wstring::npos ? std::wstring::npos : p - start));
            if (p == std::wstring::npos) return str(L"");
            start = p + sep.size();
            --idx;
        }
    });
    register_method(cls::System, "strleft", FN { UNUSED; return str(A(0).s.substr(0, std::max(0, A(1).to_int()))); });
    register_method(cls::System, "strright", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        const size_t k = std::min<size_t>(s.size(), std::max(0, A(1).to_int()));
        return str(s.substr(s.size() - k));
    });
    register_method(cls::System, "strmid", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        // SOM::mid: a length of -1 is the rest of the string (Azenis_mimi's notifier: strsearch's -1 for none)
        const int st = std::max(0, A(1).to_int()), l = A(2).to_int(), len = l == -1 ? int(s.size()) : std::max(0, l);
        return str(size_t(st) < s.size() ? s.substr(st, len) : L"");
    });
    // translate: the language pack's string, the text itself without one (foobar2000 has no skin translations)
    // lockUI / unlockUI: nested (SkinApi::skin_setLockUI); the skin windows hold their clicks and keys meanwhile
    // (Winamp_Modern's drawer while it slides open or shut)
    register_method(cls::System, "lockui", FN { UNUSED; ++e.ui_lock; return num(0); });
    register_method(cls::System, "unlockui", FN { UNUSED; if (e.ui_lock > 0) --e.ui_lock; return num(0); });
    register_method(cls::System, "translate", FN { UNUSED; return str(A(0).s); });
    // SystemObject::getFileSize: the file's size in bytes, 0 when it can't be opened. A path in the skin (a script param's
    // "@SKINPATH@...", which Winamp has as its unpacked folder: Quinto_5.4's component check) is its file in the
    // archive; any other one on disk (Quinto_5.4's CUE Player: the music file a cue sheet names).
    register_method(cls::System, "getfilesize", FN {
        UNUSED;
        const std::wstring f = A(0).type == VType::String ? A(0).s : A(0).to_string();
        if (f.empty()) return num(0);
        if (f[0] == L'@') { // @SKINPATH@ (unsubstituted in script params), @SKINSPATH@...
            const auto* d = e.skin().file(narrow(f));
            return num(d ? int(d->size()) : 0);
        }
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return num(0);
        return num(int(fa.nFileSizeLow));
    });
    register_method(cls::System, "strlen", FN { UNUSED; return num(int(A(0).s.size())); });
    register_method(cls::System, "strsearch", FN {
        UNUSED;
        const size_t p = A(0).s.find(A(1).s);
        return num(p == std::wstring::npos ? -1 : int(p));
    });
    register_method(cls::System, "strupper", FN {
        UNUSED;
        std::wstring s = A(0).s;
        for (auto& c : s) c = towupper(c);
        return str(s);
    });
    register_method(cls::System, "strlower", FN {
        UNUSED;
        std::wstring s = A(0).s;
        key_lower(s);
        return str(s);
    });
    register_method(cls::System, "urlencode", FN { UNUSED; return str(A(0).s); });
    register_method(cls::System, "removepath", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        const size_t p = s.find_last_of(L"\\/");
        return str(p == std::wstring::npos ? s : s.substr(p + 1));
    });
    register_method(cls::System, "getpath", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        const size_t p = s.find_last_of(L"\\/");
        return str(p == std::wstring::npos ? L"" : s.substr(0, p));
    });
    register_method(cls::System, "getextension", FN {
        UNUSED;
        const std::wstring& s = A(0).s;
        const size_t p = s.find_last_of(L'.');
        return str(p == std::wstring::npos ? L"" : s.substr(p + 1));
    });
    // Math
    register_method(cls::System, "random", FN { UNUSED; const int m = A(0).to_int(); return num(m > 0 ? e.random() % m : 0); });
    register_method(cls::System, "integer", FN { UNUSED; return num(int(A(0).to_double())); });
    register_method(cls::System, "frac", FN { UNUSED; double ip; return Value::of_double(modf(A(0).to_double(), &ip)); });
    register_method(cls::System, "sin", FN { UNUSED; return Value::of_double(std::sin(A(0).to_double())); });
    register_method(cls::System, "cos", FN { UNUSED; return Value::of_double(std::cos(A(0).to_double())); });
    register_method(cls::System, "tan", FN { UNUSED; return Value::of_double(std::tan(A(0).to_double())); });
    register_method(cls::System, "asin", FN { UNUSED; return Value::of_double(std::asin(A(0).to_double())); });
    register_method(cls::System, "acos", FN { UNUSED; return Value::of_double(std::acos(A(0).to_double())); });
    register_method(cls::System, "atan", FN { UNUSED; return Value::of_double(std::atan(A(0).to_double())); });
    register_method(cls::System, "atan2", FN { UNUSED; return Value::of_double(std::atan2(A(0).to_double(), A(1).to_double())); });
    register_method(cls::System, "pow", FN { UNUSED; return Value::of_double(std::pow(A(0).to_double(), A(1).to_double())); });
    register_method(cls::System, "sqr", FN { UNUSED; const double v = A(0).to_double(); return Value::of_double(v * v); });
    register_method(cls::System, "sqrt", FN { UNUSED; return Value::of_double(std::sqrt(std::max(0.0, A(0).to_double()))); });
    register_method(cls::System, "log", FN { UNUSED; return Value::of_double(std::log(std::max(1e-300, A(0).to_double()))); });
    register_method(cls::System, "log10", FN { UNUSED; return Value::of_double(std::log10(std::max(1e-300, A(0).to_double()))); });
    register_method(cls::System, "ln", FN { UNUSED; return Value::of_double(std::log(std::max(1e-300, A(0).to_double()))); });
    register_method(cls::System, "exp", FN { UNUSED; return Value::of_double(std::exp(A(0).to_double())); });
    register_method(cls::System, "mod", FN { UNUSED; const int d = A(1).to_int(); return num(d ? A(0).to_int() % d : 0); });

    // Skin / windows
    // a dynamic container exists only once made (SkinParser: at load only with default_visible, else by
    // newDynamicContainer): none for the skin's hidden template (CardiumII's notify.m makes its notifier when
    // getContainer finds none)
    register_method(cls::System, "getcontainer", FN {
        UNUSED;
        Container* c = e.find_container(sa(A(0)));
        if (c && c->dynamic && !c->script_made && !c->default_visible && !c->visible) c = nullptr;
        return obj(c);
    });
    register_method(cls::System, "newgroupaslayout", FN { UNUSED; return obj(e.new_group_layout(sa(A(0)))); });
    register_method(cls::System, "newdynamiccontainer", FN { UNUSED; return obj(e.new_container(sa(A(0)))); });
    // isNamedWindowVisible / hideNamedWindow / showWindow(guid, prefcontainer, transient): one of Winamp's windows by
    // its GUID (the playlist, vis, video, Media Library...). Shown as a toggle would open it (the scripts'
    // onGetCancelComponent first; Video: the element chosen in Preferences, foobar2000 plays no video); others: false
    // / nothing. Winamp_Modern's drawer: detaching asks whether the video/vis is shown, closes the drawer and shows
    // it on its own.
    register_method(cls::System, "isnamedwindowvisible", FN { UNUSED; return Value::of_bool(e.component_visible(window_alias(sa(A(0))))); });
    register_method(cls::System, "hidenamedwindow", FN { UNUSED; e.hide_component(window_alias(sa(A(0)))); return none(); });
    register_method(cls::System, "showwindow", FN {
        UNUSED;
        const std::string alias = window_alias(sa(A(0)));
        if (!alias.empty() && !e.component_visible(alias)) e.host().action("toggle", alias, nullptr);
        return none();
    });
    // SystemObject::isObjectValid: the object is still in Wasabi's live script objects (a closed dynamic container
    // isn't: -Graviton-'s file selector reopens after its own close button)
    register_method(cls::System, "isobjectvalid", FN {
        UNUSED;
        const ScriptObject* o = A(0).obj();
        return Value::of_bool(o && o->alive());
    });
    register_method(cls::System, "getruntimeversion", FN { UNUSED; return str(L"5.666"); });
    register_method(cls::System, "getskinname", FN { UNUSED; return str(e.skin().file_name()); });
    register_method(cls::System, "getmonitorwidth", FN { UNUSED; return num(e.to_script(e.host().screen_size().cx)); });
    register_method(cls::System, "getmonitorheight", FN { UNUSED; return num(e.to_script(e.host().screen_size().cy)); });
    // getMonitorLeft/Top: Wasabi's getMonitorLeftFromGuiObject without an object, the monitor at 0,0
    register_method(cls::System, "getmonitorleft", FN { UNUSED; return num(e.to_script(e.host().screen_of(nullptr, true).left)); });
    register_method(cls::System, "getmonitortop", FN { UNUSED; return num(e.to_script(e.host().screen_of(nullptr, true).top)); });
    register_method(cls::System, "getmonitorleftfromguiobject", FN { UNUSED; return num(e.to_script(screen_of(e, a, n, true).left)); });
    register_method(cls::System, "getmonitortopfromguiobject", FN { UNUSED; return num(e.to_script(screen_of(e, a, n, true).top)); });
    register_method(cls::System, "getmonitorwidthfromguiobject", FN { UNUSED; const RECT r = screen_of(e, a, n, true); return num(e.to_script(r.right) - e.to_script(r.left)); });
    register_method(cls::System, "getmonitorheightfromguiobject", FN { UNUSED; const RECT r = screen_of(e, a, n, true); return num(e.to_script(r.bottom) - e.to_script(r.top)); });
    register_method(cls::System, "getmonitorleftfrompoint", FN { UNUSED; return num(e.to_script(monitor_at(e, a, n).left)); });
    register_method(cls::System, "getmonitortopfrompoint", FN { UNUSED; return num(e.to_script(monitor_at(e, a, n).top)); });
    register_method(cls::System, "getmonitorwidthfrompoint", FN { UNUSED; const RECT r = monitor_at(e, a, n); return num(e.to_script(r.right) - e.to_script(r.left)); });
    register_method(cls::System, "getmonitorheightfrompoint", FN { UNUSED; const RECT r = monitor_at(e, a, n); return num(e.to_script(r.bottom) - e.to_script(r.top)); });
    register_method(cls::System, "debugstring", FN { UNUSED; return none(); });
    register_method(cls::System, "getcurrenttrackrating", FN { UNUSED; return num(e.host().track_rating()); });
    register_method(cls::System, "setcurrenttrackrating", FN { UNUSED; e.host().set_track_rating(std::clamp(A(0).to_int(), 0, 5)); return none(); });
    register_method(cls::System, "getvisband", FN {
        UNUSED;
        // As Wasabi: the analyser value * 16 for channel 0; channel 1 reads past Winamp's data (0).
        int spec[76] = {}, scope[75] = {};
        if (A(0).to_int() >= 1 || !e.host().sa_data(spec, scope)) return num(0);
        return num(std::min(255, spec[std::clamp(A(1).to_int(), 0, 74)] * 16));
    });
    register_method(cls::System, "chr", FN { UNUSED; return str(std::wstring(1, wchar_t(A(0).to_int()))); });
    register_method(cls::System, "getbuild", FN { UNUSED; return num(3660); });
    // with the groupdefs the calling script's layout was built with (GuiTree knows those read so far when a static
    // layout's scripts run): iRobot's frame script makes colorwnd's main.cont, not picwnd's later one
    register_method(cls::System, "newgroup", FN {
        UNUSED;
        const Script* s = e.current_script();
        const size_t limit = s && s->group ? s->group->bmp_limit : SIZE_MAX;
        const size_t saved = e.set_build_limit(limit);
        struct Restore { Engine& e; size_t l; ~Restore() { e.set_build_limit(l); } } restore{e, saved};
        // SkinParser::newDynamicGroup makes the Group whether or not a groupdef has that id (then it stays empty):
        // never null. StandardFrame's content="" (Anaheim_Player_01) would show standardframe.m's "group not found".
        const XmlNode* def = e.groupdef(sa(A(0)));
        Ref<Group> g(new Group(&e, cls::Group, nullptr));
        g->groupdef_id = to_lower(sa(A(0)));
        g->tag = "group";
        g->id = sa(A(0)); // as SkinParser::newDynamicGroup: findObject finds it by its groupdef id
        if (def) {
            for (const auto& [k, v] : def->attrs)
                if (k != "id" && k != "xuitag") g->set_param(k, v);
            e.fill_group(*g, *def);
        }
        g->on_init();
        if (!g->w_set) g->w = g->default_w;
        if (!g->h_set) g->h = g->default_h;
        // Held by the creating script's variable until init() attaches it.
        static std::vector<Ref<Group>> pending;
        pending.push_back(g);
        if (pending.size() > 256) pending.erase(pending.begin());
        return obj(g.get());
    });
    register_method(cls::System, "getviewportwidth", FN { UNUSED; const RECT r = e.host().viewport(); return num(e.to_script(r.right) - e.to_script(r.left)); });
    register_method(cls::System, "getviewportheight", FN { UNUSED; const RECT r = e.host().viewport(); return num(e.to_script(r.bottom) - e.to_script(r.top)); });
    register_method(cls::System, "getviewportleft", FN { UNUSED; return num(e.to_script(e.host().viewport().left)); });
    register_method(cls::System, "getviewporttop", FN { UNUSED; return num(e.to_script(e.host().viewport().top)); });
    // Wasabi::Std::getViewport(r, point): the work area of the monitor there (Winamp's tooltip script places its tip
    // with them)
    register_method(cls::System, "getviewportleftfrompoint", FN { UNUSED; return num(e.to_script(viewport_at(e, a, n).left)); });
    register_method(cls::System, "getviewporttopfrompoint", FN { UNUSED; return num(e.to_script(viewport_at(e, a, n).top)); });
    register_method(cls::System, "getviewportwidthfrompoint", FN { UNUSED; const RECT r = viewport_at(e, a, n); return num(e.to_script(r.right) - e.to_script(r.left)); });
    register_method(cls::System, "getviewportheightfrompoint", FN { UNUSED; const RECT r = viewport_at(e, a, n); return num(e.to_script(r.bottom) - e.to_script(r.top)); });
    register_method(cls::System, "getviewportwidthfromguiobject", FN { UNUSED; const RECT r = screen_of(e, a, n, false); return num(e.to_script(r.right) - e.to_script(r.left)); });
    register_method(cls::System, "getviewportheightfromguiobject", FN { UNUSED; const RECT r = screen_of(e, a, n, false); return num(e.to_script(r.bottom) - e.to_script(r.top)); });
    register_method(cls::System, "getviewportleftfromguiobject", FN { UNUSED; return num(e.to_script(screen_of(e, a, n, false).left)); });
    register_method(cls::System, "getviewporttopfromguiobject", FN { UNUSED; return num(e.to_script(screen_of(e, a, n, false).top)); });
    register_method(cls::System, "getmouseposx", FN { UNUSED; return num(e.to_script(e.host().cursor_pos().x)); });
    register_method(cls::System, "getmouseposy", FN { UNUSED; return num(e.to_script(e.host().cursor_pos().y)); });
    // Wasabi's Application.shutdown: the player exits (Quinto_5.4's sleep timer set to "Close application")
    register_method(cls::Application, "shutdown", FN { UNUSED; e.host().action("close", "", nullptr); return none(); });
    register_method(cls::System, "setclipboardtext", FN { UNUSED; e.host().set_clipboard_text(A(0).type == VType::String ? A(0).s : A(0).to_string()); return none(); });
    register_method(cls::System, "navigateurl", FN { UNUSED; e.host().navigate_url(A(0).s); return none(); });
    // As Winamp (SystemObject::vcpu_playFile): a URL plays as given; a relative path is a file of the skin (a
    // leading "skins/<skin name>/" dropped), played only when it's there. Winamp ignores absolute paths; we play
    // them (T800's memory buttons store the playing file's path). We also drop "skins/<other name>/" when the rest
    // is in the skin (1_Giant_Leap.wal asks for "skins/1 Giant Leap/My_Culture.mp3", its folder name as released).
    // System.enqueueFile (SystemObject::vcpu_enqueueFile): the same paths, added to the playlist (Clock V2.76's alarm
    // plays its ringtone, then enqueues it three times). A relative path Winamp enqueues even when the skin lacks
    // it (an entry that doesn't play); we add only one that's there.
    static const auto play_or_enqueue = [](Engine& e, const std::wstring& f, bool enqueue) {
        if (f.empty()) return;
        if (f.find(L"://") != std::wstring::npos || (f.size() > 1 && f[1] == L':') || f[0] == L'\\' || f[0] == L'/') {
            enqueue ? e.host().pledit_enqueue(f) : e.host().play_file(f);
            return;
        }
        std::string rel = normalize_path(narrow(f));
        const std::string prefix = normalize_path("skins/" + narrow(e.skin().file_name())) + "/";
        if (rel.rfind(prefix, 0) == 0) rel.erase(0, prefix.size());
        const auto* d = e.skin().file(rel);
        if (!d && rel.rfind("skins/", 0) == 0)
            if (const size_t slash = rel.find('/', 6); slash != std::string::npos)
                if ((d = e.skin().file(rel.substr(slash + 1)))) rel.erase(0, slash + 1);
        if (d) enqueue ? e.host().enqueue_skin_file(rel, *d) : e.host().play_skin_file(rel, *d);
    };
    register_method(cls::System, "playfile", FN {
        UNUSED;
        play_or_enqueue(e, A(0).type == VType::String ? A(0).s : A(0).to_string(), false);
        return none();
    });
    register_method(cls::System, "enqueuefile", FN {
        UNUSED;
        play_or_enqueue(e, A(0).type == VType::String ? A(0).s : A(0).to_string(), true);
        return none();
    });
    register_method(cls::System, "isminimized", FN { UNUSED; return num(e.host().is_minimized() ? 1 : 0); });
    register_method(cls::System, "isvideo", FN { UNUSED; return num(0); });
    register_method(cls::System, "isvideofullscreen", FN { UNUSED; return num(0); });
    register_method(cls::System, "isappactive", FN { UNUSED; return num(e.host().is_app_active() ? 1 : 0); });
    register_method(cls::System, "isdesktopalphaavailable", FN { UNUSED; return num(1); });
    register_method(cls::System, "istransparencyavailable", FN { UNUSED; return num(1); });
    register_method(cls::System, "iskeydown", FN { UNUSED; return num((GetAsyncKeyState(A(0).to_int()) & 0x8000) ? 1 : 0); });
    register_noop(cls::System, "getcurappleft", FN { UNUSED; e.note_noop(self, "getcurappleft"); return num(0); });
    register_noop(cls::System, "getcurapptop", FN { UNUSED; e.note_noop(self, "getcurapptop"); return num(0); });
    register_noop(cls::System, "getcurappwidth", FN { UNUSED; e.note_noop(self, "getcurappwidth"); return num(0); });
    register_noop(cls::System, "getcurappheight", FN { UNUSED; e.note_noop(self, "getcurappheight"); return num(0); });

    // Player
    // As Winamp (gen_ff Core::getPosition/getLength): -1 while stopped (Dynamic's seek bar computes
    // 255 * getPosition() / getPlayItemLength() and shows full).
    register_method(cls::System, "getplayitemlength", FN { UNUSED; return num(e.host().play_status() == 0 ? -1 : e.host().length_ms()); });
    // As Winamp, also while stopped: the current entry (the focused track), empty with an empty playlist.
    register_method(cls::System, "getdecodername", FN { UNUSED; return str(e.host().decoder_name(A(0).s)); });
    register_method(cls::System, "getplayitemstring", FN { UNUSED; return str(e.host().play_item_string()); });
    register_method(cls::System, "getplayitemdisplaytitle", FN { UNUSED; return str(e.host().title()); });
    register_method(cls::System, "getplayitemmetadatastring", FN { UNUSED; return str(e.host().metadata(A(0).s)); });
    register_method(cls::System, "getmetadatastring", FN { UNUSED; return str(e.host().metadata(A(1).s)); });
    register_method(cls::System, "getsonginfotext", FN { UNUSED; return str(e.info_pending() ? std::wstring() : e.host().song_info()); });
    register_method(cls::System, "getsonginfotexttranslated", FN { UNUSED; return str(e.info_pending() ? std::wstring() : e.host().song_info()); });
    register_method(cls::System, "getposition", FN { UNUSED; return num(e.host().play_status() == 0 ? -1 : e.host().position_ms()); });
    register_method(cls::System, "seekto", FN { UNUSED; e.seek(A(0).to_int()); return none(); });
    register_method(cls::System, "getstatus", FN { UNUSED; return num(e.host().play_status()); });
    register_method(cls::System, "getvolume", FN { UNUSED; return num(e.host().volume()); });
    register_method(cls::System, "setvolume", FN { UNUSED; e.host().set_volume(std::clamp(A(0).to_int(), 0, 255)); e.song_text_shown(); return none(); });
    register_method(cls::System, "getbalance", FN { UNUSED; return num(e.host().balance()); });
    register_method(cls::System, "setbalance", FN { UNUSED; e.host().set_balance(std::clamp(A(0).to_int(), -127, 127)); e.song_text_shown(); return none(); });
    register_method(cls::System, "getleftvumeter", FN { UNUSED; return num(e.host().vu_meter(false)); });
    register_method(cls::System, "getrightvumeter", FN { UNUSED; return num(e.host().vu_meter(true)); });
    register_method(cls::System, "play", FN { UNUSED; e.host().action("play", "", nullptr); return none(); });
    // Winamp3's Core (a script's static Core variable): in Winamp 5 gen_ff's wa2core, every core the main player
    // (core_create gives 0). setVolume sets its volume (TRICK_VOLUME off), getStatus is the player's (1, -1, 0), and
    // playFile only presses Play: core_setNextFile and core_registerSequencer do nothing, so the file isn't played
    // (Official_Mad_Magazine_Skin's sound effects, its option on, press Play while stopped).
    register_method(cls::Core, "setvolume", FN { UNUSED; e.host().set_volume(std::clamp(A(0).to_int(), 0, 255)); e.song_text_shown(); return none(); });
    register_method(cls::Core, "getstatus", FN { UNUSED; return num(e.host().play_status()); });
    register_method(cls::Core, "playfile", FN { UNUSED; e.host().action("play", "", nullptr); return none(); });
    register_method(cls::System, "stop", FN { UNUSED; e.host().action("stop", "", nullptr); return none(); });
    // gen_ff's wa2.clearPlaylist: the playlist the playlist editor shows (Quinto_5.4's bookmarks: clear, enqueue, play)
    register_method(cls::System, "clearplaylist", FN { UNUSED; e.host().clear_playlist(); return none(); });
    register_method(cls::System, "pause", FN { UNUSED; e.host().action("pause", "", nullptr); return none(); });
    register_method(cls::System, "next", FN { UNUSED; e.host().action("next", "", nullptr); return none(); });
    register_method(cls::System, "previous", FN { UNUSED; e.host().action("prev", "", nullptr); return none(); });
    // triggerAction(guiobj, action, param): the action as a button in guiobj's layout would run it (SystemObject::
    // vcpu_triggerAction: Layout::runAction / the action services); an object outside any layout runs nothing.
    register_method(cls::System, "triggeraction", FN {
        UNUSED;
        auto* g = dynamic_cast<GuiObject*>(A(0).obj());
        Layout* l = g ? g->layout() : nullptr;
        if (g && !l) return none();
        e.host().action(sa(A(1)), sa(A(2)), l);
        return none();
    });
    register_method(cls::System, "eject", FN { UNUSED; e.host().action("eject", "", nullptr); return none(); });
    register_method(cls::System, "getplaylistindex", FN { UNUSED; return num(e.host().playlist_index()); });
    register_method(cls::System, "getplaylistlength", FN { UNUSED; return num(e.host().playlist_length()); });
    // As Wasabi: the band clamped to 0..9.
    register_method(cls::System, "geteqband", FN { UNUSED; return num(e.host().eq_band(std::clamp(A(0).to_int(), 0, 9))); });
    register_method(cls::System, "seteqband", FN { UNUSED; e.script_set_eq_band(A(0).to_int(), A(1).to_int()); return none(); });
    register_method(cls::System, "geteqpreamp", FN { UNUSED; return num(e.script_eq_preamp()); });
    register_method(cls::System, "seteqpreamp", FN { UNUSED; e.script_set_eq_preamp(A(0).to_int()); return none(); });
    register_method(cls::System, "geteq", FN { UNUSED; return num(e.host().eq_enabled() ? 1 : 0); });
    register_method(cls::System, "seteq", FN { UNUSED; e.host().set_eq_enabled(A(0).to_bool()); return none(); });

    // Settings
    register_method(cls::System, "getprivatestring", FN { UNUSED; return str(e.host().get_private(A(0).s, A(1).s, A(2).s)); });
    register_method(cls::System, "setprivatestring", FN { UNUSED; e.host().set_private(A(0).s, A(1).s, A(2).s); return none(); });
    register_method(cls::System, "getprivateint", FN {
        UNUSED;
        const std::wstring v = e.host().get_private(A(0).s, A(1).s, std::to_wstring(A(2).to_int()));
        return num(int(wcstol(v.c_str(), nullptr, 10)));
    });
    register_method(cls::System, "setprivateint", FN { UNUSED; e.host().set_private(A(0).s, A(1).s, std::to_wstring(A(2).to_int())); return none(); });
    register_method(cls::System, "getpublicstring", FN { UNUSED; return str(e.host().get_private(L"public", A(0).s, A(1).s)); });
    register_method(cls::System, "setpublicstring", FN { UNUSED; e.host().set_private(L"public", A(0).s, A(1).s); return none(); });
    register_method(cls::System, "getpublicint", FN {
        UNUSED;
        const std::wstring v = e.host().get_private(L"public", A(0).s, std::to_wstring(A(1).to_int()));
        return num(int(wcstol(v.c_str(), nullptr, 10)));
    });
    register_method(cls::System, "setpublicint", FN { UNUSED; e.host().set_private(L"public", A(0).s, std::to_wstring(A(1).to_int())); return none(); });
    register_method(cls::System, "windowmenu", FN { UNUSED; e.host().action("menu", "", nullptr); return none(); });
    register_method(cls::System, "systemmenu", FN { UNUSED; e.host().action("menu", "", nullptr); return none(); });
    register_method(cls::System, "restoreapplication", FN { UNUSED; e.host().restore_application(); return none(); });
    register_method(cls::System, "activateapplication", FN { UNUSED; e.host().activate_application(); return none(); });
    register_method(cls::System, "minimizeapplication", FN { UNUSED; e.host().minimize_application(); return none(); });
    register_method(cls::System, "switchskin", FN { UNUSED; e.host().switch_skin_named(A(0).s); return none(); });
}

void register_object() {
    register_method(cls::Object, "getclassname", FN { UNUSED; return str(widen(self.class_name())); });
    register_method(cls::Object, "getid", FN { UNUSED; return str(self.script_id()); });

    // GuiObject
    register_method(cls::GuiObject, "show", FN { UNUSED; gui(self).set_visible(true); return none(); });
    // BaseWnd::endModal: the return value and the quit flag of a runModal loop; we run none (runModal not supported),
    // so it has nothing to end. wasabi_player_skin's popup items call it, in Winamp 3's skinned menus (Winamp 5
    // builds none: WASABI_WANT_FF_POPUP)
    register_method(cls::GuiObject, "endmodal", FN { UNUSED; return none(); });
    register_method(cls::GuiObject, "hide", FN { UNUSED; gui(self).set_visible(false); return none(); });
    // Winamp answers for the object's window: hidden while its layout's window is closed.
    register_method(cls::GuiObject, "isvisible", FN {
        UNUSED;
        const Layout* l = gui(self).layout();
        return num(gui(self).is_visible() && (!l || l->shown) ? 1 : 0);
    });
    register_method(cls::GuiObject, "getleft", FN { UNUSED; return num(e.unplaced(gui(self)) ? 0 : layout_left(gui(self))); });
    register_method(cls::GuiObject, "gettop", FN { UNUSED; return num(e.unplaced(gui(self)) ? 0 : layout_top(gui(self))); });
    {
        // Wasabi's Menu (xuimenuso.cpp)
        static const auto menu_of = [](ScriptObject& self) { return dynamic_cast<Menu*>(&self); };
        register_method(cls::Menu, "getmenu", FN { UNUSED; auto* m = menu_of(self); return str(m ? widen(m->menu) : L""); });
        register_method(cls::Menu, "setmenu", FN { UNUSED; gui(self).set_param("menu", sa(A(0))); return none(); });
        register_method(cls::Menu, "getmenugroup", FN { UNUSED; auto* m = menu_of(self); return str(m ? widen(m->menugroup) : L""); });
        register_method(cls::Menu, "setmenugroup", FN { UNUSED; gui(self).set_param("menugroup", sa(A(0))); return none(); });
        register_method(cls::Menu, "setnormalid", FN { UNUSED; gui(self).set_param("normal", sa(A(0))); return none(); });
        register_method(cls::Menu, "sethoverid", FN { UNUSED; gui(self).set_param("hover", sa(A(0))); return none(); });
        register_method(cls::Menu, "setdownid", FN { UNUSED; gui(self).set_param("down", sa(A(0))); return none(); });
        register_method(cls::Menu, "spawnmenu", FN { UNUSED; if (auto* m = menu_of(self)) m->spawn(); return none(); });
        register_method(cls::Menu, "cancelmenu", FN { UNUSED; auto* m = menu_of(self); if (m && m->spawned()) e.host().close_menu(); return none(); });
        register_method(cls::Menu, "nextmenu", FN { UNUSED; auto* m = menu_of(self); if (m && m->spawned()) e.host().menu_step(1); return none(); });
        register_method(cls::Menu, "previousmenu", FN { UNUSED; auto* m = menu_of(self); if (m && m->spawned()) e.host().menu_step(-1); return none(); });
    }
    {
        register_method(cls::ComponentBucket, "getmaxwidth", FN {
            UNUSED;
            auto* b = dynamic_cast<ComponentBucket*>(&self);
            return num(!b ? 0 : b->is_vertical() ? b->width() : b->max_extent());
        });
        register_method(cls::ComponentBucket, "getmaxheight", FN {
            UNUSED;
            auto* b = dynamic_cast<ComponentBucket*>(&self);
            return num(!b ? 0 : b->is_vertical() ? b->max_extent() : b->height());
        });
        register_method(cls::ComponentBucket, "getscroll", FN { UNUSED; auto* b = dynamic_cast<ComponentBucket*>(&self); return num(b ? b->scroll() : 0); });
        register_method(cls::ComponentBucket, "setscroll", FN {
            UNUSED;
            if (auto* b = dynamic_cast<ComponentBucket*>(&self)) b->set_scroll(A(0).to_int());
            return none();
        });
        register_method(cls::ComponentBucket, "getnumchildren", FN { UNUSED; auto* b = dynamic_cast<ComponentBucket*>(&self); return num(b ? b->child_count() : 0); });
        register_method(cls::ComponentBucket, "enumchildren", FN {
            UNUSED;
            auto* b = dynamic_cast<ComponentBucket*>(&self);
            return obj(b ? b->child_group(A(0).to_int()) : nullptr);
        });
    }
    // While its group's scripts start (unplaced): its own size, w=/h= as given (absolute) or its image's, not its
    // place (Bingo!_Red_Chilli_Bijli's volume knob script sizes its path from the knob's width and height there and
    // places it as Winamp shows it; relative sizes still 0).
    register_method(cls::GuiObject, "getwidth", FN {
        UNUSED;
        const GuiObject& g = gui(self);
        if (!e.unplaced(g)) return num(g.width());
        return num(g.w_set ? (g.rw == 0 ? g.w : 0) : g.auto_width());
    });
    register_method(cls::GuiObject, "getheight", FN {
        UNUSED;
        const GuiObject& g = gui(self);
        if (!e.unplaced(g)) return num(g.height());
        return num(g.h_set ? (g.rh == 0 ? g.h : 0) : g.auto_height());
    });
    // A window's layout: where its window is (Wasabi's Layout::resize / move store their place as the gui position;
    // Ebonite_2_1's notifier, resized to its getGuiX() while shown, would jump to the XML's 0 and slide in from there)
    static constexpr auto window_layout = [](GuiObject& g) -> Layout* {
        if (g.class_id() != cls::Layout) return nullptr;
        auto* l = static_cast<Layout*>(&g);
        return l->container ? l : nullptr;
    };
    register_method(cls::GuiObject, "getguix", FN {
        UNUSED;
        if (Layout* l = window_layout(gui(self))) return num(e.to_script(l->screen_x));
        return num(gui(self).x);
    });
    register_method(cls::GuiObject, "getguiy", FN {
        UNUSED;
        if (Layout* l = window_layout(gui(self))) return num(e.to_script(l->screen_y));
        return num(gui(self).y);
    });
    register_method(cls::GuiObject, "getguiw", FN { UNUSED; return num(gui(self).w); });
    register_method(cls::GuiObject, "getguih", FN { UNUSED; return num(gui(self).h); });
    register_method(cls::GuiObject, "getguirelatx", FN { UNUSED; return num(gui(self).rx); });
    register_method(cls::GuiObject, "getguirelaty", FN { UNUSED; return num(gui(self).ry); });
    register_method(cls::GuiObject, "getguirelatw", FN { UNUSED; return num(gui(self).rw); });
    register_method(cls::GuiObject, "getguirelath", FN { UNUSED; return num(gui(self).rh); });
    register_method(cls::GuiObject, "resize", FN {
        UNUSED;
        GuiObject& g = gui(self);
        if (g.class_id() == cls::Layout) {
            auto& l = static_cast<Layout&>(g);
            l.screen_x = e.from_script(A(0).to_int());
            l.screen_y = e.from_script(A(1).to_int());
            l.placed_by_script = true;
            l.moved_by_script = true;
            // BaseWnd::resize: a shown window held to the layout's limits only with min/max enforcers (Ebonite's frame
            // resizing Album Art, minimum 300x300, to 258x258); a hidden one shows within them (Moon_Groove's
            // shade, resized to 0x23 while hidden: 210, its minimum, in Winamp), not its maximum (NonStep's bar, maximum_w
            // 1280, resized to the screen's width before it shows: 1920 in Winamp)
            if (!l.shown && !l.has_size_enforcers()) {
                int nw = A(2).to_int(), nh = A(3).to_int();
                if (l.min_w > 0) nw = std::max(nw, l.min_w);
                if (l.min_h > 0) nh = std::max(nh, l.min_h);
                l.set_size(nw, nh, false);
            } else {
                l.set_size(A(2).to_int(), A(3).to_int(), l.has_size_enforcers());
            }
            if (l.shown) l.sized_by_script = true;
            e.layout_changed(&l);
        } else if (e.unplaced(g)) {
            // not inited yet (its group's scripts starting): Wasabi's resize moves only the window
            // (GuiObject_ScriptMethods::resize keeps gui_x/y/w/h), and the placement after init goes by the XML
            // geometry (X-Slant's artifact-center.maki: the frame resized to its own 0x0 size there)
            g.fire("onresize", {A(0), A(1), A(2), A(3)});
        } else {
            g.resize(A(0).to_int(), A(1).to_int(), A(2).to_int(), A(3).to_int());
        }
        return none();
    });
    register_method(cls::GuiObject, "setmover", FN {
        UNUSED;
        gui(self).move = A(0).to_int() != 0;
        gui(self).no_move = !gui(self).move;
        return none();
    });
    register_method(cls::GuiObject, "getmover", FN { UNUSED; return num(gui(self).is_mover() ? 1 : 0); });
    register_method(cls::GuiObject, "setxmlparam", FN {
        UNUSED;
        GuiObject& g = gui(self);
        const std::string pn = to_lower(sa(A(0)));
        if (g.class_id() == cls::Layout && (pn == "x" || pn == "y" || pn == "w" || pn == "h")) {
            // As Wasabi's guiobject_setGuiPosition on a root window: the window moves / resizes on screen.
            auto& l = static_cast<Layout&>(g);
            const int v = A(1).to_int();
            // Not opened yet: Wasabi's window exists since its init, at its saved place and size, and is moved from
            // there; it opens where the script put it (Winamp_Modern's search results under its playlist's search box)
            if ((pn == "x" || pn == "y") && !l.shown && !l.shown_once && !l.placed_by_script) {
                if (!l.placed_at_load && !l.placed_by_switch) e.host().initial_place(l);
                if (int sw = 0, sh = 0; e.host().saved_size(l, sw, sh)) {
                    l.clamp_size(sw, sh, true);
                    l.set_size(sw, sh);
                    l.sized_by_script = true; // still saved
                }
                l.placed_by_script = true;
            }
            if (pn == "x" || pn == "y") l.moved_by_script = true;
            if (pn == "x") l.screen_x = e.from_script(v);
            else if (pn == "y") l.screen_y = e.from_script(v);
            else {
                l.set_size(pn == "w" ? v : l.width(), pn == "h" ? v : l.height());
                if (l.shown) l.sized_by_script = true;
                l.set_param(pn, sa(A(1))); // recorded (getXmlParam) after: set_size skips a size it already has
            }
            // x and y recorded too (XmlObjectI::setXmlParam keeps the last value): Cell's notifier slides to its
            // getXmlParam("x"/"y"), the place it set, not the XML's
            if (pn == "x" || pn == "y") l.record_param(pn, sa(A(1)));
            e.layout_changed(&l);
            return none();
        }
        const bool was = g.visible;
        g.set_param(sa(A(0)), sa(A(1)));
        if (pn == "visible" && g.visible != was && g.alive()) {
            // GuiObjectI::setXmlParam: visible= on an object past its init is setVisible (onSetVisible for it and
            // its shown children: Sony_Media_Tower's drawer shows its colour themes list, which scrolls to the current)
            const bool now = g.visible;
            g.visible = was;
            g.set_visible(now);
        }
        return none();
    });
    register_method(cls::GuiObject, "getxmlparam", FN { UNUSED; return str(widen(gui(self).get_param(sa(A(0))))); });
    register_method(cls::GuiObject, "settargetx", FN { UNUSED; auto& t = gui(self).target; t.x1 = A(0).to_int(); t.has_x = true; return none(); });
    register_method(cls::GuiObject, "settargety", FN { UNUSED; auto& t = gui(self).target; t.y1 = A(0).to_int(); t.has_y = true; return none(); });
    register_method(cls::GuiObject, "settargetw", FN { UNUSED; auto& t = gui(self).target; t.w1 = A(0).to_int(); t.has_w = true; return none(); });
    register_method(cls::GuiObject, "settargeth", FN { UNUSED; auto& t = gui(self).target; t.h1 = A(0).to_int(); t.has_h = true; return none(); });
    register_method(cls::GuiObject, "settargeta", FN { UNUSED; auto& t = gui(self).target; t.a1 = std::clamp(A(0).to_int(), 0, 255); t.has_a = true; return none(); });
    register_method(cls::GuiObject, "settargetspeed", FN { UNUSED; gui(self).target.speed = int(A(0).to_double() * 4.0); return none(); });
    register_method(cls::GuiObject, "gototarget", FN {
        UNUSED;
        GuiObject& g = gui(self);
        if (g.class_id() == cls::Layout) {
            auto& l = static_cast<Layout&>(g);
            // layouts animate their screen position
            g.goto_target();
            g.target.x0 = e.to_script(l.screen_x);
            g.target.y0 = e.to_script(l.screen_y);
            if (!g.target.has_x) g.target.x1 = g.target.x0;
            if (!g.target.has_y) g.target.y1 = g.target.y0;
            const auto& t = g.target;
            if (t.x1 != t.x0 || t.y1 != t.y0 || t.w1 != t.w0 || t.h1 != t.h0) e.host().before_redock(l, true);
        } else {
            g.goto_target();
        }
        return none();
    });
    register_method(cls::GuiObject, "canceltarget", FN {
        UNUSED;
        gui(self).cancel_target();
        if (gui(self).class_id() == cls::Layout) e.host().redock(static_cast<Layout&>(gui(self)), true);
        return none();
    });
    register_method(cls::GuiObject, "reversetarget", FN { UNUSED; gui(self).target.reverse = A(0).to_int() != 0; return none(); });
    register_method(cls::GuiObject, "isgoingtotarget", FN { UNUSED; return num(gui(self).target.active ? 1 : 0); });
    register_method(cls::GuiObject, "setalpha", FN {
        UNUSED;
        // both alphas (BaseWnd::setAlpha(a): inactive -1, the same)
        gui(self).alpha = gui(self).inactive_alpha = std::clamp(A(0).to_int(), 0, 255);
        gui(self).invalidate();
        if (gui(self).class_id() == cls::Layout) e.layout_changed(static_cast<Layout*>(&gui(self)));
        return none();
    });
    // GuiObjectI::guiobject_getAlpha: a layout's alpha, any other object's painting alpha (active or inactive)
    register_method(cls::GuiObject, "getalpha", FN {
        UNUSED;
        return num(gui(self).class_id() == cls::Layout ? gui(self).alpha : gui(self).painting_alpha());
    });
    register_method(cls::GuiObject, "setactivealpha", FN {
        UNUSED;
        gui(self).alpha = std::clamp(A(0).to_int(), 0, 255);
        gui(self).invalidate();
        return none();
    });
    register_method(cls::GuiObject, "getactivealpha", FN { UNUSED; return num(gui(self).alpha); });
    register_method(cls::GuiObject, "setinactivealpha", FN {
        UNUSED;
        gui(self).inactive_alpha = std::clamp(A(0).to_int(), 0, 255);
        gui(self).invalidate();
        return none();
    });
    register_method(cls::GuiObject, "getinactivealpha", FN { UNUSED; return num(gui(self).inactive_alpha); });
    register_method(cls::GuiObject, "setenabled", FN { UNUSED; gui(self).set_enabled(A(0).to_bool()); return none(); });
    register_method(cls::GuiObject, "getenabled", FN { UNUSED; return num(gui(self).is_enabled() ? 1 : 0); });
    register_method(cls::GuiObject, "settooltip", FN { UNUSED; gui(self).tooltip = A(0).s; return none(); });
    register_method(cls::GuiObject, "findobject", FN {
        UNUSED;
        // BaseWnd::findWindowChain: the object itself, its children and their descendants, then the same from
        // each parent up to the layout (iPhone theme's EQ drawer script finds the EQ button in a sibling group)
        GuiObject& g = gui(self);
        const std::string id = sa(A(0));
        // RootWndFinder matches no window for an empty id (Flashing_Jukebox's titlebar.maki, given no param, looks
        // up "" three times and sets x/w on what it finds: in Winamp nothing; here it was the id-less frame group)
        if (id.empty()) return obj(nullptr);
        GuiObject* r = nullptr;
        for (GuiObject* p = &g; !r && p; p = p->parent()) r = iequals(p->id, id) ? p : find_in(*p, id);
        if (r && e.not_created_yet(*r)) r = nullptr; // Wasabi hasn't made it yet (Engine::init_group)
        return obj(r);
    });
    register_noop(cls::GuiObject, "findobjectxy", FN { UNUSED; e.note_noop(self, "findobjectxy"); return Value::null_object(); });
    register_method(cls::GuiObject, "getparent", FN { UNUSED; return obj(gui(self).parent()); });
    register_method(cls::GuiObject, "getparentlayout", FN { UNUSED; return obj(gui(self).layout()); });
    register_method(cls::GuiObject, "gettopparent", FN { UNUSED; return obj(gui(self).layout()); });
    register_method(cls::GuiObject, "clienttoscreenx", FN { UNUSED; Layout* l = gui(self).layout(); return num(int(std::lround(A(0).to_int() * e.scale(l))) + (l ? e.to_script(l->screen_x) : 0)); });
    register_method(cls::GuiObject, "clienttoscreeny", FN { UNUSED; Layout* l = gui(self).layout(); return num(int(std::lround(A(0).to_int() * e.scale(l))) + (l ? e.to_script(l->screen_y) : 0)); });
    register_method(cls::GuiObject, "screentoclientx", FN { UNUSED; Layout* l = gui(self).layout(); return num(int(std::floor((A(0).to_int() - (l ? e.to_script(l->screen_x) : 0)) / e.scale(l)))); });
    register_method(cls::GuiObject, "screentoclienty", FN { UNUSED; Layout* l = gui(self).layout(); return num(int(std::floor((A(0).to_int() - (l ? e.to_script(l->screen_y) : 0)) / e.scale(l)))); });
    register_method(cls::GuiObject, "clienttoscreenw", FN { UNUSED; return num(int(std::lround(A(0).to_int() * e.scale(gui(self).layout())))); });
    register_method(cls::GuiObject, "clienttoscreenh", FN { UNUSED; return num(int(std::lround(A(0).to_int() * e.scale(gui(self).layout())))); });
    register_method(cls::GuiObject, "getautowidth", FN { UNUSED; return num(gui(self).auto_width()); });
    register_method(cls::GuiObject, "getautoheight", FN { UNUSED; return num(gui(self).auto_height()); });
    // BaseWnd::isActive: its window (an object's: its layout's) the active one
    register_method(cls::GuiObject, "isactive", FN {
        UNUSED;
        const Layout* l = gui(self).class_id() == cls::Layout ? static_cast<const Layout*>(&gui(self)) : gui(self).layout();
        return num(l && l->shown && e.host().layout_active(*l) ? 1 : 0);
    });
    // a layout's: its window activated and raised (Ebonite's standardframe.m: its frame, then the window in it, so the
    // window stays right above its frame); an object's: ours has no keyboard focus to give
    register_method(cls::Layout, "setfocus", FN {
        UNUSED;
        if (gui(self).class_id() == cls::Layout && static_cast<Layout&>(gui(self)).shown)
            e.host().focus_layout(static_cast<Layout&>(gui(self)));
        return none();
    });
    register_noop(cls::GuiObject, "setfocus", FN {
        UNUSED;
        e.note_noop(self, "setfocus");
        return none();
    });
    // GuiObject.isMouseOver(x, y): the object is the one at the point (rootWndFromPoint), whatever the cursor (the
    // mouse events' coordinates, Core-X5's hoverglow.maki onLeftButtonUp)
    register_method(cls::GuiObject, "ismouseover", FN {
        UNUSED;
        GuiObject& g = gui(self);
        Layout* l = g.layout();
        return num(l && g.is_visible() && l->hit_child(POINT{A(0).to_int(), A(1).to_int()}) == &g ? 1 : 0);
    });
    // GuiObject::isMouseOverRect: the cursor in the object's window rect on screen, its right and bottom edges included
    register_method(cls::GuiObject, "ismouseoverrect", FN {
        UNUSED;
        Layout* l = gui(self).layout();
        const double f = e.host().dpi_scale() * e.scale(l); // the window's pixels per layout pixel
        const RECT& r = gui(self).rect();
        const int ox = l ? l->screen_x : 0, oy = l ? l->screen_y : 0;
        const POINT c = e.host().cursor_pos();
        const int left = ox + int(std::lround(r.left * f)), right = ox + int(std::lround(r.right * f));
        const int top = oy + int(std::lround(r.top * f)), bottom = oy + int(std::lround(r.bottom * f));
        return num(c.x >= left && c.x <= right && c.y >= top && c.y <= bottom ? 1 : 0);
    });
    register_noop(cls::GuiObject, "getinterface", FN { UNUSED; e.note_noop(self, "getinterface"); return Value::null_object(); });
    register_method(cls::GuiObject, "sendaction", FN {
        UNUSED;
        return num(e.send_action(gui(self), narrow(A(0).to_string()), narrow(A(1).to_string()), A(2).to_int(), A(3).to_int(),
                                 A(4).to_int(), A(5).to_int(), nullptr));
    });
    register_method(cls::GuiObject, "bringtofront", FN {
        UNUSED;
        GuiObject& g = gui(self);
        if (Group* p = g.parent()) {
            auto& c = p->children;
            auto it = std::find_if(c.begin(), c.end(), [&](const Ref<GuiObject>& r) { return r.get() == &g; });
            if (it != c.end()) std::rotate(it, it + 1, c.end());
            g.invalidate();
        }
        return none();
    });
    register_method(cls::GuiObject, "bringtoback", FN {
        UNUSED;
        GuiObject& g = gui(self);
        if (Group* p = g.parent()) {
            auto& c = p->children;
            auto it = std::find_if(c.begin(), c.end(), [&](const Ref<GuiObject>& r) { return r.get() == &g; });
            if (it != c.end()) std::rotate(c.begin(), it, it + 1);
            g.invalidate();
        }
        return none();
    });
    // bringAbove(o) / bringBelow(o): Wasabi's bringVirtualAbove / bringVirtualBelow, changeChildZorder(w, pos) with pos
    // o's index in the parent's list (from the back, searchItem) or that + 1, while changeChildZorder counts its
    // position from the front: w goes to list index size - pos - 1 among the others, not next to o. o not a
    // sibling: nothing. Below the frontmost object (index size, past the end) Wasabi drops w from the list (no
    // longer drawn or clicked); ours leaves the order as it is. Wurlitzer_v2's slideshow cross-fade.
    register_method(cls::GuiObject, "bringabove", FN {
        UNUSED;
        zorder_near(gui(self), dynamic_cast<GuiObject*>(A(0).obj()), 0);
        return none();
    });
    register_method(cls::GuiObject, "bringbelow", FN {
        UNUSED;
        zorder_near(gui(self), dynamic_cast<GuiObject*>(A(0).obj()), 1);
        return none();
    });
    register_method(cls::GuiObject, "init", FN {
        UNUSED;
        // GuiObject.init(parent group): attaches a newGroup() result or a NEW'd GUI object.
        GuiObject& g = gui(self);
        auto* parent = dynamic_cast<Group*>(A(0).obj());
        auto* grp = dynamic_cast<Group*>(&g);
        if (!parent || g.parent()) return none();
        // reparent
        struct Access : GuiObject {
            static void set_parent(GuiObject& o, Group* p) { static_cast<Access&>(o).m_parent = p; }
        };
        Access::set_parent(g, parent);
        g.script_attached = true;
        parent->children.emplace_back(&g);
        if (grp) e.run_actuators(*grp); // ObjectActuator::onInit: sendparams reaching beyond the group
        g.update_rect(parent->rect());
        if (grp) e.start_scripts(*grp);
        g.invalidate();
        return none();
    });

    // Group
    // XuiStatus::callme -> StatusBar::fakeButtonPush: the command button named so (no case), else nothing (Winamp
    // registers no "{system}" command, which the frame scripts' system menu button asks for)
    register_method(cls::LayoutStatus, "callme", FN { UNUSED; e.host().status_command(static_cast<GuiObject&>(self), A(0).s); return none(); });
    register_method(cls::Group, "getobject", FN {
        UNUSED;
        auto& g = static_cast<Group&>(self);
        GuiObject* o = g.get_object(sa(A(0)));
        if (!o) o = g.find_object(sa(A(0)));
        if (o && e.not_created_yet(*o)) o = nullptr; // Wasabi hasn't made it yet (Engine::init_group)
        return obj(o);
    });
    register_method(cls::Group, "getnumobjects", FN { UNUSED; return num(int(static_cast<Group&>(self).children.size())); });
    register_method(cls::Group, "enumobject", FN {
        UNUSED;
        auto& c = static_cast<Group&>(self).children;
        const int i = A(0).to_int();
        return obj(i >= 0 && i < int(c.size()) ? c[i].get() : nullptr);
    });
    register_method(cls::Group, "islayout", FN { UNUSED; return num(self.class_id() == cls::Layout ? 1 : 0); });
    register_method(cls::Group, "getmouseposx", FN {
        UNUSED;
        Layout* l = gui(self).layout();
        const double f = e.host().dpi_scale() * e.scale(l); // the window's pixels per layout pixel
        return num(int(std::floor((e.host().cursor_pos().x - (l ? l->screen_x : 0)) / f)) - gui(self).rect().left);
    });
    register_method(cls::Group, "getmouseposy", FN {
        UNUSED;
        Layout* l = gui(self).layout();
        const double f = e.host().dpi_scale() * e.scale(l);
        return num(int(std::floor((e.host().cursor_pos().y - (l ? l->screen_y : 0)) / f)) - gui(self).rect().top);
    });

    // Layout
    register_method(cls::Layout, "setdesktopalpha", FN {
        UNUSED;
        auto& l = static_cast<Layout&>(self);
        l.desktop_alpha = A(0).to_bool();
        l.invalidate();
        return none();
    });
    register_method(cls::Layout, "getdesktopalpha", FN { UNUSED; return num(static_cast<Layout&>(self).desktop_alpha_on() ? 1 : 0); });
    register_method(cls::Layout, "getcontainer", FN { UNUSED; return obj(static_cast<Layout&>(self).container); });
    register_method(cls::Layout, "getleft", FN { UNUSED; return num(e.to_script(static_cast<Layout&>(self).screen_x)); });
    register_method(cls::Layout, "gettop", FN { UNUSED; return num(e.to_script(static_cast<Layout&>(self).screen_y)); });
    register_method(cls::Layout, "show", FN {
        UNUSED;
        auto& l = static_cast<Layout&>(self);
        if (l.container) {
            if (l.container->current != &l) l.container->switch_to(&l);
            if (!l.container->visible) l.container->show();
        }
        return none();
    });
    register_method(cls::Layout, "hide", FN {
        UNUSED;
        auto& l = static_cast<Layout&>(self);
        if (l.container && l.container->current == &l) l.container->hide();
        return none();
    });
    register_method(cls::Layout, "isvisible", FN { UNUSED; return num(static_cast<Layout&>(self).shown ? 1 : 0); });
    // Layout::script_vcpu_isLayoutAnimationSafe: the window fully opaque (its AlphaMgr alpha 255): Winamp_Modern
    // animates its video/vis drawer only then
    register_method(cls::Layout, "islayoutanimationsafe", FN { UNUSED; return Value::of_bool(e.opacity(&static_cast<Layout&>(self)) == 255); });
    register_method(cls::Layout, "getscale", FN { UNUSED; return Value::of_double(e.scale(&static_cast<Layout&>(self))); });
    register_method(cls::Layout, "setscale", FN { UNUSED; e.set_scale(&static_cast<Layout&>(self), A(0).to_double(), true); return none(); });
    register_noop(cls::Layout, "setredrawonresize", FN { UNUSED; e.note_noop(self, "setredrawonresize"); return none(); });
    register_method(cls::Layout, "beforeredock", FN { UNUSED; e.host().before_redock(static_cast<Layout&>(self), false); return none(); });
    register_method(cls::Layout, "redock", FN { UNUSED; e.host().redock(static_cast<Layout&>(self), false); return none(); });
    // As Wasabi: the script's (left, top, right, bottom) reach Layout::snapAdjust(left, right, top, bottom).
    register_method(cls::Layout, "snapadjust", FN {
        UNUSED;
        static_cast<Layout&>(self).set_snap_adjust({LONG(A(0).to_int()), LONG(A(2).to_int()), LONG(A(1).to_int()), LONG(A(3).to_int())});
        return none();
    });
    // Layout::center: moved to half the work area's size less half its window's (the work area's origin not added,
    // as Wasabi: getViewport's rect, then move(x, y) with x, y from its width and height only)
    register_method(cls::Layout, "center", FN {
        UNUSED;
        auto& l = static_cast<Layout&>(self);
        const RECT vw = e.host().viewport();
        const double s = e.scale(&l);
        const int w = e.from_script(int(std::lround(l.width() * s))), h = e.from_script(int(std::lround(l.height() * s)));
        l.screen_x = ((vw.right - vw.left) - w) / 2;
        l.screen_y = ((vw.bottom - vw.top) - h) / 2;
        e.layout_changed(&l);
        return none();
    });
    register_method(cls::Layout, "istransparencysafe", FN { UNUSED; return num(1); });
    register_method(cls::Layout, "getsnapadjustleft", FN { UNUSED; return num(static_cast<Layout&>(self).snap_adjust.left); });
    register_method(cls::Layout, "getsnapadjusttop", FN { UNUSED; return num(static_cast<Layout&>(self).snap_adjust.top); });
    register_method(cls::Layout, "getsnapadjustright", FN { UNUSED; return num(static_cast<Layout&>(self).snap_adjust.right); });
    register_method(cls::Layout, "getsnapadjustbottom", FN { UNUSED; return num(static_cast<Layout&>(self).snap_adjust.bottom); });

    // Container
    register_method(cls::Container, "getlayout", FN { UNUSED; return obj(static_cast<Container&>(self).get_layout(sa(A(0)))); });
    register_method(cls::Container, "show", FN { UNUSED; static_cast<Container&>(self).show(); return none(); });
    register_method(cls::Container, "hide", FN { UNUSED; static_cast<Container&>(self).hide(); return none(); });
    register_method(cls::Container, "close", FN {
        UNUSED;
        auto& c = static_cast<Container&>(self);
        if (c.script_made) e.destroy_container(&c); // Container::close: a dynamic one destroyed (not a windowholder's: ours reopens it)
        else c.hide();
        return none();
    });
    register_method(cls::Container, "toggle", FN {
        UNUSED;
        auto& c = static_cast<Container&>(self);
        if (c.visible) c.hide();
        else c.show();
        return none();
    });
    register_method(cls::Container, "switchtolayout", FN {
        UNUSED;
        auto& c = static_cast<Container&>(self);
        c.switch_to(c.get_layout(sa(A(0))));
        return none();
    });
    register_method(cls::Container, "getcurlayout", FN { UNUSED; return obj(static_cast<Container&>(self).current); });
    register_method(cls::Container, "getnumlayouts", FN { UNUSED; return num(int(static_cast<Container&>(self).layouts.size())); });
    register_method(cls::Container, "enumlayout", FN {
        UNUSED;
        auto& l = static_cast<Container&>(self).layouts;
        const int i = A(0).to_int();
        return obj(i >= 0 && i < int(l.size()) ? l[i].get() : nullptr);
    });
    register_method(cls::Container, "getname", FN { UNUSED; return str(static_cast<Container&>(self).name); });
    register_method(cls::Container, "getid", FN { UNUSED; return str(widen(static_cast<Container&>(self).id)); });
    register_method(cls::Container, "isdynamic", FN { UNUSED; return num(static_cast<Container&>(self).dynamic ? 1 : 0); });
    register_method(cls::Container, "setname", FN { UNUSED; static_cast<Container&>(self).name = A(0).s; return none(); });
}

void register_widgets() {
    // Layer
    register_method(cls::Layer, "setregion", FN {
        UNUSED;
        auto* r = dynamic_cast<RegionObject*>(A(0).obj());
        GuiObject& g = gui(self);
        g.region_mask.clear();
        if (r) {
            const int w = g.width(), h = g.height();
            g.region_mask.assign(size_t(std::max(w, 0)) * std::max(h, 0), 0);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) g.region_mask[size_t(y) * w + x] = r->contains(x, y) ? 1 : 0;
        }
        g.invalidate();
        return none();
    });
    register_method(cls::Layer, "setregionfrommap", FN {
        UNUSED;
        auto* m = dynamic_cast<MapObject*>(A(0).obj());
        GuiObject& g = gui(self);
        g.region_mask.clear();
        if (m) {
            const int w = g.width(), h = g.height();
            const int mw = m->bmp ? m->bmp.width() : 0, mh = m->bmp ? m->bmp.height() : 0;
            g.region_mask.assign(size_t(std::max(w, 0)) * std::max(h, 0), 0);
            for (int y = 0; y < std::min(h, mh); ++y)
                for (int x = 0; x < std::min(w, mw); ++x)
                    g.region_mask[size_t(y) * w + x] = map_pixel_in(m->bmp.pixel(x, y), A(1).to_int(), A(2).to_bool());
        }
        g.invalidate();
        return none();
    });
    register_method(cls::Layer, "isinvalid", FN { UNUSED; return num(static_cast<Layer&>(self).image ? 0 : 1); });
    // <albumart> (gen_ff AlbumArt): the now-playing art, drawn by the Album Art element; invalid without art loaded
    register_method(cls::AlbumArtLayer, "isinvalid", FN { UNUSED; return num(e.host().album_art_state() > 0 ? 0 : 1); });
    register_method(cls::AlbumArtLayer, "isloading", FN { UNUSED; return num(static_cast<Layer&>(self).art_loading ? 1 : 0); });
    register_method(cls::AlbumArtLayer, "refresh", FN { UNUSED; e.refresh_album_art(static_cast<Layer&>(self)); return none(); });
    // Layer effects (Layer::fx_*): the settings FxDynamicMove renders with (Layer::fx_paint)
    register_method(cls::Layer, "fx_setenabled", FN { UNUSED; static_cast<Layer&>(self).fx_set_enabled(A(0).to_bool()); return none(); });
    register_method(cls::Layer, "fx_getenabled", FN { UNUSED; return num(static_cast<Layer&>(self).fx.on ? 1 : 0); });
#define FX_FLAG(SET, GET, M, REPAINT)                                                                           \
    register_method(cls::Layer, SET, FN {                                                                         \
        UNUSED;                                                                                                   \
        auto& l = static_cast<Layer&>(self);                                                                      \
        l.fx.M = A(0).to_bool();                                                                                  \
        if (REPAINT) l.invalidate();                                                                              \
        return none();                                                                                            \
    });                                                                                                           \
    register_method(cls::Layer, GET, FN { UNUSED; return num(static_cast<Layer&>(self).fx.M ? 1 : 0); })
    FX_FLAG("fx_setwrap", "fx_getwrap", wrap, true);
    FX_FLAG("fx_setrect", "fx_getrect", rect, true);
    FX_FLAG("fx_setbgfx", "fx_getbgfx", bgfx, true);
    FX_FLAG("fx_setclear", "fx_getclear", clear, false);
    FX_FLAG("fx_setrealtime", "fx_getrealtime", realtime, false);
    FX_FLAG("fx_setlocalized", "fx_getlocalized", local, false);
    FX_FLAG("fx_setbilinear", "fx_getbilinear", bilinear, true);
#undef FX_FLAG
    // fx_setAlphaMode: 2 is "once" (A asked at the first render only)
    register_method(cls::Layer, "fx_setalphamode", FN {
        UNUSED;
        auto& l = static_cast<Layer&>(self);
        const int v = A(0).to_int();
        l.fx.alphaonce = v == 2;
        l.fx.alphamode = v != 0;
        l.invalidate();
        return none();
    });
    register_method(cls::Layer, "fx_getalphamode", FN {
        UNUSED;
        auto& l = static_cast<Layer&>(self);
        return num(!l.fx.alphamode ? 0 : l.fx.alphaonce ? 2 : 1);
    });
    register_method(cls::Layer, "fx_setspeed", FN {
        UNUSED;
        auto& l = static_cast<Layer&>(self);
        l.fx.delay = A(0).to_int();
        l.fx.next_tick = -1; // the timer set again
        return none();
    });
    register_method(cls::Layer, "fx_getspeed", FN { UNUSED; return num(static_cast<Layer&>(self).fx.delay); });
    register_method(cls::Layer, "fx_setgridsize", FN {
        UNUSED;
        static_cast<Layer&>(self).fx_set_grid(A(0).to_int(), A(1).to_int());
        return none();
    });
    register_method(cls::Layer, "fx_update", FN { UNUSED; static_cast<Layer&>(self).invalidate(); return none(); });
    register_method(cls::Layer, "fx_restart", FN { UNUSED; static_cast<Layer&>(self).fx_restart(); return none(); });

    // AnimatedLayer
    register_method(cls::AnimatedLayer, "play", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        // AnimatedLayer::play: gotoFrame(startframe) (a change redrawn and onFrame fired: Palillo's VU bars, played
        // from the frame they stand on), its timer started unless it runs already (startTimer: timerset), onPlay
        if (l.start_frame != l.frame) {
            l.frame = l.start_frame;
            l.invalidate();
            l.fire("onframe", {Value::of_int(l.frame)});
        }
        if (!l.playing) l.restart_timer();
        l.playing = true;
        l.paused = false;
        l.fire("onplay");
        return none();
    });
    register_method(cls::AnimatedLayer, "stop", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        l.playing = false;
        l.paused = false;
        l.fire("onstop");
        return none();
    });
    // AnimatedLayer::pause toggles: a paused one resumes (its timer started again, onResume), a playing one
    // pauses (onPause), a stopped one stays (Catwoman's intro pauses on a frame and resumes from a timer)
    register_method(cls::AnimatedLayer, "pause", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        if (l.paused) {
            l.paused = false;
            l.playing = true;
            l.restart_timer();
            l.fire("onresume");
        } else if (l.playing) {
            l.playing = false;
            l.paused = true;
            l.fire("onpause");
        }
        return none();
    });
    register_method(cls::AnimatedLayer, "isplaying", FN { UNUSED; return num(static_cast<AnimatedLayer&>(self).playing ? 1 : 0); });
    register_method(cls::AnimatedLayer, "ispaused", FN { UNUSED; return num(static_cast<AnimatedLayer&>(self).paused ? 1 : 0); });
    register_method(cls::AnimatedLayer, "isstopped", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        return num(l.playing || l.paused ? 0 : 1);
    });
    register_method(cls::AnimatedLayer, "gotoframe", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        // as given (AnimatedLayer::gotoFrame): past the last frame frame 0 is drawn, before the first nothing
        // (Alfa Romeo's seek arc at 124 of 124 frames when stopped: Winamp's -1 * 124 / -1). A change fires onFrame
        // (K-Jofol_V5's volume readout: its volume slider's handler steps the knob back a frame and rewrites the text).
        const int to = A(0).to_int();
        if (to != l.frame) {
            l.frame = to;
            // only its own rect changes (Bento's beat meters, set many times a second): no whole-window redraw
            l.invalidate_area();
            l.fire("onframe", {Value::of_int(to)});
        }
        return none();
    });
    register_method(cls::AnimatedLayer, "getlength", FN { UNUSED; return num(static_cast<AnimatedLayer&>(self).frame_count()); });
    register_method(cls::AnimatedLayer, "getstartframe", FN { UNUSED; return num(std::max(0, static_cast<AnimatedLayer&>(self).start_frame)); });
    register_method(cls::AnimatedLayer, "getendframe", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        return num(l.end_frame < 0 ? l.frame_count() - 1 : l.end_frame);
    });
    register_method(cls::AnimatedLayer, "getcurframe", FN { UNUSED; return num(static_cast<AnimatedLayer&>(self).frame); });
    // setStartFrame / setEndFrame: < 0 ignored
    register_method(cls::AnimatedLayer, "setstartframe", FN { UNUSED; if (A(0).to_int() >= 0) static_cast<AnimatedLayer&>(self).start_frame = A(0).to_int(); return none(); });
    register_method(cls::AnimatedLayer, "setendframe", FN { UNUSED; if (A(0).to_int() >= 0) static_cast<AnimatedLayer&>(self).end_frame = A(0).to_int(); return none(); });
    register_method(cls::AnimatedLayer, "setspeed", FN {
        UNUSED;
        // AnimatedLayer::setSpeed: a playing one's timer is set again
        auto& l = static_cast<AnimatedLayer&>(self);
        l.speed = A(0).to_int(); // <= 0: AnimatedLayer::tick
        if (l.playing) l.restart_timer();
        return none();
    });
    register_method(cls::AnimatedLayer, "setautoreplay", FN { UNUSED; static_cast<AnimatedLayer&>(self).autoreplay = A(0).to_int(); return none(); });
    register_method(cls::AnimatedLayer, "setrealtime", FN { UNUSED; return none(); }); // see AnimatedLayer::apply_param
    register_method(cls::AnimatedLayer, "getautoreplay", FN { UNUSED; return num(static_cast<AnimatedLayer&>(self).autoreplay); });
    register_method(cls::AnimatedLayer, "getdirection", FN {
        UNUSED;
        auto& l = static_cast<AnimatedLayer&>(self);
        // getDirection: getStartFrame() < getEndFrame() ? 1 : -1
        return num(std::max(0, l.start_frame) < (l.end_frame < 0 ? l.frame_count() - 1 : l.end_frame) ? 1 : -1);
    });

    // Button / ToggleButton
    register_method(cls::Button, "setactivated", FN {
        UNUSED;
        auto& b = static_cast<Button&>(self);
        const bool v = A(0).to_bool();
        if (b.activated != v) {
            b.activated = v;
            b.invalidate();
            b.fire("onactivate", {num(v ? 1 : 0)});
        }
        return none();
    });
    register_method(cls::Button, "setactivatednocallback", FN {
        UNUSED;
        auto& b = static_cast<Button&>(self);
        b.activated = A(0).to_bool();
        b.invalidate();
        return none();
    });
    register_method(cls::Button, "getactivated", FN { UNUSED; return num(static_cast<Button&>(self).activated ? 1 : 0); });
    register_method(cls::Button, "leftclick", FN { UNUSED; static_cast<Button&>(self).click(); return none(); });
    register_method(cls::Button, "rightclick", FN { UNUSED; static_cast<Button&>(self).fire("onrightclick"); return none(); });
    // The value the button sets when on (cfgval; an NStatesButton's current state's).
    register_method(cls::ToggleButton, "getcurcfgval", FN { UNUSED; return num(static_cast<Button&>(self).cfgval); });

    // Slider
    register_method(cls::Slider, "setposition", FN {
        UNUSED;
        // PSliderWnd::script_setPosition: SliderWnd::setPosition with its callback, so onSetPosition fires even when
        // the value doesn't change (Qwest_Amp's seek.setPosition(0) at load sets its seek arc's region from a map).
        // That callback sets the player too (SVolBar / SPanBar / SEQBand / SEQPreamp::onSetPosition, the cfgattrib
        // in PSliderWnd's): EMP's script sets its balance to 128 at load, which Winamp keeps as pan 1. The seeker
        // seeks only on release (SSeeker::onSetFinalPosition).
        auto& s = static_cast<Slider&>(self);
        const int before = s.position;
        s.set_position(A(0).to_int(), s.action != "seek", false);
        if (s.alive() && s.position == before) s.fire("onsetposition", {Value::of_int(s.position)});
        return none();
    });
    register_method(cls::Slider, "getposition", FN { UNUSED; return num(static_cast<Slider&>(self).position); });
    register_noop(cls::Slider, "lock", FN { UNUSED; e.note_noop(self, "lock"); return none(); });
    register_noop(cls::Slider, "unlock", FN { UNUSED; e.note_noop(self, "unlock"); return none(); });

    // Text
    register_method(cls::Text, "settext", FN {
        UNUSED;
        auto& t = static_cast<Text&>(self);
        if (const std::wstring v = Text::parse_text(A(0).s); t.text != v) {
            t.text = v; // wins over the display while set; "" brings the display back (as Winamp)
            t.invalidate();
            t.notify_text_changed();
        }
        return none();
    });
    register_method(cls::Text, "gettext", FN { UNUSED; return str(static_cast<Text&>(self).shown_text()); });
    register_method(cls::Text, "setalternatetext", FN {
        UNUSED;
        auto& t = static_cast<Text&>(self);
        t.alternate = A(0).s;
        t.alternate_until = e.now() + 1.0; // Winamp clears it after a second
        t.invalidate();
        return none();
    });
    register_method(cls::Text, "gettextwidth", FN { UNUSED; return num(static_cast<Text&>(self).text_width()); });

    // Vis
    register_method(cls::Vis, "setmode", FN {
        UNUSED;
        auto& v = static_cast<Vis&>(self);
        v.mode = A(0).to_int() > 2 ? 0 : A(0).to_int(); // as Wasabi (not stored)
        if (A(0).to_int() < 0 || A(0).to_int() > 2) e.note_param_gap("value", v, "setMode", std::to_string(A(0).to_int()));
        v.invalidate();
        return none();
    });
    register_method(cls::Vis, "setrealtime", FN { UNUSED; static_cast<Vis&>(self).realtime = A(0).to_int(); return none(); });
    register_method(cls::Vis, "getrealtime", FN { UNUSED; return num(static_cast<Vis&>(self).realtime); });
    register_method(cls::Vis, "getmode", FN { UNUSED; return num(static_cast<Vis&>(self).mode); });
    register_method(cls::Vis, "nextmode", FN {
        UNUSED;
        auto& v = static_cast<Vis&>(self);
        v.mode = v.mode + 1 > 2 ? 0 : v.mode + 1;
        v.invalidate();
        return none();
    });

    // Edit (placeholder keeps the text)
    // Edit (widgets/edit.cpp)
    register_method(cls::Edit, "settext", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->set_text(A(0).s); return none(); });
    register_method(cls::Edit, "gettext", FN { UNUSED; auto* p = dynamic_cast<EditBox*>(&self); return str(p ? p->text : L""); });
    register_method(cls::Edit, "setautoenter", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->autoenter = A(0).i != 0; return none(); });
    register_method(cls::Edit, "getautoenter", FN { UNUSED; auto* p = dynamic_cast<EditBox*>(&self); return num(p && p->autoenter ? 1 : 0); });
    register_method(cls::Edit, "setidleenabled", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->idle_enabled = A(0).i != 0; return none(); });
    register_method(cls::Edit, "getidleenabled", FN { UNUSED; auto* p = dynamic_cast<EditBox*>(&self); return num(p && p->idle_enabled ? 1 : 0); });
    register_method(cls::Edit, "enter", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->enter(); return none(); });
    // EditWnd::onGetFocus: its control takes the keyboard focus (Winamp_Modern's playlist search, on a click)
    register_method(cls::Edit, "setfocus", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->take_focus = true, p->invalidate(); return none(); });
    register_method(cls::Edit, "selectall", FN { UNUSED; if (auto* p = dynamic_cast<EditBox*>(&self)) p->select_all = true; return none(); });

    // CheckBox (wasabi stand-in)
    register_method(cls::CheckBox, "setchecked", FN { UNUSED; if (auto* w = dynamic_cast<WasabiObject*>(&self)) { w->checked = A(0).to_bool(); w->invalidate(); } return none(); });
    register_method(cls::CheckBox, "ischecked", FN { UNUSED; auto* w = dynamic_cast<WasabiObject*>(&self); return num(w && w->checked ? 1 : 0); });
    register_method(cls::CheckBox, "settext", FN { UNUSED; if (auto* w = dynamic_cast<WasabiObject*>(&self)) { w->text = A(0).s; w->invalidate(); } return none(); });
    register_method(cls::CheckBox, "gettext", FN { UNUSED; auto* w = dynamic_cast<WasabiObject*>(&self); return str(w ? w->text : L""); });

    // GuiList (widgets/xuilist.cpp: GuiListScriptController over ListWnd)
#define DD(body) FN { UNUSED; auto* d = dynamic_cast<DropDownListObject*>(&self); if (!d) return none(); body }
    register_method(cls::DropDownList, "getitemselected", DD(return str(d->selected_text());));
    register_method(cls::DropDownList, "setlistheight", DD(d->list_height = A(0).to_int(); return none();));
    register_method(cls::DropDownList, "openlist", DD(d->open_list(); return none();));
    register_method(cls::DropDownList, "closelist", DD(return none();)); // our menu closes itself
    register_method(cls::DropDownList, "setitems", DD(d->set_items(A(0).s); return none();));
    register_method(cls::DropDownList, "additem", DD(return num(d->add_item(A(0).s));));
    register_method(cls::DropDownList, "delitem", DD(d->del_item(A(0).to_int()); return none();));
    register_method(cls::DropDownList, "finditem", DD(return num(d->find_item(A(0).s));));
    register_method(cls::DropDownList, "getnumitems", DD(return num(int(d->items.size()));));
    register_method(cls::DropDownList, "selectitem", DD(d->select_item(A(0).to_int(), A(1).to_int() != 0); return none();));
    register_method(cls::DropDownList, "getitemtext", DD(return str(d->item_text(A(0).to_int()));));
    register_method(cls::DropDownList, "getselected", DD(return num(d->selected);));
    register_method(cls::DropDownList, "getselectedtext", DD(return str(d->selected_text());));
    register_method(cls::DropDownList, "getcustomtext", DD(return str(d->noitemtext);));
    register_method(cls::DropDownList, "deleteallitems", DD(d->delete_all(); return none();));
    register_method(cls::DropDownList, "setnoitemtext", DD(d->set_no_item_text(A(0).s); return none();));
#undef DD
    // Frame (ScriptFrame): the divider position as FrameWnd keeps it (pixels from its from= side), set kept in the config
    register_method(cls::Frame, "getposition", FN { UNUSED; auto* f = dynamic_cast<Frame*>(&self); return num(f ? f->pos : 0); });
    register_method(cls::Frame, "setposition", FN {
        UNUSED;
        if (auto* f = dynamic_cast<Frame*>(&self)) f->set_position(A(0).to_int(), true);
        return none();
    });

#define GL(body) FN { UNUSED; auto* l = dynamic_cast<GuiList*>(&self); if (!l) return none(); body }
    register_method(cls::GuiList, "getnumitems", GL(return num(l->num_items());));
    register_method(cls::GuiList, "getitemcount", GL(return num(l->num_items());));
    register_method(cls::GuiList, "getwantautodeselect", GL(return num(l->auto_deselect ? 1 : 0);));
    register_method(cls::GuiList, "setwantautodeselect", GL(l->auto_deselect = A(0).to_bool(); return none();));
    register_method(cls::GuiList, "setautosort", GL(l->auto_sort = A(0).to_bool(); if (l->auto_sort) l->resort(); return none();));
    register_method(cls::GuiList, "selectfirstentry", GL(if (l->num_items()) { l->selection_start(0); l->ensure_item_visible(0); } return none();));
    register_method(cls::GuiList, "next", GL(const int to = l->focused() + 1; if (to >= 1 && to < l->num_items()) { l->selection_start(to); l->ensure_item_visible(to); } return none();));
    register_method(cls::GuiList, "previous", GL(const int to = l->focused() - 1; if (to >= 0 && to < l->num_items()) { l->selection_start(to); l->ensure_item_visible(to); } return none();));
    register_method(cls::GuiList, "selectcurrent", GL(const int to = l->focused(); if (to >= 0 && to < l->num_items()) { l->selection_start(to); l->ensure_item_visible(to); } return none();));
    register_method(cls::GuiList, "home", GL(if (l->num_items()) { l->selection_start(0); l->ensure_item_visible(0); } return none();));
    register_method(cls::GuiList, "end", GL(if (const int i = l->num_items() - 1; i >= 0) { l->selection_start(i); l->ensure_item_visible(i); } return none();));
    register_method(cls::GuiList, "reset", GL(l->delete_all(); l->cols.clear(); l->invalidate(); return none();));
    register_method(cls::GuiList, "addcolumn", GL(return num(l->add_column(A(0).s, A(1).to_int(), A(2).to_bool()));));
    register_method(cls::GuiList, "getnumcolumns", GL(return num(int(l->cols.size()));));
    register_method(cls::GuiList, "getcolumnwidth", GL(const int c = A(0).to_int(); return num(c >= 0 && c < int(l->cols.size()) ? l->cols[c].c.width : 0);));
    register_method(cls::GuiList, "setcolumnwidth", GL(const int c = A(0).to_int(); if (c >= 0 && c < int(l->cols.size())) l->cols[c].c.width = A(1).to_int(); l->invalidate(); return none();));
    register_method(cls::GuiList, "getcolumnlabel", GL(const int c = A(0).to_int(); return str(c >= 0 && c < int(l->cols.size()) ? l->cols[c].c.name : L"");));
    register_method(cls::GuiList, "setcolumnlabel", GL(const int c = A(0).to_int(); if (c >= 0 && c < int(l->cols.size())) l->cols[c].c.name = A(1).s; l->invalidate(); return none();));
    register_method(cls::GuiList, "getcolumnnumeric", GL(const int c = A(0).to_int(); return num(c >= 0 && c < int(l->cols.size()) && l->cols[c].numeric ? 1 : 0);));
    register_method(cls::GuiList, "setcolumndynamic", GL(const int c = A(0).to_int(); if (c >= 0 && c < int(l->cols.size())) l->cols[c].c.dynamic = A(1).to_bool(); l->invalidate(); return none();));
    register_method(cls::GuiList, "iscolumndynamic", GL(const int c = A(0).to_int(); return num(c >= 0 && c < int(l->cols.size()) && l->cols[c].c.dynamic ? 1 : 0);));
    register_method(cls::GuiList, "setminimumsize", GL(return none();)); // a preallocation
    register_method(cls::GuiList, "additem", GL(return num(l->add_item(A(0).s));));
    register_method(cls::GuiList, "insertitem", GL(return num(l->add_item(A(1).s, A(0).to_int()));));
    register_method(cls::GuiList, "getlastaddeditempos", GL(for (int i = 0; i < l->num_items(); ++i) if (int(l->items[i].uid) == l->last_added) return num(i); return num(-1);));
    register_method(cls::GuiList, "setsubitem", GL(l->set_sub_item(A(0).to_int(), A(1).to_int(), A(2).s); return none();));
    register_method(cls::GuiList, "deleteallitems", GL(l->delete_all(); return none();));
    register_method(cls::GuiList, "deletebypos", GL(return num(l->delete_by_pos(A(0).to_int()) ? 1 : 0);));
    register_method(cls::GuiList, "getitemlabel", GL(return str(l->sub_text(A(0).to_int(), A(1).to_int()));));
    register_method(cls::GuiList, "getsubitemtext", GL(return str(l->sub_text(A(0).to_int(), A(1).to_int()));));
    register_method(cls::GuiList, "setitemlabel", GL(l->set_label(A(0).to_int(), A(1).s); return none();));
    register_method(cls::GuiList, "getitemselected", GL(return num(l->selected(A(0).to_int()) ? 1 : 0);));
    register_method(cls::GuiList, "isitemfocused", GL(return num(A(0).to_int() == l->focused() && l->focused() >= 0 ? 1 : 0);));
    register_method(cls::GuiList, "getitemfocused", GL(return num(l->focused());));
    register_method(cls::GuiList, "setitemfocused", GL(l->set_focused(A(0).to_int(), true); return none();));
    register_method(cls::GuiList, "ensureitemvisible", GL(l->ensure_item_visible(A(0).to_int()); return none();));
    register_method(cls::GuiList, "invalidatecolumns", GL(l->invalidate(); return none();));
    register_method(cls::GuiList, "invalidateitem", GL(l->invalidate(); return num(1);));
    register_method(cls::GuiList, "scrollabsolute", GL(l->scroll_x(A(0).to_int()); return num(l->scroll_x());));
    register_method(cls::GuiList, "scrollrelative", GL(l->scroll_x(l->scroll_x() + A(0).to_int()); return num(l->scroll_x());));
    register_method(cls::GuiList, "scrollup", GL(l->scroll_rows(-1); return none();)); // Wasabi ignores the count
    register_method(cls::GuiList, "scrolldown", GL(l->scroll_rows(1); return none();));
    register_method(cls::GuiList, "getfirstitemselected", GL(return num(l->next_selected(-1));));
    register_method(cls::GuiList, "getnextitemselected", GL(return num(l->next_selected(A(0).to_int()));));
    register_method(cls::GuiList, "selectall", GL(l->select_all(); return num(1);));
    register_method(cls::GuiList, "deselectall", GL(l->deselect_all(); return num(1);));
    register_method(cls::GuiList, "invertselection", GL(l->invert_selection(); return num(1);));
    register_method(cls::GuiList, "getfirstitemvisible", GL(return num(l->first_visible());));
    register_method(cls::GuiList, "getlastitemvisible", GL(return num(l->last_visible());));
    register_method(cls::GuiList, "setfontsize", GL(l->set_text_size(A(0).to_int()); return num(1);));
    register_method(cls::GuiList, "getfontsize", GL(return num(l->text_size());));
    register_method(cls::GuiList, "scrolltoitem", GL(l->scroll_to_item(A(0).to_int()); return none();));
    register_method(cls::GuiList, "resort", GL(l->resort(); return none();));
    register_method(cls::GuiList, "getsortdirection", GL(return num(l->sort_dir);));
    register_method(cls::GuiList, "getsortcolumn", GL(return num(l->sort_col);));
    register_method(cls::GuiList, "setsortcolumn", GL(l->sort_col = A(0).to_int(); return none();));
    register_method(cls::GuiList, "setsortdirection", GL(l->sort_dir = A(0).to_int(); return none();));
    register_method(cls::GuiList, "setselectionstart", GL(l->selection_start(A(0).to_int()); return none();));
    register_method(cls::GuiList, "setselectionend", GL(l->selection_end(A(0).to_int()); return none();));
    register_method(cls::GuiList, "setselected", GL(l->set_selected(A(0).to_int(), A(1).to_bool()); return none();));
    register_method(cls::GuiList, "toggleselection", GL(l->toggle_selection(A(0).to_int(), A(1).to_bool()); return none();));
    register_method(cls::GuiList, "getheaderheight", GL(return num(l->header_height());));
    register_method(cls::GuiList, "getpreventmultipleselection", GL(return num(l->prevent_multi ? 1 : 0);));
    register_method(cls::GuiList, "setpreventmultipleselection", GL(l->prevent_multi = A(0).to_bool(); return num(l->prevent_multi ? 1 : 0);));
    register_method(cls::GuiList, "moveitem", GL(l->move_item(A(0).to_int(), A(1).to_int()); return none();));
#undef GL
}

void register_utility() {
    // Timer
    register_method(cls::Timer, "setdelay", FN {
        UNUSED;
        // STimer::setDelay: a running timer is set again with the new delay. timer.w5s's script_setDelay takes the
        // argument's raw idata, unconverted (the VCPU passes arguments as they are): a float's bits, a double's low
        // 32 bits, 0 for a whole number like any product (OPCODE_MUL gives a double). Energy3's random.maki sets its
        // shine timer to shineint * 1000: 0, so the glare replays every tick from frame -1 and never shows.
        auto& tm = static_cast<modern::Timer&>(self);
        const Value& d = A(0);
        tm.delay = d.type == VType::Double || d.type == VType::Float ? d.i : d.to_int();
        if (tm.running) tm.start();
        return none();
    });
    register_method(cls::Timer, "getdelay", FN { UNUSED; return num(static_cast<modern::Timer&>(self).delay); });
    register_method(cls::Timer, "start", FN { UNUSED; static_cast<modern::Timer&>(self).start(); return none(); });
    register_method(cls::Timer, "stop", FN { UNUSED; static_cast<modern::Timer&>(self).stop(); return none(); });
    register_method(cls::Timer, "isrunning", FN { UNUSED; return num(static_cast<modern::Timer&>(self).running ? 1 : 0); });
    register_method(cls::Timer, "getskipped", FN { UNUSED; return num(static_cast<modern::Timer&>(self).skipped); });

    // Map
    // with the bitmap definitions the calling script's layout was built with: CLS-JO's volume.maki loads
    // main.vol.map as its main window has it, not the Equalizer shade's later one
    register_method(cls::Map, "loadmap", FN {
        UNUSED;
        const Script* s = e.current_script();
        const size_t limit = s && s->group ? s->group->bmp_limit : SIZE_MAX;
        auto& m = static_cast<MapObject&>(self);
        // SMap::loadMap: an uncached SkinBitmap, without the color theme (Slim's shade volume map in its "slider"
        // gamma group: the bar as long as Winamp's)
        m.bmp = e.skin().bitmap(sa(A(0)), {}, limit, false);
        m.loaded = true;
        if (m.region) m.region->load_alpha(m.bmp); // SMap::loadMap reloads its region
        return none();
    });
    register_method(cls::Map, "getvalue", FN { UNUSED; return num(static_cast<MapObject&>(self).value(A(0).to_int(), A(1).to_int())); });
    register_method(cls::Map, "getargbvalue", FN {
        UNUSED;
        return num(int(static_cast<MapObject&>(self).bmp.pixel(A(0).to_int(), A(1).to_int())));
    });
    register_method(cls::Map, "inregion", FN { UNUSED; return num(static_cast<MapObject&>(self).in_region(A(0).to_int(), A(1).to_int()) ? 1 : 0); });
    // SMap::getWidth/getHeight: a file that doesn't load (Ebonite's SC-Cover loads the playing MP3 to size its
    // cover) is SkinBitmap's "bitmap not found" image, 64x64 (SkinData::bitmap_missing); never loaded: 0
    register_method(cls::Map, "getwidth", FN {
        UNUSED;
        auto& m = static_cast<MapObject&>(self);
        return num(m.bmp ? m.bmp.width() : m.loaded ? 64 : 0);
    });
    register_method(cls::Map, "getheight", FN {
        UNUSED;
        auto& m = static_cast<MapObject&>(self);
        return num(m.bmp ? m.bmp.height() : m.loaded ? 64 : 0);
    });
    register_method(cls::Map, "getregion", FN {
        UNUSED;
        auto& m = static_cast<MapObject&>(self);
        if (!m.region) {
            m.region = Ref<RegionObject>(new RegionObject(&e));
            m.region->load_alpha(m.bmp);
        }
        return obj(m.region.get());
    });

    // PlDir / PlEdit: Winamp's playlist editor scrolls the playing entry into view (Pledit.cpp WM_USER 666).
    register_method(cls::PlDir, "showcurrentlyplayingentry", FN { UNUSED; e.host().action("show_playing", "", nullptr); return none(); });
    // gen_ff's PlDirScriptObjectController: Winamp's Media Library playlists by position, foobar2000's here
    register_method(cls::PlDir, "getnumitems", FN { UNUSED; return num(int(e.host().playlists().size())); });
    register_method(cls::PlDir, "getitemname", FN {
        UNUSED;
        const auto pls = e.host().playlists();
        const int i = A(0).to_int();
        return str(i >= 0 && i < int(pls.size()) ? pls[i].name : std::wstring());
    });
    register_method(cls::PlDir, "refresh", FN { UNUSED; return none(); }); // the element follows foobar2000 itself
    register_method(cls::PlDir, "playitem", FN { UNUSED; e.host().play_playlist(A(0).to_int()); return none(); });
    register_method(cls::PlDir, "enqueueitem", FN { UNUSED; e.host().enqueue_playlist(A(0).to_int()); return none(); });
    register_method(cls::PlDir, "renameitem", FN { UNUSED; e.host().rename_playlist(A(0).to_int(), A(1).s); return none(); });
    // gen_ff's SPlaylist: Winamp's playlist position (IPC_GETLISTPOS, as System.getPlaylistIndex) and an entry's file
    // A script that walks the playlist gets the displayed one throughout (Host::pledit_*); one that only reads the
    // current entry (Ebonite's cover, a notifier's track number) the playing one.
    register_method(cls::PlEdit, "getcurrentindex", FN { UNUSED; return num(e.walks_playlist() ? e.host().pledit_index() : e.host().playlist_index()); });
    register_method(cls::PlEdit, "getfilename", FN {
        UNUSED;
        const int i = A(0).to_int();
        return str(e.walks_playlist() ? e.host().pledit_file(i) : e.host().playlist_item_file(i));
    });
    register_method(cls::PlEdit, "getnumtracks", FN { UNUSED; return num(e.host().pledit_count()); });
    register_method(cls::PlEdit, "gettitle", FN { UNUSED; return str(e.host().pledit_title(A(0).to_int())); });
    // SPlaylist::script_vcpu_getExtendedInfo: Winamp's getMetaData of the entry's file ("Seek and Volume
    // animations" sums the entries' "length" for its playlist time)
    register_method(cls::PlEdit, "getmetadata", FN { UNUSED; return str(e.host().pledit_metadata(A(0).to_int(), A(1).s)); });
    // SPlaylist::playTrack: stop, IPC_SETPLAYLISTPOS (PlayList_advance clamps it to the list), play: an index past the
    // end plays the last entry (Quinto_5.4's bookmarks play getNumTracks() after enqueueFile)
    register_method(cls::PlEdit, "playtrack", FN {
        UNUSED;
        const int count = e.host().pledit_count();
        if (count > 0) e.host().pledit_play(std::clamp(A(0).to_int(), 0, count - 1));
        return none();
    });
    register_method(cls::PlEdit, "showtrack", FN { UNUSED; e.host().pledit_show(A(0).to_int()); return none(); });
    register_method(cls::PlEdit, "removetrack", FN { UNUSED; e.host().pledit_remove(A(0).to_int()); return none(); });
    // SPlaylist::enqueueFile: the location as given (System.enqueueFile's skin-relative paths aside), there for the
    // script's next call (Quinto_5.4's bookmarks: enqueueFile, then playTrack, then seekTo)
    register_method(cls::PlEdit, "enqueuefile", FN { UNUSED; e.host().pledit_enqueue(A(0).type == VType::String ? A(0).s : A(0).to_string()); return none(); });
    register_method(cls::PlEdit, "moveto", FN { UNUSED; e.host().pledit_move(A(0).to_int(), A(1).to_int()); return none(); });
    register_method(cls::PlEdit, "showcurrentlyplayingtrack", FN { UNUSED; e.host().action("show_playing", "", nullptr); return none(); });

    // Region
    register_method(cls::Region, "loadfrommap", FN {
        UNUSED;
        auto& r = static_cast<RegionObject&>(self);
        auto* m = dynamic_cast<MapObject*>(A(0).obj());
        if (!m || !m->bmp) return none();
        const int thr = A(1).to_int();
        const bool rev = A(2).to_bool();
        // SRegion::loadFromMap builds a new RegionI: an earlier offset is gone (Skinit-net's volume and seek
        // regions, reloaded and offset per layout)
        r.ox = r.oy = 0;
        r.w = m->bmp.width();
        r.h = m->bmp.height();
        r.mask.assign(size_t(r.w) * r.h, 0);
        for (int y = 0; y < r.h; ++y)
            for (int x = 0; x < r.w; ++x) r.mask[size_t(y) * r.w + x] = map_pixel_in(m->bmp.pixel(x, y), thr, rev);
        return none();
    });
    register_method(cls::Region, "loadfrombitmap", FN {
        UNUSED;
        static_cast<RegionObject&>(self).load_alpha(e.skin().bitmap(sa(A(0))));
        return none();
    });
    register_method(cls::Region, "offset", FN {
        UNUSED;
        auto& r = static_cast<RegionObject&>(self);
        r.ox += A(0).to_int();
        r.oy += A(1).to_int();
        return none();
    });
    register_method(cls::Region, "getboundingboxx", FN { UNUSED; return num(static_cast<RegionObject&>(self).ox); });
    register_method(cls::Region, "getboundingboxy", FN { UNUSED; return num(static_cast<RegionObject&>(self).oy); });
    register_method(cls::Region, "getboundingboxw", FN { UNUSED; return num(static_cast<RegionObject&>(self).w); });
    register_method(cls::Region, "getboundingboxh", FN { UNUSED; return num(static_cast<RegionObject&>(self).h); });
    register_method(cls::Region, "isinside", FN { UNUSED; return num(static_cast<RegionObject&>(self).contains(A(0).to_int(), A(1).to_int()) ? 1 : 0); });

    // List
    register_method(cls::List, "additem", FN { UNUSED; static_cast<ListObject&>(self).items.push_back(A(0)); return none(); });
    register_method(cls::List, "removeitem", FN {
        UNUSED;
        auto& v = static_cast<ListObject&>(self).items;
        const int i = A(0).to_int();
        if (i >= 0 && i < int(v.size())) v.erase(v.begin() + i);
        return none();
    });
    register_method(cls::List, "enumitem", FN {
        UNUSED;
        auto& v = static_cast<ListObject&>(self).items;
        const int i = A(0).to_int();
        if (i >= 0 && i < int(v.size())) return v[i];
        return Value::null_object();
    });
    register_method(cls::List, "finditem", FN {
        UNUSED;
        auto& v = static_cast<ListObject&>(self).items;
        for (size_t i = 0; i < v.size(); ++i) {
            const Value& x = v[i];
            if (x.type == A(0).type && ((x.type == VType::String && x.s == A(0).s) || (x.type == VType::Object && x.obj() == A(0).obj()) ||
                                        (x.is_numeric() && x.to_double() == A(0).to_double())))
                return num(int(i));
        }
        return num(-1);
    });
    register_method(cls::List, "getnumitems", FN { UNUSED; return num(int(static_cast<ListObject&>(self).items.size())); });
    // XmlDoc: a file on disk (Quinto_5.4's imported color theme, its path from the skin's file dialog page), or one
    // of the skin's ("@SKINPATH@...")
    register_method(cls::XmlDoc, "load", FN { UNUSED; static_cast<XmlDocObject&>(self).file = A(0).type == VType::String ? A(0).s : A(0).to_string(); return none(); });
    register_method(cls::XmlDoc, "parser_addcallback", FN {
        UNUSED;
        std::wstring m = A(0).type == VType::String ? A(0).s : A(0).to_string();
        for (auto& ch : m) ch = ch == L'\\' ? L'/' : towupper(ch);
        static_cast<XmlDocObject&>(self).patterns.push_back(m);
        return none();
    });
    register_method(cls::XmlDoc, "parser_start", FN {
        UNUSED;
        auto& doc = static_cast<XmlDocObject&>(self);
        if (doc.patterns.empty() || doc.file.empty()) return none();
        std::vector<uint8_t> data;
        if (doc.file[0] == L'@') {
            if (const auto* d = e.skin().file(narrow(doc.file))) data = *d;
        } else {
            std::ifstream f(doc.file, std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        if (data.empty()) return none();
        Ref<ScriptObject> keep(&doc);
        if (auto root = parse_xml(data, "")) xmldoc_walk(e, doc, *root, L"");
        return none();
    });
    register_method(cls::XmlDoc, "parser_destroy", FN { UNUSED; static_cast<XmlDocObject&>(self).patterns.clear(); return none(); });
    register_method(cls::List, "removeall", FN { UNUSED; static_cast<ListObject&>(self).items.clear(); return none(); });

    // BitList
    register_method(cls::BitList, "getitem", FN {
        UNUSED;
        auto& b = static_cast<BitListObject&>(self).bits;
        const int i = A(0).to_int();
        return Value::of_bool(i >= 0 && i < int(b.size()) && b[i]);
    });
    register_method(cls::BitList, "setitem", FN {
        UNUSED;
        auto& b = static_cast<BitListObject&>(self).bits;
        const int i = A(0).to_int();
        if (i >= 0 && i < int(b.size())) b[i] = A(1).to_bool();
        return none();
    });
    register_method(cls::BitList, "setsize", FN { UNUSED; static_cast<BitListObject&>(self).bits.resize(std::max(0, A(0).to_int())); return none(); });
    register_method(cls::BitList, "getsize", FN { UNUSED; return num(int(static_cast<BitListObject&>(self).bits.size())); });

    // PopupMenu
    register_method(cls::PopupMenu, "addcommand", FN {
        UNUSED;
        PopupMenuObject::Item it;
        it.text = A(0).s;
        it.id = A(1).to_int();
        it.checked = A(2).to_bool();
        it.disabled = A(3).to_bool();
        static_cast<PopupMenuObject&>(self).items.push_back(it);
        return none();
    });
    register_method(cls::PopupMenu, "addseparator", FN {
        UNUSED;
        PopupMenuObject::Item it;
        it.kind = 1;
        static_cast<PopupMenuObject&>(self).items.push_back(it);
        return none();
    });
    register_method(cls::PopupMenu, "addsubmenu", FN {
        UNUSED;
        PopupMenuObject::Item it;
        it.kind = 2;
        it.sub = A(0).o;
        it.text = A(1).s;
        static_cast<PopupMenuObject&>(self).items.push_back(it);
        return none();
    });
    register_method(cls::PopupMenu, "checkcommand", FN {
        UNUSED;
        for (auto& it : static_cast<PopupMenuObject&>(self).items)
            if (it.kind == 0 && it.id == A(0).to_int()) it.checked = A(1).to_bool();
        return none();
    });
    register_method(cls::PopupMenu, "disablecommand", FN {
        UNUSED;
        for (auto& it : static_cast<PopupMenuObject&>(self).items)
            if (it.kind == 0 && it.id == A(0).to_int()) it.disabled = A(1).to_bool();
        return none();
    });
    register_method(cls::PopupMenu, "popatmouse", FN {
        UNUSED;
        const POINT p = e.host().cursor_pos();
        ++e.script_menus;
        return num(static_cast<PopupMenuObject&>(self).popup(p.x, p.y));
    });
    register_method(cls::PopupMenu, "popatxy", FN {
        UNUSED;
        ++e.script_menus;
        return num(static_cast<PopupMenuObject&>(self).popup(e.from_script(A(0).to_int()), e.from_script(A(1).to_int())));
    });
    register_method(cls::PopupMenu, "getnumcommands", FN { UNUSED; return num(int(static_cast<PopupMenuObject&>(self).items.size())); });

    // WinampConfig, WinampConfigGroup (gen_ff WinampConfigScriptObject): Winamp's EQ and Video config groups, the only
    // ones skins read (Winamp_Modern: the EQ's band labels, video full screen). Their items have Winamp's defaults:
    // our EQ has Winamp's band frequencies (frequencies = 0, not ISO), and foobar2000 plays no video. An unknown
    // group is null, an unknown item 0 / "". setBool changes the mutable video items for this session (Winamp's
    // write winamp.ini; foobar2000 has no such option to keep).
    register_method(cls::WinampConfig, "getgroup", FN {
        UNUSED;
        const std::string g = to_lower(sa(A(0)));
        if (g == "{72409f84-baf1-4448-8211-d84a30a1591a}") return obj(new WinampConfigGroupObject(&e, "eq"));
        if (g == "{2135e318-6919-4bcf-99d2-62be3fca8fa6}") return obj(new WinampConfigGroupObject(&e, "video"));
        return Value::null_object();
    });
    register_method(cls::WinampConfigGroup, "getbool", FN { UNUSED; return Value::of_bool(winamp_config_value(e, self, sa(A(0))) != 0); });
    register_method(cls::WinampConfigGroup, "getint", FN { UNUSED; return num(winamp_config_value(e, self, sa(A(0)))); });
    register_method(cls::WinampConfigGroup, "getstring", FN { UNUSED; return str(L""); }); // no string items in these groups
    register_method(cls::WinampConfigGroup, "setbool", FN {
        UNUSED;
        const std::string& g = static_cast<WinampConfigGroupObject&>(self).group;
        const std::string item = sa(A(0));
        if (g == "video" && (item == "autoopen" || item == "autoclose" || item == "auto_fs"))
            e.winamp_config[g + "/" + item] = A(1).to_int() != 0;
        return none();
    });

    // ColorMgr, GammaSet, GammaGroup (scolormgr.cpp, sgammaset.cpp, sgammagroup.cpp): the skin's color themes
    register_method(cls::ColorMgr, "getgammaset", FN { UNUSED; return obj(new GammaSetObject(&e, sa(A(0)))); });
    register_method(cls::ColorMgr, "newgammaset", FN { UNUSED; return obj(new GammaSetObject(&e, sa(A(0)))); });
    register_method(cls::ColorMgr, "getnumgammasets", FN { UNUSED; return num(int(e.skin().gamma_sets().size())); });
    register_method(cls::ColorMgr, "enumgammaset", FN {
        UNUSED;
        const auto& sets = e.skin().gamma_sets();
        const int i = A(0).to_int();
        return obj(new GammaSetObject(&e, i >= 0 && i < int(sets.size()) ? sets[i].id : std::string()));
    });
    register_method(cls::ColorMgr, "getcurrentgammaset", FN { UNUSED; return obj(nullptr); }); // Winamp's never makes one (gs stays NULL)
    register_method(cls::GammaSet, "getid", FN { UNUSED; return str(widen(static_cast<GammaSetObject&>(self).id)); });
    // SGammaset::apply: the set becomes the color theme, applied again (its groups' values may have been set)
    register_method(cls::GammaSet, "apply", FN {
        UNUSED;
        const std::string& id = static_cast<GammaSetObject&>(self).id;
        if (e.skin().has_gamma_set(id)) e.set_color_theme(id, true);
        return none();
    });
    register_method(cls::GammaSet, "getgeneralgroup", FN { UNUSED; return obj(new GammaGroupObject(&e, static_cast<GammaSetObject&>(self).id, "general")); });
    register_method(cls::GammaSet, "getgammagroup", FN { UNUSED; return obj(new GammaGroupObject(&e, static_cast<GammaSetObject&>(self).id, sa(A(0)))); });
    register_method(cls::GammaSet, "getnumgammagroups", FN { UNUSED; return num(e.skin().gamma_group_count(static_cast<GammaSetObject&>(self).id)); });
    // enumColorThemeGroup: the n-th group in the skin's order, any n out of range the general group (Ebonite's -1)
    register_method(cls::GammaSet, "enumgammagroup", FN {
        UNUSED;
        const std::string& id = static_cast<GammaSetObject&>(self).id;
        return obj(new GammaGroupObject(&e, id, e.skin().gamma_group_id(id, A(0).to_int())));
    });
    register_method(cls::GammaGroup, "getid", FN { UNUSED; return str(widen(static_cast<GammaGroupObject&>(self).group)); });
    register_method(cls::GammaGroup, "getred", FN { UNUSED; const GammaGroup* g = gamma_of(e, self); return num(g ? g->r : 0); });
    register_method(cls::GammaGroup, "getgreen", FN { UNUSED; const GammaGroup* g = gamma_of(e, self); return num(g ? g->g : 0); });
    register_method(cls::GammaGroup, "getblue", FN { UNUSED; const GammaGroup* g = gamma_of(e, self); return num(g ? g->b : 0); });
    register_method(cls::GammaGroup, "getboost", FN { UNUSED; const GammaGroup* g = gamma_of(e, self); return num(g && g->boost ? 1 : 0); });
    register_method(cls::GammaGroup, "getgray", FN { UNUSED; const GammaGroup* g = gamma_of(e, self); return num(g ? g->gray : 0); });
    // the setters take the argument's raw idata, as Timer.setDelay: a float's bits, a double's low 32 bits
    register_method(cls::GammaGroup, "setred", FN { UNUSED; if (GammaGroup* g = gamma_of(e, self)) g->r = raw_idata(A(0)); return none(); });
    register_method(cls::GammaGroup, "setgreen", FN { UNUSED; if (GammaGroup* g = gamma_of(e, self)) g->g = raw_idata(A(0)); return none(); });
    register_method(cls::GammaGroup, "setblue", FN { UNUSED; if (GammaGroup* g = gamma_of(e, self)) g->b = raw_idata(A(0)); return none(); });
    register_method(cls::GammaGroup, "setboost", FN { UNUSED; if (GammaGroup* g = gamma_of(e, self)) g->boost = raw_idata(A(0)) != 0; return none(); });
    register_method(cls::GammaGroup, "setgray", FN { UNUSED; if (GammaGroup* g = gamma_of(e, self)) g->gray = raw_idata(A(0)); return none(); });

    // Config
    // Winamp's own config items don't exist here; hand out empty ones so scripts keep working.
    register_method(cls::Config, "getitem", FN { UNUSED; return obj(config_item(e, A(0).s, true)); });
    register_method(cls::Config, "getitembyguid", FN { UNUSED; return obj(config_item(e, A(0).s, true)); });
    register_method(cls::Config, "newitem", FN { UNUSED; return obj(config_item(e, A(0).s, true, A(1).s)); });
    register_method(cls::ConfigItem, "getattribute", FN {
        UNUSED;
        auto& item = static_cast<ConfigItemObject&>(self);
        if (ConfigAttributeObject* a0 = item.find(A(0).s)) return obj(a0);
        // ConfigItemObject::getAttribute finds only registered attributes: gen_ff's Playlist Editor item has just
        // Shuffle and Repeat (evolver asks it for "Crossfade": null in Winamp, so its crossfade LED keeps the
        // XML's alpha)
        if (_wcsicmp(item.ident().c_str(), L"{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}") == 0 &&
            _wcsicmp(A(0).s.c_str(), L"shuffle") != 0 && _wcsicmp(A(0).s.c_str(), L"repeat") != 0)
            return obj(nullptr);
        Ref<ConfigAttributeObject> at(new ConfigAttributeObject(&e, &item, A(0).s));
        item.attrs.push_back(at);
        return obj(at.get());
    });
    register_method(cls::ConfigItem, "newattribute", FN {
        UNUSED;
        auto& item = static_cast<ConfigItemObject&>(self);
        if (ConfigAttributeObject* a0 = item.find(A(0).s)) {
            // set by a script through an earlier getAttribute: null in Winamp, so that set did nothing; the stored
            // value or this default, announced (Kitties' notifier preferences: timecontrol.maki writes the hold
            // time it read, 0, before notifier.maki declares it with 2000; Winamp shows 2.0s)
            if (!a0->declared && a0->set_undeclared) {
                a0->declared = true;
                a0->set_undeclared = false;
                a0->set(a0->loaded.empty() ? A(1).s : a0->loaded, true);
                return obj(a0);
            }
            // one only an earlier getAttribute made (null in Winamp, where skin.xml's <scripts> load before the
            // windows' scripts that read it): its default as nothing is stored (The_Submachine_Gun's makeConfigs.maki
            // "Fire Animation" 1, read by its player's flamecontrol.maki: the fire at a track's start)
            if (!a0->declared && a0->data.empty()) a0->data = A(1).s;
            a0->declared = true;
            e.sync_cfg_sliders(a0->key());
            return obj(a0);
        }
        Ref<ConfigAttributeObject> at(new ConfigAttributeObject(&e, &item, A(0).s));
        if (at->data.empty()) at->data = A(1).s;
        at->declared = true;
        item.attrs.push_back(at);
        // cfgattrib= sliders made before it (Resurgence's notifier hold time, built before its attribs script
        // declares it with 2000; Winamp loads that script first): their value now
        e.sync_cfg_sliders(at->key());
        return obj(at.get());
    });
    register_method(cls::ConfigItem, "getname", FN { UNUSED; return str(static_cast<ConfigItemObject&>(self).name); });
    register_method(cls::ConfigItem, "getguid", FN { UNUSED; return str(static_cast<ConfigItemObject&>(self).ident()); });
    register_method(cls::ConfigAttribute, "setdata", FN { UNUSED; static_cast<ConfigAttributeObject&>(self).set(A(0).s, true); return none(); });
    register_method(cls::ConfigAttribute, "getdata", FN { UNUSED; return str(static_cast<ConfigAttributeObject&>(self).get()); });
    register_method(cls::ConfigAttribute, "getparentitem", FN { UNUSED; return obj(static_cast<ConfigAttributeObject&>(self).item); });
    register_method(cls::ConfigAttribute, "getattributename", FN { UNUSED; return str(static_cast<ConfigAttributeObject&>(self).name); });
}

} // namespace

void register_all_methods() {
    static bool done = false;
    if (done) return;
    done = true;
    register_system();
    register_object();
    register_widgets();
    register_utility();
}

} // namespace wsz::modern
