#include "modern/maki_classes.h"
#include "modern/xml.h"

#include <cwchar>
#include <map>
#include <set>
#include <unordered_map>

namespace wsz::modern {

namespace {

const ClassInfo g_classes[] = {
#define MAKI_CLASS_ENTRY(name, g1, g2, g3, b0, b1, b2, b3, b4, b5, b6, b7, parent) {#name, {g1, g2, g3, {b0, b1, b2, b3, b4, b5, b6, b7}}, parent},
    MAKI_CLASSES(MAKI_CLASS_ENTRY)
#undef MAKI_CLASS_ENTRY
};

const MethodSig g_sigs[] = {
#define MAKI_SIG_ENTRY(c, name, ret, n) {c, name, VType::ret, n},
    MAKI_METHODS(MAKI_SIG_ENTRY)
#undef MAKI_SIG_ENTRY
};

struct Key {
    ClassId c;
    std::string name;
    bool operator<(const Key& k) const { return c != k.c ? c < k.c : name < k.name; }
};

std::map<Key, const MethodSig*>& sig_map() {
    static std::map<Key, const MethodSig*> m = [] {
        std::map<Key, const MethodSig*> r;
        for (const auto& s : g_sigs) r.emplace(Key{s.cls, s.name}, &s);
        return r;
    }();
    return m;
}

std::map<Key, NativeFn>& native_map() {
    static std::map<Key, NativeFn> m;
    return m;
}

} // namespace

const ClassInfo& class_info(ClassId c) { return g_classes[c]; }

ClassId class_by_guid(const GUID& g) {
    for (ClassId i = 0; i < cls::count_; ++i)
        if (IsEqualGUID(g_classes[i].guid, g)) return i;
    return -1;
}

ClassId class_by_name(std::string_view name) {
    for (ClassId i = 0; i < cls::count_; ++i)
        if (iequals(g_classes[i].name, name)) return i;
    return -1;
}

bool class_derives(ClassId c, ClassId base) {
    if (base < 0 || base == cls::Object) return true;
    for (int guard = 0; c >= 0 && guard < 32; ++guard) {
        if (c == base) return true;
        c = g_classes[c].parent;
    }
    return false;
}

const MethodSig* find_signature(ClassId c, std::string_view lname) {
    auto& m = sig_map();
    for (int guard = 0; c >= 0 && guard < 32; ++guard) {
        auto it = m.find(Key{c, std::string(lname)});
        if (it != m.end()) return it->second;
        c = g_classes[c].parent;
    }
    return nullptr;
}

void register_method(ClassId c, const char* lname, NativeFn fn) { native_map()[Key{c, lname}] = fn; }

namespace {
std::set<std::pair<ClassId, std::string>>& noop_set() {
    static std::set<std::pair<ClassId, std::string>> s;
    return s;
}
} // namespace

void register_noop(ClassId c, const char* lname, NativeFn fn) {
    register_method(c, lname, fn);
    noop_set().emplace(c, lname);
}

// The implementation a call reaches (find_method's class walk), or for a method declared on a parent, any
// descendant's (as method_implemented): a no-op there.
bool method_noop(ClassId c, std::string_view lname) {
    const auto& s = noop_set();
    for (ClassId a = c, guard = 0; a >= 0 && guard < 32; a = g_classes[a].parent, ++guard) {
        if (s.count({a, std::string(lname)})) return true;
        if (native_map().count(Key{a, std::string(lname)})) return false;
    }
    for (const auto& [k, n] : s) {
        if (n != lname) continue;
        for (ClassId a = k, guard = 0; a >= 0 && guard < 32; a = g_classes[a].parent, ++guard)
            if (a == c) return true;
    }
    return false;
}

NativeFn find_method(ClassId c, std::string_view lname) {
    auto& m = native_map();
    for (int guard = 0; c >= 0 && guard < 32; ++guard) {
        auto it = m.find(Key{c, std::string(lname)});
        if (it != m.end()) return it->second;
        c = g_classes[c].parent;
    }
    return nullptr;
}

bool method_implemented(ClassId c, std::string_view lname) {
    if (find_method(c, lname)) return true;
    for (const auto& [k, fn] : native_map()) {
        if (k.name != lname) continue;
        for (ClassId a = k.c, guard = 0; a >= 0 && guard < 32; a = g_classes[a].parent, ++guard)
            if (a == c) return true;
    }
    return false;
}

// --- Value / ScriptObject -----------------------------------------------------------------------

int Value::to_int() const {
    switch (type) {
    case VType::Int: return i;
    case VType::Bool: return i ? 1 : 0;
    case VType::Float: return static_cast<int>(f);
    case VType::Double: return static_cast<int>(d);
    case VType::String: return static_cast<int>(std::wcstol(s.c_str(), nullptr, 10));
    default: return 0;
    }
}

double Value::to_double() const {
    switch (type) {
    case VType::Int: return i;
    case VType::Bool: return i ? 1 : 0;
    case VType::Float: return f;
    case VType::Double: return d;
    case VType::String: return std::wcstod(s.c_str(), nullptr);
    default: return 0;
    }
}

bool Value::to_bool() const {
    switch (type) {
    case VType::Int:
    case VType::Bool: return i != 0;
    case VType::Float: return f != 0;
    case VType::Double: return d != 0;
    case VType::String:
        if (_wcsicmp(s.c_str(), L"false") == 0 || _wcsicmp(s.c_str(), L"f") == 0) return false;
        if (_wcsicmp(s.c_str(), L"true") == 0 || _wcsicmp(s.c_str(), L"t") == 0) return true;
        return std::wcstol(s.c_str(), nullptr, 10) != 0;
    default: return o && o->alive();
    }
}

std::wstring Value::to_string() const {
    wchar_t buf[64];
    switch (type) {
    case VType::Int:
    case VType::Bool: return std::to_wstring(i);
    case VType::Float: swprintf(buf, 64, L"%f", f); return buf;
    case VType::Double: swprintf(buf, 64, L"%f", d); return buf;
    case VType::String: return s;
    default: return {};
    }
}

bool ScriptObject::is_a(ClassId c) const { return class_derives(m_class, c); }
const char* ScriptObject::class_name() const { return m_class >= 0 ? g_classes[m_class].name : "Object"; }

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace wsz::modern
