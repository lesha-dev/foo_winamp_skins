#include "modern/script.h"
#include "modern/engine.h"

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <stdexcept>

namespace wsz::modern {

namespace {

constexpr int class_id_base = 0x100;
constexpr int member_var_base = 0x40000000; // Script::m_members' slots
constexpr int max_steps = 20'000'000; // per top-level event: guards against endless loops
constexpr int max_depth = 64;         // nested events (an event handler triggering another)
// Events nested across all scripts under one outermost event: a cascade that branches (ABPlayer loads
// TrebleSlider.maki twice on one slider: onSetPosition -> setEqBand -> onEqBandChanged in both copies -> setPosition
// twice -> ...) stays within each script's max_depth yet never ends; Winamp recurses until its stack overflows.
// Past max_cascade nested runs, the cascade's further events are dropped.
constexpr long max_cascade = 10'000;
thread_local int t_nest = 0;      // events running, all scripts
thread_local long t_cascade = 0;  // nested runs since the outermost event started

enum Op : uint8_t {
    op_nop = 0x00,
    op_push = 0x01,
    op_popi = 0x02,
    op_pop = 0x03,
    op_cmpeq = 0x08,
    op_cmpne = 0x09,
    op_cmpa = 0x0A,
    op_cmpae = 0x0B,
    op_cmpb = 0x0C,
    op_cmpbe = 0x0D,
    op_jiz = 0x10,
    op_jnz = 0x11,
    op_jmp = 0x12,
    op_callm = 0x18,
    op_callc = 0x19,
    op_ret = 0x20,
    op_retf = 0x21,
    op_cmplt = 0x28,
    op_set = 0x30,
    op_incs = 0x38,
    op_decs = 0x39,
    op_incp = 0x3A,
    op_decp = 0x3B,
    op_add = 0x40,
    op_sub = 0x41,
    op_mul = 0x42,
    op_div = 0x43,
    op_mod = 0x44,
    op_and = 0x48,
    op_or = 0x49,
    op_not = 0x4A,
    op_bnot = 0x4B,
    op_neg = 0x4C,
    op_xor = 0x4D,
    op_land = 0x50,
    op_lor = 0x51,
    op_shl = 0x58,
    op_shr = 0x59,
    op_new = 0x60,
    op_delete = 0x61,
    op_umv = 0x68,
    op_umc = 0x69,
    op_callm2 = 0x70,
};

class Reader {
public:
    Reader(const std::vector<uint8_t>& d) : m_d(d) {}
    template <class T>
    T get() {
        if (m_p + sizeof(T) > m_d.size()) throw std::runtime_error("truncated script");
        T v;
        std::memcpy(&v, m_d.data() + m_p, sizeof(T));
        m_p += sizeof(T);
        return v;
    }
    std::string str(size_t n) {
        if (m_p + n > m_d.size()) throw std::runtime_error("truncated script");
        std::string s(reinterpret_cast<const char*>(m_d.data() + m_p), n);
        m_p += n;
        return s;
    }
    void skip(size_t n) {
        if (m_p + n > m_d.size()) throw std::runtime_error("truncated script");
        m_p += n;
    }
    size_t pos() const { return m_p; }

private:
    const std::vector<uint8_t>& m_d;
    size_t m_p = 0;
};

// Basic numeric type of a value for arithmetic.
bool is_num(VType t) { return t == VType::Int || t == VType::Float || t == VType::Double || t == VType::Bool; }

int compare_values(const Value& a, const Value& b) {
    switch (a.type) {
    case VType::Bool:
    case VType::Int: {
        const int x = a.type == VType::Bool ? (a.i != 0) : a.i;
        const int y = a.type == VType::Bool ? (b.to_bool() ? 1 : 0) : b.to_int();
        return x < y ? -1 : x > y ? 1 : 0;
    }
    case VType::Float: {
        const float x = a.f, y = b.to_float();
        return x < y ? -1 : x > y ? 1 : 0;
    }
    case VType::Double: {
        const double x = a.d, y = b.to_double();
        return x < y ? -1 : x > y ? 1 : 0;
    }
    case VType::String: {
        const int r = std::wcscmp(a.s.c_str(), b.type == VType::String ? b.s.c_str() : L"");
        return r < 0 ? -1 : r > 0 ? 1 : 0;
    }
    default: return a.obj() == b.obj() ? 0 : 1;
    }
}

bool values_equal(const Value& a, const Value& b) {
    switch (a.type) {
    case VType::Int: return a.i == b.to_int();
    case VType::Float: return a.f == b.to_float();
    case VType::Double: return a.d == b.to_double();
    case VType::Bool: return (a.i != 0) == b.to_bool();
    case VType::String:
        if (b.type == VType::String) return a.s == b.s;
        return false;
    default: {
        ScriptObject* x = a.obj();
        ScriptObject* y = b.obj();
        if (x && !x->alive()) x = nullptr;
        if (y && !y->alive()) y = nullptr;
        return x == y;
    }
    }
}

// Converts a value to a variable's declared type.
Value convert(const Value& v, VType t) {
    switch (t) {
    case VType::Int: return Value::of_int(v.to_int());
    case VType::Bool: return Value::of_bool(v.to_bool());
    case VType::Float: return Value::of_float(v.to_float());
    case VType::Double: return Value::of_double(v.to_double());
    case VType::String: return Value::of_string(v.type == VType::String ? v.s : v.to_string());
    default: {
        Value r = Value::null_object();
        if (v.type == VType::Object || v.type == VType::Any || v.type == VType::Void) {
            r.o = v.o;
            r.null_ours = v.null_ours;
        }
        return r;
    }
    }
}

} // namespace

Script::Script(Engine& e, const std::vector<uint8_t>& data, std::string name) : m_engine(e), m_name(std::move(name)) {
    if (data.size() < 8 || data[0] != 'F' || data[1] != 'G' || data[2] != 3 || data[3] != 4)
        throw std::runtime_error("not a compiled MAKI script");
    const int version = data[4];
    if (version < 0x15) throw std::runtime_error("unsupported MAKI version (too old)");
    if (version > 0x17) throw std::runtime_error("unsupported MAKI version (too new)");
    Reader r(data);
    r.skip(8);

    m_old_format = version == 0x15;
    if (m_old_format) {
        // the fixed class numbers 7..34 of MAKI 0x15, by the names Winamp's VCPU translates them to (ours for
        // SystemObject and Popup); names Winamp registers no class for (Image, SBitList, ...) stay -1 there too
        for (const char* n : {"Object", "System", "Container", "Layout", "Button", "Slider", "Text", "Image", "Anim",
                              "Vis", "Component", "ToggleButton", "Timer", "Layer", "GuiObject", "AnimatedLayer", "Browser",
                              "Edit", "Map", "PopupMenu", "Title", "ComponentBucket", "Status", "Region", "Wac", "List",
                              "SBitList", "SEqVis"})
            m_types.push_back(class_by_name(n));
    } else {
        const int ntypes = r.get<int32_t>();
        if (ntypes < 0 || ntypes > 4096) throw std::runtime_error("bad type table");
        for (int i = 0; i < ntypes; ++i) {
            const GUID g = r.get<GUID>();
            m_types.push_back(class_by_guid(g));
        }
    }
    auto resolve_type = [&](int t) -> ClassId {
        if (t >= class_id_base && t < 0x10000) {
            const int idx = t - class_id_base;
            return idx < (int)m_types.size() ? m_types[idx] : -1;
        }
        return -1;
    };

    const int ndlf = r.get<int32_t>();
    if (ndlf < 0 || ndlf > 65536) throw std::runtime_error("bad function table");
    for (int i = 0; i < ndlf; ++i) {
        const int type = old_type(r.get<int32_t>());
        const uint16_t len = r.get<uint16_t>();
        Dlf d;
        d.name = to_lower(r.str(len));
        d.cls = resolve_type(type);
        d.sig = d.cls >= 0 ? find_signature(d.cls, d.name) : nullptr;
        if (d.cls == cls::PlEdit && d.name == "getnumtracks") m_walks_playlist = true;
        m_dlfs.push_back(std::move(d));
    }

    const int nvars = r.get<int32_t>();
    if (nvars < 0 || nvars > 1 << 20) throw std::runtime_error("bad variable table");
    std::vector<int> raw_types(nvars);
    for (int i = 0; i < nvars; ++i) {
        const int type = old_type(r.get<int32_t>());
        uint8_t raw[8];
        for (auto& b : raw) b = r.get<uint8_t>();
        r.get<uint8_t>(); // transient
        const bool is_static = version >= 0x17 && r.get<uint8_t>() != 0;
        raw_types[i] = type;
        Var v;
        if (type >= 0x10000) {
            v.class_var = type - 0x10000;
            v.decl = VType::Object;
        } else if (type >= class_id_base) {
            v.decl = VType::Object;
            v.cls = resolve_type(type);
        } else {
            v.decl = type <= 8 ? static_cast<VType>(type) : VType::Int;
        }
        int32_t iv;
        float fv;
        std::memcpy(&iv, raw, 4);
        std::memcpy(&fv, raw, 4);
        switch (v.decl) {
        case VType::Int: v.v = Value::of_int(iv); break;
        case VType::Bool: v.v = Value::of_bool(iv != 0); break;
        case VType::Float: v.v = Value::of_float(fv); break;
        case VType::Double: v.v = Value::of_double(fv); break;
        case VType::String: v.v = Value::of_string({}); break;
        case VType::Void:
        case VType::Event:
        case VType::Any: v.v = Value::of_int(iv); v.decl = VType::Any; break;
        default:
            v.v = Value::null_object();
            // Predeclared singletons (Config, WinampConfig, ...) are created with the script.
            if (is_static && v.cls >= 0 && v.cls != cls::System) v.v.o = m_engine.instantiate(v.cls, this);
            break;
        }
        m_vars.push_back(std::move(v));
    }
    // Script-defined classes: mark the class variables and resolve their native base class.
    for (int i = 0; i < nvars; ++i) {
        int cv = m_vars[i].class_var;
        for (int guard = 0; cv >= 0 && cv < nvars && guard < 32; ++guard) {
            m_vars[cv].is_class = true;
            if (m_vars[i].cls < 0 && m_vars[cv].cls >= 0) m_vars[i].cls = m_vars[cv].cls;
            cv = m_vars[cv].class_var;
        }
    }

    const int nstrings = r.get<int32_t>();
    for (int i = 0; i < nstrings; ++i) {
        const int var = r.get<int32_t>();
        const uint16_t len = r.get<uint16_t>();
        std::string s = r.str(len);
        if (var >= 0 && var < nvars) m_vars[var].v = Value::of_string(widen(s));
    }

    const int nevents = r.get<int32_t>();
    for (int i = 0; i < nevents; ++i) {
        Event ev;
        ev.var = r.get<int32_t>();
        ev.dlf = r.get<int32_t>();
        ev.offset = r.get<int32_t>();
        if (ev.var < 0 || ev.var >= nvars || ev.dlf < 0 || ev.dlf >= ndlf || ev.offset < 0)
            throw std::runtime_error("bad event table");
        m_events.push_back(ev);
    }

    const int codesize = r.get<int32_t>();
    if (codesize < 0 || r.pos() + codesize > data.size()) throw std::runtime_error("bad code block");
    m_code.assign(data.begin() + r.pos(), data.begin() + r.pos() + codesize);
}

Script::~Script() = default;

void Script::set_system(ScriptObject* s) {
    m_system = s;
    for (auto& v : m_vars) {
        if (v.decl == VType::Object && v.cls == cls::System && !v.is_class) v.v.o = s;
    }
}

bool Script::listens(std::string_view lname) const {
    for (const auto& ev : m_events)
        if (m_dlfs[ev.dlf].name == lname) return true;
    return false;
}

bool Script::holds(const Var& var, ScriptObject* obj) const { return var.v.o.get() == obj; }

void Script::drop_references(ScriptObject* obj) {
    for (auto& v : m_vars)
        if (v.v.o.get() == obj) v.v.o = nullptr;
}

void Script::release_objects() {
    for (auto& v : m_vars) v.v.o = nullptr;
    m_stack.clear();
}

Value Script::fire(ScriptObject* obj, std::string_view lname, const Value* args, int nargs, bool* handled) {
    Value ret = Value::of_int(0);
    if (disabled || !obj) return ret;
    m_complete = false;
    // A variable runs only its first handler for an event, as Winamp's VCPU finds it
    // (ScriptObjectI::getEventForVar): a second onScriptLoaded in the same script never runs.
    std::vector<int> ran;
    for (const auto& ev : m_events) {
        if (m_dlfs[ev.dlf].name != lname) continue;
        if (std::find(ran.begin(), ran.end(), ev.var) != ran.end()) continue;
        const Var& target = m_vars[ev.var];
        bool match = false;
        if (target.is_class) {
            // Handler on a script-defined class: runs for objects in variables of that class.
            for (size_t i = 0; i < m_vars.size() && !match; ++i) {
                const Var& v = m_vars[i];
                if (v.is_class || v.v.o.get() != obj) continue;
                for (int cv = v.class_var, guard = 0; cv >= 0 && guard < 32; cv = m_vars[cv].class_var, ++guard) {
                    if (cv == ev.var) {
                        match = true;
                        break;
                    }
                }
            }
            if (match) m_vars[ev.var].v.o = obj;
        } else {
            match = holds(target, obj);
        }
        if (!match) continue;
        ran.push_back(ev.var);
        if (handled) *handled = true;
        // Pass exactly the declared number of parameters: handlers pop them.
        const MethodSig* sig = m_dlfs[ev.dlf].sig;
        if (sig && sig->nparams != nargs) {
            Value padded[16];
            const int np = std::min(sig->nparams, 16);
            for (int k = 0; k < np; ++k) padded[k] = k < nargs ? args[k] : Value::of_int(0);
            ret = run(ev.offset, padded, np);
        } else {
            ret = run(ev.offset, args, nargs);
        }
        if (disabled || m_complete) break;
    }
    return ret;
}

bool Script::handles(ScriptObject* obj, std::string_view lname) const {
    if (disabled || !obj) return false;
    for (const auto& ev : m_events) {
        if (m_dlfs[ev.dlf].name != lname) continue;
        const Var& target = m_vars[ev.var];
        if (!target.is_class) {
            if (holds(target, obj)) return true;
            continue;
        }
        for (size_t i = 0; i < m_vars.size(); ++i) { // as fire: a variable of the script-defined class (or one derived)
            const Var& v = m_vars[i];
            if (v.is_class || v.v.o.get() != obj) continue;
            for (int cv = v.class_var, guard = 0; cv >= 0 && guard < 32; cv = m_vars[cv].class_var, ++guard)
                if (cv == ev.var) return true;
        }
    }
    return false;
}

Script::Var* Script::var_at(int var) {
    if (var >= member_var_base) return var - member_var_base < (int)m_members.size() ? &m_members[size_t(var - member_var_base)] : nullptr;
    return var >= 0 && var < (int)m_vars.size() ? &m_vars[size_t(var)] : nullptr;
}

void Script::assign(int var, const Value& v) {
    Var* tp = var_at(var);
    if (!tp) return;
    Var& t = *tp;
    if (t.decl == VType::Any) {
        t.v = v;
        return;
    }
    Value c = convert(v, t.decl);
    if (t.decl == VType::Object && c.o) {
        if (!c.o->alive()) {
            c.o = nullptr;
        } else if (t.cls >= 0 && !c.o->is_a(t.cls)) {
            // VCPU::assign: not of the variable's class, the object is asked for one that is (vcpu_getInterfaceObject:
            // an embed_xui group's embedded object, e.g. a notifier's Slider var = findObject on a Wasabi:HSlider), else null
            auto* g = dynamic_cast<GuiObject*>(c.o.get());
            GuiObject* inner = g ? g->embedded_object() : nullptr;
            c.o = inner && inner->alive() && inner->is_a(t.cls) ? inner : nullptr;
            // nothing of that class: Winamp's null too, unless the object was one of our stand-ins for it
            if (!c.o) c.null_ours = dynamic_cast<WasabiObject*>(g) || dynamic_cast<Placeholder*>(g);
        }
    }
    t.v = std::move(c);
}

int Script::old_type(int t) const {
    return m_old_format && t >= 7 && t < 0x10000 ? class_id_base + (t - 7) : t;
}

void Script::instantiate(int type) {
    ClassId c = -1;
    int t = m_old_format && type >= 7 && type < 0x10000 ? type - 7 : type; // "new": a type index (old: n - 7)
    for (int guard = 0; t >= 0x10000 && guard < 32; ++guard) {
        const int cv = t - 0x10000;
        if (cv >= (int)m_vars.size()) break;
        if (m_vars[cv].cls >= 0) {
            c = m_vars[cv].cls;
            break;
        }
        t = m_vars[cv].class_var >= 0 ? m_vars[cv].class_var + 0x10000 : -1;
    }
    if (c < 0 && t >= 0 && t < (int)m_types.size()) c = m_types[t];
    ScriptObject* o = c >= 0 ? m_engine.instantiate(c, this) : nullptr;
    m_stack.push_back({Value::of_object(o), -1});
}

std::vector<std::pair<ClassId, std::string>> Script::event_handlers() const {
    const Reach r = reach();
    std::vector<std::pair<ClassId, std::string>> out;
    for (size_t i = 0; i < m_events.size(); ++i) {
        const Event& ev = m_events[i];
        const Var& v = m_vars[ev.var];
        if (v.is_class || v.class_var >= 0 || !r.handlers[i]) continue;
        out.emplace_back(m_dlfs[ev.dlf].cls >= 0 ? m_dlfs[ev.dlf].cls : v.cls, m_dlfs[ev.dlf].name);
    }
    return out;
}

std::vector<std::pair<ClassId, std::string>> Script::imported_methods() const {
    std::vector<std::pair<ClassId, std::string>> out;
    for (const auto& d : m_dlfs)
        // events: on*, and Layer's fx_on* callbacks
        if (d.cls >= 0 && d.name.compare(0, 2, "on") != 0 && d.name.compare(0, 5, "fx_on") != 0) out.emplace_back(d.cls, d.name);
    return out;
}

Script::Reach Script::reach() const {
    // From the handlers that can run (on System, on objects the script gets at load, on script-defined
    // classes; then on every variable the code that runs uses), the code read as run() reads it: both ways
    // of a branch, into a function and back. Code nothing reaches (an included library's unused functions)
    // and handlers on variables nothing sets count neither.
    Reach r;
    r.handlers.assign(m_events.size(), false);
    r.called.assign(m_dlfs.size(), false);
    std::vector<bool> used(m_vars.size()), seen(m_code.size());
    const uint8_t* code = m_code.data();
    const size_t size = m_code.size();
    auto rd32 = [&](size_t at) {
        int32_t v = 0;
        if (at + 4 <= size) std::memcpy(&v, code + at, 4);
        return v;
    };
    std::vector<size_t> todo;
    auto walk = [&]() {
        while (!todo.empty()) {
            size_t ip = todo.back();
            todo.pop_back();
            while (ip < size && !seen[ip]) {
                seen[ip] = true;
                const uint8_t op = code[ip++];
                bool stop = false;
                switch (op) {
                case op_push: case op_pop: {
                    const int v = rd32(ip);
                    if (v >= 0 && v < int(used.size())) used[v] = true;
                    ip += 4;
                    break;
                }
                case op_new: case op_umv: ip += 4; break;
                case op_jiz: case op_jnz: case op_jmp: case op_callc: {
                    const size_t to = ip + 4 + rd32(ip);
                    ip += 4;
                    if (to < size) todo.push_back(to);
                    stop = op == op_jmp;
                    break;
                }
                case op_callm: {
                    const int id = rd32(ip);
                    ip += 4;
                    if ((static_cast<uint32_t>(rd32(ip)) & 0xFFFF0000u) == 0xFFFF0000u && ip + 4 <= size) ip += 4; // parameter count
                    if (id >= 0 && id < int(r.called.size())) r.called[id] = true;
                    break;
                }
                case op_callm2: {
                    const int id = rd32(ip);
                    ip += 5;
                    if (id >= 0 && id < int(r.called.size())) r.called[id] = true;
                    break;
                }
                case op_ret: case op_retf: stop = true; break;
                case op_nop: case op_popi: case op_cmpeq: case op_cmpne: case op_cmpa: case op_cmpae: case op_cmpb:
                case op_cmpbe: case op_cmplt: case op_set: case op_incs: case op_decs: case op_incp:
                case op_decp: case op_add: case op_sub: case op_mul: case op_div: case op_mod: case op_and: case op_or: case op_not:
                case op_bnot: case op_neg: case op_xor: case op_land: case op_lor: case op_shl: case op_shr: case op_delete:
                    break;
                default: stop = true; // an opcode run() doesn't know
                }
                if (stop) break;
            }
        }
    };
    for (bool more = true; more;) {
        more = false;
        for (size_t i = 0; i < m_events.size(); ++i) {
            if (r.handlers[i]) continue;
            const Event& ev = m_events[i];
            const Var& v = m_vars[ev.var];
            if (v.cls == cls::System || v.is_class || v.class_var >= 0 || v.v.o || used[ev.var]) {
                r.handlers[i] = more = true;
                if (ev.offset >= 0 && size_t(ev.offset) < size) todo.push_back(size_t(ev.offset));
            }
        }
        walk();
    }
    return r;
}

std::vector<std::pair<ClassId, std::string>> Script::called_methods() const {
    const Reach r = reach();
    std::vector<std::pair<ClassId, std::string>> out;
    for (size_t i = 0; i < m_dlfs.size(); ++i)
        if (r.called[i] && m_dlfs[i].cls >= 0) out.emplace_back(m_dlfs[i].cls, m_dlfs[i].name);
    return out;
}

void Script::call_method(int dlf, int nparams) {
    if (dlf < 0 || dlf >= (int)m_dlfs.size()) throw std::runtime_error("bad function index");
    Dlf& d = m_dlfs[dlf];
    const int n = nparams >= 0 ? nparams : (d.sig ? d.sig->nparams : 0);
    if ((int)m_stack.size() < n + 1) throw std::runtime_error("stack underflow");
    Value args[16];
    const int na = n < 16 ? n : 16;
    for (int i = 0; i < n; ++i) {
        Slot s = std::move(m_stack.back());
        m_stack.pop_back();
        if (i < na) args[i] = std::move(s.v);
    }
    Slot self = std::move(m_stack.back());
    m_stack.pop_back();
    m_engine.set_self_null_ours(self.v.null_ours);
    m_engine.set_walks_playlist(m_walks_playlist);
    Value r = m_engine.call(this, self.v.obj(), d.cls, d.name, d.sig, args, na);
    m_stack.push_back({std::move(r), -1});
}

Value Script::run(int offset, const Value* args, int nargs) {
    if (m_depth >= max_depth) return Value::of_int(0);
    if (t_nest > 0 && ++t_cascade > max_cascade) return Value::of_int(0);
    ++m_depth;
    ++t_nest;
    struct DepthGuard {
        int& d;
        ~DepthGuard() {
            --d;
            if (--t_nest == 0) t_cascade = 0;
        }
    } guard{m_depth};

    const size_t base = m_stack.size();
    // First argument on top.
    for (int k = nargs; k-- > 0;) m_stack.push_back({args[k], -1});
    std::vector<size_t> calls;
    size_t ip = static_cast<size_t>(offset);
    const uint8_t* code = m_code.data();
    const size_t size = m_code.size();
    int steps = 0;

    auto rd32 = [&]() -> int32_t {
        if (ip + 4 > size) throw std::runtime_error("code overrun");
        int32_t v;
        std::memcpy(&v, code + ip, 4);
        ip += 4;
        return v;
    };
    auto pop = [&]() -> Slot {
        if (m_stack.size() <= base - (base > 0 ? 0 : 0) && m_stack.empty()) throw std::runtime_error("stack underflow");
        if (m_stack.empty()) throw std::runtime_error("stack underflow");
        Slot s = std::move(m_stack.back());
        m_stack.pop_back();
        return s;
    };
    auto push = [&](Value v, int var = -1) { m_stack.push_back({std::move(v), var}); };

    try {
        for (;;) {
            if (++steps > max_steps) throw std::runtime_error("script runs too long");
            if (ip >= size) throw std::runtime_error("code overrun");
            const uint8_t op = code[ip++];
            switch (op) {
            case op_nop: break;
            case op_push: {
                const int id = rd32();
                if (id < 0 || id >= (int)m_vars.size()) throw std::runtime_error("bad variable");
                push(m_vars[id].v, id);
                break;
            }
            case op_popi: pop(); break;
            case op_pop: {
                const int id = rd32();
                Slot s = pop();
                assign(id, s.v);
                break;
            }
            case op_set: {
                Slot v2 = pop();
                Slot v1 = pop();
                assign(v1.var, v2.v);
                const Var* t = var_at(v1.var);
                push(t ? t->v : v2.v);
                break;
            }
            case op_cmpeq:
            case op_cmpne:
            case op_cmpa:
            case op_cmpae:
            case op_cmpb:
            case op_cmpbe: {
                Slot v2 = pop();
                Slot v1 = pop();
                bool r;
                if (op == op_cmpeq) r = values_equal(v1.v, v2.v);
                else if (op == op_cmpne) r = !values_equal(v1.v, v2.v);
                else {
                    const int c = compare_values(v1.v, v2.v);
                    r = op == op_cmpa ? c > 0 : op == op_cmpae ? c >= 0 : op == op_cmpb ? c < 0 : c <= 0;
                }
                push(Value::of_int(r ? 1 : 0));
                break;
            }
            case op_jiz:
            case op_jnz: {
                const int shift = rd32();
                Slot v = pop();
                // VCPU's OPCODE_JIZ/JNZ test the value's data word: a string's is its pointer, set whatever the text
                // (Prakrit's glowbutton.maki: `if (name = "param")`, an assignment, passes on every attribute's value as
                // the button's param, the last its own "presets"); empty taken as null, as by op_not
                const bool zero = v.v.type == VType::String ? v.v.s.empty() : !v.v.to_bool();
                if ((op == op_jiz) == zero) ip += shift;
                break;
            }
            case op_jmp: {
                const int shift = rd32();
                ip += shift;
                break;
            }
            case op_callm: {
                const int id = rd32();
                int np = -1;
                if (ip + 4 <= size) {
                    int32_t marker;
                    std::memcpy(&marker, code + ip, 4);
                    if ((static_cast<uint32_t>(marker) & 0xFFFF0000u) == 0xFFFF0000u) {
                        ip += 4;
                        np = marker & 0xFFFF;
                    }
                }
                call_method(id, np);
                if (disabled) return Value::of_int(0);
                break;
            }
            case op_callm2: {
                const int id = rd32();
                if (ip >= size) throw std::runtime_error("code overrun");
                const int np = code[ip++];
                call_method(id, np);
                if (disabled) return Value::of_int(0);
                break;
            }
            case op_callc: {
                const int shift = rd32();
                if (calls.size() > 1024) throw std::runtime_error("call stack overflow");
                calls.push_back(ip);
                ip += shift;
                break;
            }
            case op_ret:
            case op_retf: {
                if (calls.empty()) {
                    Value r = m_stack.size() > base ? pop().v : Value::of_int(0);
                    m_stack.resize(base);
                    return r;
                }
                ip = calls.back();
                calls.pop_back();
                break;
            }
            case op_cmplt: m_complete = true; break;
            case op_not: {
                Slot v = pop();
                // VCPU's OPCODE_NOT: a string is "false" only when null or empty (no number parsing), so
                // `if (!getParam())` tests for a missing param.
                push(Value::of_bool(v.v.type == VType::String ? v.v.s.empty() : !v.v.to_bool()));
                break;
            }
            case op_incs:
            case op_decs:
            case op_incp:
            case op_decp: {
                Slot v = pop();
                const int delta = (op == op_incs || op == op_incp) ? 1 : -1;
                Value n = v.v;
                switch (n.type) {
                case VType::Bool: n.i = delta > 0 ? 1 : 0; break;
                case VType::Int: n.i += delta; break;
                case VType::Float: n.f += delta; break;
                case VType::Double: n.d += delta; break;
                default: break;
                }
                if (v.var >= 0) assign(v.var, n);
                push(op == op_incs || op == op_decs ? v.v : n);
                break;
            }
            case op_add: {
                Slot v2 = pop();
                Slot v1 = pop();
                if (v2.v.type == VType::String || v1.v.type == VType::String) {
                    std::wstring s = v1.v.type == VType::String ? v1.v.s : v1.v.to_string();
                    s += v2.v.type == VType::String ? v2.v.s : v2.v.to_string();
                    push(Value::of_string(std::move(s)));
                } else {
                    push(Value::of_double(v1.v.to_double() + v2.v.to_double()));
                }
                break;
            }
            case op_sub: {
                Slot v2 = pop();
                Slot v1 = pop();
                push(Value::of_double(v1.v.to_double() - v2.v.to_double()));
                break;
            }
            case op_mul: {
                Slot v2 = pop();
                Slot v1 = pop();
                push(Value::of_double(v1.v.to_double() * v2.v.to_double()));
                break;
            }
            case op_div: {
                Slot v2 = pop();
                Slot v1 = pop();
                const double d = v2.v.to_double();
                push(Value::of_double(d == 0 ? 0 : v1.v.to_double() / d));
                break;
            }
            case op_mod: {
                Slot v2 = pop();
                Slot v1 = pop();
                const int d = v2.v.to_int();
                push(convert(Value::of_int(d == 0 ? 0 : v1.v.to_int() % d), is_num(v1.v.type) ? v1.v.type : VType::Int));
                break;
            }
            case op_neg: {
                Slot v = pop();
                Value n = v.v;
                switch (n.type) {
                case VType::Int: n.i = -n.i; break;
                case VType::Float: n.f = -n.f; break;
                case VType::Double: n.d = -n.d; break;
                default: break;
                }
                push(n);
                break;
            }
            case op_bnot: {
                Slot v = pop();
                push(convert(Value::of_int(~v.v.to_int()), is_num(v.v.type) ? v.v.type : VType::Int));
                break;
            }
            case op_shl:
            case op_shr:
            case op_xor:
            case op_and:
            case op_or: {
                Slot v2 = pop();
                Slot v1 = pop();
                const int a = v1.v.to_int(), b = v2.v.to_int();
                int r = 0;
                switch (op) {
                case op_shl: r = (b >= 0 && b < 32) ? int(unsigned(a) << b) : 0; break;
                case op_shr: r = (b >= 0 && b < 32) ? a >> b : 0; break;
                case op_xor: r = a ^ b; break;
                case op_and: r = a & b; break;
                default: r = a | b; break;
                }
                push(convert(Value::of_int(r), is_num(v1.v.type) ? v1.v.type : VType::Int));
                break;
            }
            case op_land:
            case op_lor: {
                Slot v2 = pop();
                Slot v1 = pop();
                const bool a = v1.v.to_bool(), b = v2.v.to_bool();
                push(Value::of_bool(op == op_land ? (a && b) : (a || b)));
                break;
            }
            case op_new: {
                const int type = rd32();
                instantiate(type);
                break;
            }
            case op_delete: {
                Slot v = pop();
                if (ScriptObject* o = v.v.obj()) m_engine.destroy_instance(o);
                if (v.var >= 0) assign(v.var, Value::null_object());
                push(v.v);
                break;
            }
            case op_umv: {
                // VCPU's OPCODE_UMV: the object's member of that name for this script (vcpu_getMember), created on
                // first use with the type the opcode gives; pushed as a variable, so set / ++ / delete assign it
                const int type = old_type(rd32());
                Slot name = pop();
                Slot obj = pop();
                ScriptObject* o = obj.v.type == VType::Object ? obj.v.o.get() : nullptr;
                if (!o || !o->alive()) { // Winamp asserts
                    push(Value::null_object());
                    break;
                }
                std::wstring n = name.v.to_string();
                for (auto& c : n) c = wchar_t(std::towlower(c));
                size_t idx = 0;
                while (idx < m_member_keys.size() && (m_member_keys[idx].obj.get() != o || m_member_keys[idx].name != n)) ++idx;
                if (idx == m_member_keys.size()) {
                    Var m;
                    if (type >= class_id_base && type < 0x10000) {
                        m.decl = VType::Object;
                        const int t = type - class_id_base;
                        m.cls = t < (int)m_types.size() ? m_types[size_t(t)] : -1;
                    } else {
                        m.decl = type >= 0 && type <= 8 ? static_cast<VType>(type) : VType::Int;
                    }
                    switch (m.decl) {
                    case VType::Int: m.v = Value::of_int(0); break;
                    case VType::Bool: m.v = Value::of_bool(false); break;
                    case VType::Float: m.v = Value::of_float(0); break;
                    case VType::Double: m.v = Value::of_double(0); break;
                    case VType::String: m.v = Value::of_string({}); break;
                    case VType::Object: m.v = Value::null_object(); break;
                    default: m.v = Value::of_int(0); m.decl = VType::Any; break;
                    }
                    m_members.push_back(std::move(m));
                    m_member_keys.push_back({Ref<ScriptObject>(o), std::move(n)});
                }
                push(m_members[idx].v, member_var_base + int(idx));
                break;
            }
            default: {
                char msg[64];
                snprintf(msg, sizeof msg, "unknown opcode 0x%02X at 0x%X", op, unsigned(ip - 1));
                throw std::runtime_error(msg);
            }
            }
        }
    } catch (const std::exception& ex) {
        m_engine.log("script " + m_name + ": " + ex.what() + " - script disabled");
        disabled = true;
        m_stack.resize(base < m_stack.size() ? base : m_stack.size());
        return Value::of_int(0);
    }
}

} // namespace wsz::modern
