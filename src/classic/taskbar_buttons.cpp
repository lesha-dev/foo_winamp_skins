#include "common/stdafx.h"
#include "classic/taskbar_buttons.h"
#include "classic/skin.h"
#include "classic/skin_layout.h"
#include "classic/image.h"
#include "common/resource.h"

#include <shobjidl.h>

namespace wsz {
namespace {

struct ButtonDef {
    Control control;
    layout::Sprite sprite;
    const wchar_t* tip;
};

const ButtonDef buttons[] = {
    { Control::prev, layout::cb_prev, L"Previous Track" },
    { Control::play, layout::cb_play, L"Play" },
    { Control::pause, layout::cb_pause, L"Pause" },
    { Control::stop, layout::cb_stop, L"Stop" },
    { Control::next, layout::cb_next, L"Next Track" },
};

UINT taskbar_created_msg() {
    static const UINT msg = RegisterWindowMessageW(L"TaskbarButtonCreated");
    return msg;
}

// Sprite drawn into a size x size icon: 1:1 (or an integer multiple) centered when it fits, else shrunk
// with area averaging, keeping the aspect ratio.
HICON make_icon(const Image& src, layout::Sprite s, int size) {
    s.w = std::min(s.w, src.width - s.x);
    s.h = std::min(s.h, src.height - s.y);
    if (s.w <= 0 || s.h <= 0 || size <= 0) return nullptr;

    std::vector<uint32_t> px(size_t(size) * size, 0);
    const int scale = std::min(size / s.w, size / s.h);
    int w, h;
    if (scale >= 1) { w = s.w * scale; h = s.h * scale; }
    else if (s.w >= s.h) { w = size; h = std::max(1, s.h * size / s.w); }
    else { h = size; w = std::max(1, s.w * size / s.h); }
    const int ox = (size - w) / 2, oy = (size - h) / 2;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Source area covered by this destination pixel.
            const double x0 = double(x) * s.w / w, x1 = double(x + 1) * s.w / w;
            const double y0 = double(y) * s.h / h, y1 = double(y + 1) * s.h / h;
            double r = 0, g = 0, b = 0, area = 0;
            for (int sy = int(y0); sy < int(std::ceil(y1)) && sy < s.h; ++sy) {
                const double wy = std::min(y1, sy + 1.0) - std::max(y0, double(sy));
                for (int sx = int(x0); sx < int(std::ceil(x1)) && sx < s.w; ++sx) {
                    const double wx = std::min(x1, sx + 1.0) - std::max(x0, double(sx));
                    const uint32_t c = src.pixels[size_t(s.y + sy) * src.width + s.x + sx];
                    const double a = wx * wy;
                    r += ((c >> 16) & 0xff) * a;
                    g += ((c >> 8) & 0xff) * a;
                    b += (c & 0xff) * a;
                    area += a;
                }
            }
            if (area <= 0) continue;
            const auto ch = [&](double v) { return static_cast<uint32_t>(std::clamp(v / area + 0.5, 0.0, 255.0)); };
            px[size_t(oy + y) * size + ox + x] = 0xff000000u | (ch(r) << 16) | (ch(g) << 8) | ch(b);
        }
    }

    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00ff0000;
    bi.bV5GreenMask = 0x0000ff00;
    bi.bV5BlueMask = 0x000000ff;
    bi.bV5AlphaMask = 0xff000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color) return nullptr;
    std::memcpy(bits, px.data(), px.size() * sizeof(uint32_t));
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// The neutral glyphs (scripts/make_thumbbar_png.py: white on transparent, a PNG strip of five size x size cells
// for each of these sizes, in the resources).
constexpr int glyph_sizes[] = {16, 20, 24, 28, 32, 40, 48};
constexpr int glyph_ids[] = {IDR_THUMBBAR_16, IDR_THUMBBAR_20, IDR_THUMBBAR_24, IDR_THUMBBAR_28,
                             IDR_THUMBBAR_32, IDR_THUMBBAR_40, IDR_THUMBBAR_48};

// The strip for an icon of size pixels: that size's, else the next larger one's (shrunk), else the largest.
Image load_glyphs(int size) {
    size_t k = std::size(glyph_sizes) - 1;
    for (size_t i = 0; i < std::size(glyph_sizes); ++i)
        if (glyph_sizes[i] >= size) {
            k = i;
            break;
        }
    HMODULE mod = core_api::get_my_instance();
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(glyph_ids[k]), MAKEINTRESOURCEW(10)); // RT_RCDATA
    HGLOBAL h = res ? LoadResource(mod, res) : nullptr;
    const void* data = h ? LockResource(h) : nullptr;
    if (!data) return {};
    try {
        return decode_image(data, SizeofResource(mod, res), true);
    } catch (...) {
        return {};
    }
}

// Glyph cell `which` of a strip in a size x size icon of colour rgb: its alpha taken 1:1 when the strip has that
// size, else area-averaged.
HICON make_neutral_icon(const Image& strip, size_t which, int size, uint32_t rgb) {
    const int cs = strip.height;
    if (cs <= 0 || size <= 0 || strip.width < cs * int(which + 1)) return nullptr;
    std::vector<uint32_t> px(size_t(size) * size, 0);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const double x0 = double(x) * cs / size, x1 = double(x + 1) * cs / size;
            const double y0 = double(y) * cs / size, y1 = double(y + 1) * cs / size;
            double a = 0, area = 0;
            for (int sy = int(y0); sy < int(std::ceil(y1)) && sy < cs; ++sy) {
                const double wy = std::min(y1, sy + 1.0) - std::max(y0, double(sy));
                for (int sx = int(x0); sx < int(std::ceil(x1)) && sx < cs; ++sx) {
                    const double wx = std::min(x1, sx + 1.0) - std::max(x0, double(sx));
                    a += (strip.pixels[size_t(sy) * strip.width + int(which) * cs + sx] >> 24) * wx * wy;
                    area += wx * wy;
                }
            }
            const uint32_t al = area > 0 ? uint32_t(std::clamp(a / area + 0.5, 0.0, 255.0)) : 0;
            if (al) px[size_t(y) * size + x] = (al << 24) | (rgb & 0xffffff);
        }
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00ff0000;
    bi.bV5GreenMask = 0x0000ff00;
    bi.bV5BlueMask = 0x000000ff;
    bi.bV5AlphaMask = 0xff000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color) return nullptr;
    std::memcpy(bits, px.data(), px.size() * sizeof(uint32_t));
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// The small icon size the taskbar draws its preview buttons at, at the DPI of the window's monitor (the real one:
// asked as a per-monitor aware thread; foobar2000 itself gets its system DPI's, stretched by the taskbar).
int thumb_icon_size(HWND wnd) {
    using SetCtx = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    using ForDpi = int(WINAPI*)(int, UINT);
    using MonDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    const auto set_ctx = user ? reinterpret_cast<SetCtx>(GetProcAddress(user, "SetThreadDpiAwarenessContext")) : nullptr;
    const auto for_dpi = user ? reinterpret_cast<ForDpi>(GetProcAddress(user, "GetSystemMetricsForDpi")) : nullptr;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    const auto mon_dpi = shcore ? reinterpret_cast<MonDpi>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
    int size = 0;
    if (set_ctx && for_dpi && mon_dpi) {
        const DPI_AWARENESS_CONTEXT old = set_ctx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        UINT dx = 0, dy = 0;
        if (SUCCEEDED(mon_dpi(MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY), 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx)
            size = for_dpi(SM_CXSMICON, dx);
        if (old) set_ctx(old);
    }
    if (shcore) FreeLibrary(shcore);
    return size > 0 ? size : GetSystemMetrics(SM_CXSMICON);
}

// The taskbar's theme (its thumbnail toolbar follows it): light unless SystemUsesLightTheme is 0.
bool taskbar_light() {
    DWORD v = 1, n = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme",
                     RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS)
        return true;
    return v != 0;
}

} // namespace

TaskbarButtons::TaskbarButtons() { taskbar_created_msg(); }

void TaskbarButtons::set_neutral(bool on) {
    m_neutral = on;
    build_icons();
}

void TaskbarButtons::theme_changed() {
    if (m_neutral) build_icons();
}

TaskbarButtons::~TaskbarButtons() { detach(); }

void TaskbarButtons::attach(HWND wnd) {
    m_wnd = wnd;
    // Let Explorer's notification through even when foobar2000 runs elevated.
    ChangeWindowMessageFilterEx(wnd, taskbar_created_msg(), MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(wnd, WM_COMMAND, MSGFLT_ALLOW, nullptr);
}

void TaskbarButtons::detach() {
    if (m_taskbar) { m_taskbar->Release(); m_taskbar = nullptr; }
    m_added = false;
    m_wnd = nullptr;
    free_icons();
}

void TaskbarButtons::set_skin(const Skin* skin) {
    m_skin = skin;
    build_icons();
}

bool TaskbarButtons::on_message(UINT msg) {
    if (msg != taskbar_created_msg() || !m_wnd) return false;
    if (m_taskbar) { m_taskbar->Release(); m_taskbar = nullptr; }
    m_added = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_taskbar)))) {
        if (FAILED(m_taskbar->HrInit())) { m_taskbar->Release(); m_taskbar = nullptr; }
    }
    build_icons();
    add_buttons();
    return true;
}

Control TaskbarButtons::on_command(WPARAM wp) const {
    if (HIWORD(wp) != THBN_CLICKED) return Control::none;
    const UINT id = LOWORD(wp);
    return id < count ? buttons[id].control : Control::none;
}

void TaskbarButtons::add_buttons() {
    if (!m_taskbar || m_added) return;
    THUMBBUTTON tb[count] = {};
    for (size_t i = 0; i < count; ++i) {
        tb[i].dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        tb[i].iId = static_cast<UINT>(i);
        tb[i].hIcon = m_icons[i];
        wcsncpy_s(tb[i].szTip, buttons[i].tip, _TRUNCATE);
        tb[i].dwFlags = (m_skin || m_neutral) && m_icons[i] ? THBF_ENABLED : THBF_HIDDEN;
    }
    m_added = SUCCEEDED(m_taskbar->ThumbBarAddButtons(m_wnd, count, tb));
}

void TaskbarButtons::update_buttons() {
    if (!m_taskbar || !m_added) return;
    THUMBBUTTON tb[count] = {};
    for (size_t i = 0; i < count; ++i) {
        tb[i].dwMask = THB_ICON | THB_FLAGS;
        tb[i].iId = static_cast<UINT>(i);
        tb[i].hIcon = m_icons[i];
        tb[i].dwFlags = (m_skin || m_neutral) && m_icons[i] ? THBF_ENABLED : THBF_HIDDEN;
    }
    m_taskbar->ThumbBarUpdateButtons(m_wnd, count, tb);
}

void TaskbarButtons::build_icons() {
    // The taskbar keeps its own copies, so the old icons can go once the new ones are set.
    std::array<HICON, count> old = m_icons;
    m_icons = {};
    if (m_neutral) {
        const int size = thumb_icon_size(m_wnd);
        const Image strip = load_glyphs(size);
        const uint32_t rgb = taskbar_light() ? 0x202020 : 0xffffff;
        for (size_t i = 0; i < count; ++i) m_icons[i] = make_neutral_icon(strip, i, size, rgb);
    } else if (m_skin) {
        const Image& img = m_skin->bitmap(SkinBitmap::cbuttons);
        const int size = GetSystemMetrics(SM_CXSMICON);
        for (size_t i = 0; i < count; ++i) m_icons[i] = make_icon(img, buttons[i].sprite, size);
    }
    update_buttons();
    for (HICON h : old) if (h) DestroyIcon(h);
}

void TaskbarButtons::free_icons() {
    for (HICON& h : m_icons) if (h) { DestroyIcon(h); h = nullptr; }
}

} // namespace wsz
