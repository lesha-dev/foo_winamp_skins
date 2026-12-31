#pragma once
// Non-visual script classes.

#include "modern/surface.h"
#include "modern/maki_classes.h"

#include <map>
#include <string>
#include <vector>

namespace wsz::modern {

class Script;

// One per script: System.* functions and events.
class SystemObject : public ScriptObject {
public:
    SystemObject(Engine* e, Script* s) : ScriptObject(e, cls::System), script(s) {}
    Script* script;
};

class Timer : public ScriptObject {
public:
    explicit Timer(Engine* e);
    ~Timer() override;
    void kill() override;
    int delay = 1000; // ms; STimer::STimer: 1000 until setDelay (Echo's ticker timer, never set)
    bool running = false;
    // Wasabi's timer multiplexer (Src/timer/timermul.cpp): delays under 1 s run on a wheel of slices, one per
    // tick of the multiplexer's resolution; longer ones are checked every few ticks.
    long long next_tick = 0; // wheel: the multiplexer tick it runs on
    long long next_ms = 0;   // low precision: when it's due (ms of the engine clock)
    double lost = 0;         // runs missed, the fraction carried over to the next run
    long long last_ms = -1;  // wheel: when it last ran since start() (ms of the engine clock), -1: not yet
    int skipped = 0;         // getSkipped: the whole runs missed before the last one (kept over stop / start)
    void start();
    void stop();
};

class RegionObject : public ScriptObject {
public:
    explicit RegionObject(Engine* e) : ScriptObject(e, cls::Region) {}
    int w = 0, h = 0, ox = 0, oy = 0;
    std::vector<uint8_t> mask; // w*h, 1 = inside
    bool contains(int x, int y) const;
    void load_alpha(const BitmapRef& b); // the bitmap's non-transparent pixels (RegionI from a SkinBitmap)
};

// <bitmap> used as a lookup table (getValue / inRegion).
class MapObject : public ScriptObject {
public:
    explicit MapObject(Engine* e) : ScriptObject(e, cls::Map) {}
    BitmapRef bmp;
    bool loaded = false;      // loadMap was called (bmp empty: Winamp's 64x64 "bitmap not found")
    Ref<RegionObject> region; // getRegion: the map's own region, the same object each call (SMap's SRegion)
    int value(int x, int y) const; // red-channel value 0..255, -1 outside
    bool in_region(int x, int y) const;
};

class ListObject : public ScriptObject {
public:
    explicit ListObject(Engine* e) : ScriptObject(e, cls::List) {}
    std::vector<Value> items;
};

// Wasabi's XmlDoc (SXmlDoc): load names a file, parser_addCallback adds a path pattern, parser_start reads it
class XmlDocObject : public ScriptObject {
public:
    explicit XmlDocObject(Engine* e) : ScriptObject(e, cls::XmlDoc) {}
    std::wstring file;
    std::vector<std::wstring> patterns; // uppercase, '/' between elements as the script gives them
};

class BitListObject : public ScriptObject {
public:
    explicit BitListObject(Engine* e) : ScriptObject(e, cls::BitList) {}
    std::vector<bool> bits;
};

class PopupMenuObject : public ScriptObject {
public:
    explicit PopupMenuObject(Engine* e) : ScriptObject(e, cls::PopupMenu) {}
    struct Item {
        int kind = 0; // 0 command, 1 separator, 2 submenu
        std::wstring text;
        int id = 0;
        bool checked = false, disabled = false;
        Ref<ScriptObject> sub;
    };
    std::vector<Item> items;
    int popup(int x, int y); // returns the chosen command id or -1
};

// Config / ConfigItem / ConfigAttribute: skin-defined settings persisted via the host.
class ConfigItemObject;
class ConfigAttributeObject : public ScriptObject {
public:
    ConfigAttributeObject(Engine* e, ConfigItemObject* item, std::wstring name);
    ConfigItemObject* item;
    std::wstring name;
    std::wstring data;
    bool declared = false; // made by newAttribute (getAttribute also creates one, to read)
    std::wstring loaded;   // the stored value it was made with
    bool set_undeclared = false; // a script set it before newAttribute declared it (null in Winamp: no effect)
    bool notifying = false; // in its onDataChanged (an equal value set from there isn't announced again)
    void set(const std::wstring& v, bool notify);
    std::wstring get() const; // foobar2000's value for the items we map, else data
    std::string key() const;  // "{guid};name", lowercase
    std::string host_key() const; // the foobar2000 setting it reads and writes (cfg_attrib), else ""
};

class ConfigItemObject : public ScriptObject {
public:
    ConfigItemObject(Engine* e, std::wstring name, std::wstring guid)
        : ScriptObject(e, cls::ConfigItem), name(std::move(name)), guid(std::move(guid)) {}
    // Wasabi's CfgItem has both: Config.getItem finds it by either (ConfigObject::getItem)
    std::wstring name;
    std::wstring guid;                                                  // "{...}", or empty if unknown
    const std::wstring& ident() const { return guid.empty() ? name : guid; } // its settings key
    std::vector<Ref<ConfigAttributeObject>> attrs;
    ConfigAttributeObject* find(const std::wstring& n) const;
};

// The skin added options to Winamp's Options menu: attributes of the "Custom OptionsMenu Items" item
// ({1828D28F-78DD-4647-8532-EBA504B8FC04}), each an option or a submenu page.
bool skin_declares_options(Engine& e);

class ConfigObject : public ScriptObject {
public:
    explicit ConfigObject(Engine* e) : ScriptObject(e, cls::Config) {}
};

// Instances of classes we don't implement (methods are stubs).
class GenericObject : public ScriptObject {
public:
    GenericObject(Engine* e, ClassId c) : ScriptObject(e, c) {}
};

// ColorMgr.getGammaSet's GammaSet and its GammaGroups (SGammaset, SGammagroup): a color theme and one of its groups by
// name, looked up when used (a set that doesn't exist gives groups that do nothing, as Winamp's null group).
class GammaSetObject : public ScriptObject {
public:
    GammaSetObject(Engine* e, std::string id) : ScriptObject(e, cls::GammaSet), id(std::move(id)) {}
    std::string id;
};

class GammaGroupObject : public ScriptObject {
public:
    GammaGroupObject(Engine* e, std::string set, std::string group)
        : ScriptObject(e, cls::GammaGroup), set(std::move(set)), group(std::move(group)) {}
    std::string set, group;
};

// WinampConfig.getGroup's WinampConfigGroup (gen_ff WinampConfigScriptObject): one of Winamp's own config groups
// ("eq" or "video", the ones skins use), by its GUID.
class WinampConfigGroupObject : public ScriptObject {
public:
    WinampConfigGroupObject(Engine* e, std::string group) : ScriptObject(e, cls::WinampConfigGroup), group(std::move(group)) {}
    std::string group;
};

// Registry of ConfigItems shared by all scripts of the skin.
// By name or GUID (Config.getItem, getItemByGuid); newItem passes its GUID too, matched when the name isn't.
ConfigItemObject* config_item(Engine& e, const std::wstring& name_or_guid, bool create, const std::wstring& guid = {});

} // namespace wsz::modern
