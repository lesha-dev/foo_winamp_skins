#pragma once
// MAKI class table (GUIDs, hierarchy, declared method signatures) and the registry of native methods.

#include "modern/script_object.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "modern/maki_api.inc"

namespace wsz::modern {

namespace cls {
#define MAKI_ENUM_ENTRY(name, g1, g2, g3, b0, b1, b2, b3, b4, b5, b6, b7, parent) name,
enum : ClassId { MAKI_CLASSES(MAKI_ENUM_ENTRY) count_ };
#undef MAKI_ENUM_ENTRY
} // namespace cls

struct ClassInfo {
    const char* name;
    GUID guid;
    ClassId parent;
};

const ClassInfo& class_info(ClassId c);
ClassId class_by_guid(const GUID& g);       // -1 if unknown
ClassId class_by_name(std::string_view name); // case-insensitive; -1 if unknown
bool class_derives(ClassId c, ClassId base);

struct MethodSig {
    ClassId cls;
    const char* name; // lowercase
    VType ret;
    int nparams;
};
// Declared signature, searching the class and its parents. Null if not declared.
const MethodSig* find_signature(ClassId c, std::string_view lname);

using NativeFn = Value (*)(Engine& e, ScriptObject& self, const Value* args, int nargs);
void register_method(ClassId c, const char* lname, NativeFn fn);
// A method we accept but that does nothing (its body calls Engine::note_noop): reported as a gap wherever a script
// calls it, run or not (method_noop).
void register_noop(ClassId c, const char* lname, NativeFn fn);
bool method_noop(ClassId c, std::string_view lname);
// Implementation for the object's class or nearest parent; null if none.
NativeFn find_method(ClassId c, std::string_view lname);
// Implemented for class c, its ancestors or any of its descendants (a script imports a method from the
// class that declares it; the object may be of a subclass that has it).
bool method_implemented(ClassId c, std::string_view lname);

// Registers all built-in classes' methods once.
void register_all_methods();

} // namespace wsz::modern
