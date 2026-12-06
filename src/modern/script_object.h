#pragma once
// MAKI values and the base of every object a script can see.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wsz::modern {

class Engine;
class ScriptObject;

// Intrusive reference; objects stay allocated while referenced but may be dead (destroyed in the skin).
template <class T>
class Ref {
public:
    Ref() = default;
    Ref(T* p) : m_p(p) { if (m_p) m_p->add_ref(); }
    Ref(const Ref& r) : Ref(r.m_p) {}
    Ref(Ref&& r) noexcept : m_p(std::exchange(r.m_p, nullptr)) {}
    template <class U>
    Ref(const Ref<U>& r) : Ref(static_cast<T*>(r.get())) {}
    ~Ref() { if (m_p) m_p->release(); }
    Ref& operator=(Ref r) noexcept { std::swap(m_p, r.m_p); return *this; }
    T* get() const { return m_p; }
    T* operator->() const { return m_p; }
    T& operator*() const { return *m_p; }
    explicit operator bool() const { return m_p != nullptr; }
    bool operator==(const Ref& r) const { return m_p == r.m_p; }

private:
    T* m_p = nullptr;
};

// MAKI basic types (file format values).
enum class VType : uint8_t { Void = 0, Event = 1, Int = 2, Float = 3, Double = 4, Bool = 5, String = 6, Object = 7, Any = 8 };

struct Value {
    VType type = VType::Int;
    union {
        int i = 0;
        float f;
        double d;
    };
    std::wstring s;
    Ref<ScriptObject> o; // null object: o empty
    // A null object we gave (an unimplemented or no-op method, an object of the skin's we didn't make, a cast from one
    // of our stand-ins); else a null Winamp gives too (a lookup that finds nothing, a never-set variable)
    bool null_ours = false;

    Value() {}
    static Value of_int(int v) { Value r; r.type = VType::Int; r.i = v; return r; }
    static Value of_bool(bool v) { Value r; r.type = VType::Bool; r.i = v ? 1 : 0; return r; }
    static Value of_float(float v) { Value r; r.type = VType::Float; r.f = v; return r; }
    static Value of_double(double v) { Value r; r.type = VType::Double; r.d = v; return r; }
    static Value of_string(std::wstring v) { Value r; r.type = VType::String; r.s = std::move(v); return r; }
    static Value of_object(ScriptObject* v) { Value r; r.type = VType::Object; r.o = v; return r; }
    static Value null_object() { Value r; r.type = VType::Object; return r; }

    bool is_numeric() const { return type == VType::Int || type == VType::Float || type == VType::Double || type == VType::Bool; }
    int to_int() const;
    float to_float() const { return static_cast<float>(to_double()); }
    double to_double() const;
    bool to_bool() const;
    std::wstring to_string() const; // numbers formatted like integerToString/floatToString
    ScriptObject* obj() const { return o.get(); }
};

// Class index into MAKI_CLASSES; -1: unknown/any.
using ClassId = int;

class ScriptObject {
public:
    virtual ~ScriptObject() = default;
    ScriptObject(const ScriptObject&) = delete;
    ScriptObject& operator=(const ScriptObject&) = delete;

    void add_ref() { ++m_refs; }
    void release() { if (--m_refs == 0) delete this; }

    ClassId class_id() const { return m_class; }
    bool is_a(ClassId c) const;
    const char* class_name() const;

    // False once removed from the skin; script calls on it do nothing.
    bool alive() const { return m_alive; }
    virtual void kill() { m_alive = false; }

    // Engine that owns the object (null for detached objects).
    Engine* engine() const { return m_engine; }

    // Script-visible id (getId()).
    virtual std::wstring script_id() const { return {}; }

protected:
    ScriptObject(Engine* e, ClassId c) : m_engine(e), m_class(c) {}
    Engine* m_engine;
    ClassId m_class;

private:
    int m_refs = 0;
    bool m_alive = true;
};

// Wide/UTF-8 helpers.
std::wstring widen(std::string_view s);
std::string narrow(std::wstring_view s);

} // namespace wsz::modern
