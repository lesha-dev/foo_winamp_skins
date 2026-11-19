#include "modern/thinger_icons.h"

#include <map>
#include <utility>

namespace wsz::modern {

static BitmapRef module_png(const char* name) {
    HMODULE mod = nullptr; // the module this code is in: the component, or the harness
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&module_png), &mod);
    HRSRC res = FindResourceA(mod, name, MAKEINTRESOURCEA(10)); // RT_RCDATA
    HGLOBAL data = res ? LoadResource(mod, res) : nullptr;
    const void* bytes = data ? LockResource(data) : nullptr;
    BitmapRef ref;
    if (!bytes) return ref;
    auto img = std::make_shared<Bitmap>(decode_bitmap(bytes, SizeofResource(mod, res)));
    if (img->empty()) return ref;
    ref.src = {0, 0, img->w, img->h};
    ref.img = std::move(img);
    return ref;
}

BitmapRef frame_background() {
    static const BitmapRef ref = module_png("FRAME_BACKGROUND");
    return ref;
}

BitmapRef thinger_icon(const std::string& id, IconState st) {
    static std::map<std::pair<std::string, int>, BitmapRef> cache;
    const auto key = std::make_pair(id, int(st));
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    BitmapRef& ref = cache[key];
    if (id != "pledit" && id != "library" && id != "vis") return ref;
    std::string name = "THINGER_";
    for (char c : id) name += char(c >= 'a' && c <= 'z' ? c - 32 : c);
    name += st == IconState::hover ? "_HILITED" : st == IconState::selected ? "_SELECTED" : "";
    ref = module_png(name.c_str());
    return ref;
}

} // namespace wsz::modern
