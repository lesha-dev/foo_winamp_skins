#include "modern/thinger_icons.h"

#include <map>
#include <utility>

namespace wsz::modern {

BitmapRef thinger_icon(const std::string& id, IconState st) {
    static std::map<std::pair<std::string, int>, BitmapRef> cache;
    const auto key = std::make_pair(id, int(st));
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    BitmapRef& ref = cache[key];
    if (id != "pledit" && id != "library" && id != "vis") return ref;
    std::string name = "THINGER_";
    for (char c : id) name += char(c >= 'a' && c <= 'z' ? c - 32 : c);
    name += st == IconState::hover ? "_HILITED" : st == IconState::selected ? "_SELECTED" : "";
    HMODULE mod = nullptr; // the module this code is in: the component, or the harness
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thinger_icon), &mod);
    HRSRC res = FindResourceA(mod, name.c_str(), MAKEINTRESOURCEA(10)); // RT_RCDATA
    HGLOBAL data = res ? LoadResource(mod, res) : nullptr;
    const void* bytes = data ? LockResource(data) : nullptr;
    if (!bytes) return ref;
    auto img = std::make_shared<Bitmap>(decode_bitmap(bytes, SizeofResource(mod, res)));
    if (img->empty()) return ref;
    ref.src = {0, 0, img->w, img->h};
    ref.img = std::move(img);
    return ref;
}

} // namespace wsz::modern
