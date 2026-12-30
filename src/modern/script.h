#pragma once
// A loaded .maki script and the interpreter that runs it.

#include "modern/maki_classes.h"

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace wsz::modern {

class Group;

class Script {
public:
    // Parses compiled MAKI (format 0x16/0x17). Throws std::runtime_error.
    Script(Engine& e, const std::vector<uint8_t>& data, std::string name);
    ~Script();

    const std::string& name() const { return m_name; }

    // <script param="...">, the group it belongs to (null for skin-level scripts) and its System object.
    std::wstring param;
    Group* group = nullptr;
    // When it started (Engine::start_script): the engine's scripts get an event in that order.
    unsigned long long live_seq = 0;
    ScriptObject* system() const { return m_system.get(); }
    void set_system(ScriptObject* s);

    // Stops running events (fatal error or unload).
    bool disabled = false;

    // Fires a named event (lowercase) at an object: runs every handler bound to a variable that holds it.
    // `handled` is set when at least one handler ran. Returns the last handler's return value.
    Value fire(ScriptObject* obj, std::string_view lname, const Value* args, int nargs, bool* handled = nullptr);
    // Whether fire() would run a handler for the event at the object (nothing run).
    bool handles(ScriptObject* obj, std::string_view lname) const;
    bool completed() const { return m_complete; } // the last fired handler ran "complete"

    // Whether any handler for the event exists at all (cheap check before building arguments).
    bool listens(std::string_view lname) const;

    // The events this script handles on engine objects: (declared class, lowercase name). Not those of
    // script-defined classes (the scripts fire those themselves), nor handlers that can't run (reach()).
    std::vector<std::pair<ClassId, std::string>> event_handlers() const;
    // The engine-class functions this script imports (declared class, lowercase name), events excluded.
    std::vector<std::pair<ClassId, std::string>> imported_methods() const;
    bool walks_playlist() const { return m_walks_playlist; } // it imports PlEdit.getNumTracks
    // Those of them its code calls somewhere (run or not), in code that can run (reach()).
    std::vector<std::pair<ClassId, std::string>> called_methods() const;

    // Values of variables currently referencing objects (for liveness bookkeeping).
    void drop_references(ScriptObject* obj);
    // Every object its variables and stack hold, let go (the engine's stop): a group owns its scripts, whose
    // variables hold the group's objects, so the group would otherwise keep itself (and its bitmaps) alive.
    void release_objects();

private:
    struct Var {
        Value v;
        VType decl = VType::Int; // basic type of the variable
        ClassId cls = -1;        // object variables: declared class
        int class_var = -1;      // variables of a script-defined class: the class variable's index
        bool is_class = false;   // a script-defined class (events attach to it)
    };
    struct Dlf {
        std::string name; // lowercase
        ClassId cls = -1;
        const MethodSig* sig = nullptr;
    };
    struct Event {
        int var;
        int dlf;
        int offset;
    };
    struct Reach {
        std::vector<bool> handlers; // by m_events index
        std::vector<bool> called;   // by m_dlfs index
    };
    Reach reach() const;
    struct Slot {
        Value v;
        int var = -1; // variable it was pushed from, for assignments
    };

    friend class Vm;
    Value run(int offset, const Value* args, int nargs);
    void assign(int var, const Value& v);
    void call_method(int dlf, int nparams);
    void instantiate(int type);
    bool holds(const Var& var, ScriptObject* obj) const;

    Engine& m_engine;
    std::string m_name;
    std::vector<ClassId> m_types;
    // MAKI 0x15 (an older compiler's format): no class GUID table; classes are fixed numbers from 7, kept as type
    // indices n - 7 into m_types (old_type)
    bool m_old_format = false;
    int old_type(int t) const;
    std::vector<Dlf> m_dlfs;
    bool m_walks_playlist = false;
    std::vector<Var> m_vars;
    // Member variables (OPCODE_UMV: a script's `Member int Layer.pos`), one per object and name (case-insensitive)
    // as Winamp's ScriptObjectI::vcpu_getMember; slot var ids member_var_base + index (a deque: Var references stay)
    struct MemberKey {
        Ref<ScriptObject> obj;
        std::wstring name; // lowercase
    };
    std::deque<Var> m_members;
    std::vector<MemberKey> m_member_keys;
    Var* var_at(int var);
    std::vector<Event> m_events;
    std::vector<uint8_t> m_code;
    Ref<ScriptObject> m_system;
    std::vector<Slot> m_stack;
    bool m_complete = false;
    int m_depth = 0;
};

} // namespace wsz::modern
