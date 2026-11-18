// Development harness for the modern skin engine (not shipped): loads a .wal, runs its scripts without
// windows and writes every shown layout to PNG.
//
//   modern_harness.exe <skin.wal|folder> <out_dir> [seconds]
//   modern_harness.exe --batch <skins_dir> <report.txt>
//     per skin: warnings, log lines and "param unknown/value/ignored" lines (Engine::note_param_gap);
//     then everything counted over all skins, most common first.
//   modern_harness.exe --compare <skins_dir> <captures_dir> <out_dir>
//     captures_dir: winamp_capture's output (<skin>\windows.txt + PNGs). For each captured skin, opens the
//     windows Winamp had open, renders them idle (nothing playing, like the captures) and writes
//     <out_dir>\<skin>\<window>.png (Winamp | ours | differing pixels in red) and <out_dir>\report.txt,
//     worst skins first. Mode captures (winamp_capture --modes: <skin>\modes.txt) are compared with the
//     window switched to that layout.
//   modern_harness.exe --modes <skins_dir> <plan.txt> [skin ...]
//     For winamp_capture --modes: per skin and shown window, a click in the shown layout that switches to
//     each of its other layouts (a SWITCH button, or a SWITCH dblclickaction): "skin<TAB>container id<TAB>
//     container name<TAB>from<TAB>to<TAB>click|dblclick<TAB>x<TAB>y" (window coordinates).

#include <functional>
#include <set>
#include "modern/objects.h"
#include "modern/engine.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using namespace wsz::modern;
using Microsoft::WRL::ComPtr;

namespace {

class FakeHost : public Host {
public:
    std::vector<std::string> log_lines;
    std::map<std::wstring, std::wstring> store;
    int status = 1;
    bool idle = false; // nothing loaded, as in the Winamp captures
    RECT work_area{0, 0, 1920, 1080};
    RECT viewport() override { return work_area; }
    int play_status() override { return idle ? 0 : status; }
    void navigate_url(const std::wstring& url) override { printf("navigate: %s\n", narrow(url).c_str()); }
    int pos_ms = 83000, len_ms = 241000;
    int position_ms() override { return idle ? 0 : pos_ms; }
    int length_ms() override { return idle ? -1 : len_ms; }
    std::wstring title_text = L"1. Artist - Song Title (harness)";
    std::wstring title() override { return idle ? L"" : title_text; }
    std::wstring song_info() override { return idle ? L"" : L"320kbps stereo 44.1kHz"; }
    int bitrate() override { return idle ? 0 : 320; }
    int samplerate() override { return idle ? 0 : 44100; }
    int channels() override { return idle ? 0 : 2; }
    int volume() override { return 200; }
    void set_volume(int v) override { printf("set_volume %d\n", v); }
    int eq[11] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}; // bands 0..9, preamp; Winamp's 0 dB (level 31) reads 1
    int eq_band(int b) override { return b >= 0 && b < 10 ? eq[b] : 0; }
    void set_eq_band(int b, int v) override { if (b >= 0 && b < 10) eq[b] = v; }
    int eq_preamp() override { return eq[10]; }
    void set_eq_preamp(int v) override { eq[10] = v; }
    std::vector<BucketItem> bucket_items() override {
        return {{"pledit", L"Playlist Editor", true}, {"library", L"Album List", false}, {"vis", L"Spectrum", false}};
    }
    // Winamp's analyser data: a falling spectrum with ripples and a sine scope.
    bool sa_data(int* spec, int* scope) override {
        if (idle) return false;
        for (int i = 0; i < 75; ++i) spec[i] = int(255 * 0.9f * (1.0f - i / 90.0f) * (0.6f + 0.4f * ((i * 7) % 5) / 4.0f));
        for (int i = 0; i < 75; ++i) scope[i] = int(std::lround(10 * std::sin(i / 6.0)));
        spec[75] = scope[0] & 0xFF;
        return true;
    }
    std::wstring get_private(const std::wstring& s, const std::wstring& k, const std::wstring& d) override {
        auto it = store.find(s + L"/" + k);
        return it == store.end() ? d : it->second;
    }
    void set_private(const std::wstring& s, const std::wstring& k, const std::wstring& v) override { store[s + L"/" + k] = v; }
    void log(const std::string& m) override { log_lines.push_back(m); }
    void message_box(const std::wstring& t, const std::wstring& title) override {
        log_lines.push_back("messagebox: " + narrow(title) + ": " + narrow(t));
    }
};

bool write_png(const Surface& s, const std::wstring& path) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICStream> st;
    f->CreateStream(&st);
    if (FAILED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> fr;
    enc->CreateNewFrame(&fr, nullptr);
    fr->Initialize(nullptr);
    fr->SetSize(s.width(), s.height());
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
    fr->SetPixelFormat(&fmt);
    // Composite over a checkerboard-free mid gray so transparency is visible as gray.
    std::vector<uint32_t> px(s.data(), s.data() + size_t(s.width()) * s.height());
    for (auto& p : px) p = over(0xFF808080u, p);
    fr->WritePixels(s.height(), s.width() * 4, UINT(px.size() * 4), reinterpret_cast<BYTE*>(px.data()));
    fr->Commit();
    enc->Commit();
    return true;
}

void run_for(Engine& e, double seconds, bool simulated = false) {
    const double end = e.now() + seconds;
    while (e.now() < end) {
        e.tick();
        if (simulated) e.advance_clock(0.01); // batch: no waiting
        else Sleep(10);
    }
}

std::wstring sanitize(std::string s) {
    for (auto& c : s)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') c = '_';
    return widen(s);
}

int single(const std::wstring& skin, const std::wstring& out, double secs) {
    FakeHost host;
    // TITLE=<text>: the playing title. WORKAREA=<w>x<h>: the primary work area (skins size to it).
    if (getenv("IDLE")) host.idle = true; // IDLE=1: nothing loaded, as in the Winamp captures
    if (const char* st = getenv("STATUS")) host.status = atoi(st); // STATUS=0/1/3: stopped, playing, paused
    if (const char* t = getenv("TITLE")) host.title_text = widen(t);
    if (const char* ps = getenv("POS")) host.pos_ms = atoi(ps); // POS=<ms>, LEN=<ms>: playback position and length
    if (const char* ls = getenv("LEN")) host.len_ms = atoi(ls);
    if (const char* wa = getenv("WORKAREA")) {
        int ww = 0, wh = 0;
        if (sscanf_s(wa, "%dx%d", &ww, &wh) == 2) host.work_area = RECT{0, 0, ww, wh};
    }
    std::unique_ptr<Engine> e;
    try {
        e = std::make_unique<Engine>(host, SkinData::load(skin));
    } catch (const std::exception& ex) {
        printf("load failed: %s\n", ex.what());
        return 1;
    }
    e->start();
    // COMPONENT=<name>: opens a generic component window (a UI element window in the real UI).
    if (const char* cn = getenv("COMPONENT"))
        if (Container* c = e->open_component("fb2k.element.test", widen(cn))) c->show();
    // SHOW=<container id>: shows that container. THEME=<gamma set>: applies a color theme.
    if (const char* sc = getenv("SHOW")) // SHOW=id[,id...]: also open these containers
        for (const std::string& id : split(sc, ','))
            for (const auto& c : e->containers())
                if (_stricmp(c->id.c_str(), id.c_str()) == 0) c->show();
    if (const char* th = getenv("THEME")) e->set_color_theme(th);
    if (const char* mt = getenv("MEASURE")) { // MEASURE=font,size,text: the text's width and height through the engine
        const std::vector<std::string> f = split(mt, ',');
        if (f.size() >= 3) {
            Text st(e.get(), cls::Text, nullptr);
            st.font = f[0];
            st.font_size = atoi(f[1].c_str());
            printf("measure %s: w=%d h=%d\n", f[2].c_str(), e->measure_text(widen(f[2]), st), e->text_height(st));
        }
    }
    if (const char* lo = getenv("LAYOUT")) // LAYOUT=<container>:<layout>: switches to that layout
        if (const auto v = split(lo, ':'); v.size() == 2)
            for (const auto& c : e->containers())
                if (_stricmp(c->id.c_str(), v[0].c_str()) == 0)
                    if (Layout* l = c->get_layout(v[1])) c->switch_to(l);
    run_for(*e, secs);
    for (const auto& w : e->skin().warnings()) printf("warn: %s\n", w.c_str());
    for (const auto& l : host.log_lines) printf("log: %s\n", l.c_str());
    CreateDirectoryW(out.c_str(), nullptr);
    for (const auto& c : e->containers()) {
        for (const auto& l : c->layouts) {
            printf("container %s (%s) layout %s: %dx%d%s\n", c->id.c_str(), c->visible ? "visible" : "hidden", l->id.c_str(),
                   l->width(), l->height(), l->shown ? " shown" : "");
            if (!l->shown) continue;
            if (int a, bb, cc, d; l->size_limits(a, bb, cc, d), a | bb | cc | d) // the user's resize limits
                printf("  limits min %dx%d max %dx%d, resize bottomright -> \"%s\"\n", a, bb, cc, d, l->user_resize_mode("bottomright").c_str());
            // HIT=x,y[;x,y...]: clicks in order (the last one is reported in full); "w<seconds>" waits between.
            if (const char* hp_all = getenv("HIT")) for (const std::string& hs : split(hp_all, ';')) {
                if (!hs.empty() && hs[0] == 'e') { // e<band>=<value>: sets an EQ band (10: preamp)
                    const int band = atoi(hs.c_str() + 1);
                    if (band >= 0 && band < 11) host.eq[band] = atoi(strchr(hs.c_str(), '=') ? strchr(hs.c_str(), '=') + 1 : "0");
                    continue;
                }
                if (!hs.empty() && hs[0] == 'w') {
                    run_for(*e, atof(hs.c_str() + 1), false);
                    continue;
                }
                const char* hp = hs.c_str();
                POINT pt{atoi(hp), atoi(strchr(hp, ',') ? strchr(hp, ',') + 1 : hp)};
                for (GuiObject* o = l->hit_child(pt); o; o = o->parent()) {
                    printf("  hit: %s id=%s tag=%s vis=%d\n", o->class_name(), o->id.c_str(), o->tag.c_str(), o->visible);
                    if (o == l.get()) break;
                }
                if (GuiObject* o = l->hit_child(pt)) printf("  down handled=%d\n", o->on_mouse_down(pt, getenv("RBUTTON") ? MouseButton::right : MouseButton::left));
                if (getenv("CLICK")) // CLICK=1: also release (a full click); RBUTTON=1: right button
                    if (GuiObject* o = l->hit_child(pt)) o->on_mouse_up(pt, getenv("RBUTTON") ? MouseButton::right : MouseButton::left);
            }
            if (getenv("COMPONENT")) {
                std::function<void(Group&, int)> dump = [&](Group& g, int d) {
                    for (const auto& ch : g.children) {
                        if (ch->is_a(cls::WindowHolder) || d < 2)
                            printf("  %*s%s id=%s tag=%s vis=%d rect=%ld,%ld,%ld,%ld\n", d * 2, "", ch->class_name(), ch->id.c_str(), ch->tag.c_str(),
                                   ch->is_visible(), ch->rect().left, ch->rect().top, ch->rect().right, ch->rect().bottom);
                        if (auto* sg = dynamic_cast<Group*>(ch.get())) dump(*sg, d + 1);
                    }
                };
                if (c->id == "fb2k.element.test") dump(*l, 0);
            }
            // DUMP=<container id>: every object of its shown layout.
            if (const char* dc = getenv("DUMP"); dc && _stricmp(c->id.c_str(), dc) == 0) {
                std::function<void(Group&, int)> dump = [&](Group& g, int d) {
                    for (const auto& ch : g.children) {
                        printf("  %*s%s id=%s tag=%s vis=%d rect=%ld,%ld,%ld,%ld\n", d * 2, "", ch->class_name(), ch->id.c_str(), ch->tag.c_str(),
                               ch->is_visible(), ch->rect().left, ch->rect().top, ch->rect().right, ch->rect().bottom);
                        if (auto* t = dynamic_cast<Text*>(ch.get()))
                            printf("  %*s  text=\"%s\" font=%s wrap=%d\n", d * 2, "", narrow(t->shown_text()).substr(0, 60).c_str(), t->font.c_str(), t->wrap);
                        if (auto* sg = dynamic_cast<Group*>(ch.get())) dump(*sg, d + 1);
                    }
                };
                dump(*l, 0);
            }
            Surface s;
            e->render(*l, s);
            write_png(s, out + L"\\" + sanitize(c->id + "_" + l->id) + L".png");
        }
    }
    printf("skin options: %s\n", skin_declares_options(*e) ? "yes" : "no");
    { // the skin's about page, at the Preferences tab's size
        Surface s;
        if (e->render_group("skin.about.group", 480, 390, s)) write_png(s, out + L"\\skin.about.group.png");
    }
    e->stop();
    return 0;
}

int batch(const std::wstring& dir, const std::wstring& report) {
    std::ofstream rep(report);
    std::map<std::string, int> counts;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.wal").c_str(), &fd);
    int n = 0, failed = 0;
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        const std::wstring path = dir + L"\\" + fd.cFileName;
        printf("%s\n", narrow(fd.cFileName).c_str());
        fflush(stdout);
        rep.flush();
        FakeHost host;
        ++n;
        try {
            Engine e(host, SkinData::load(path));
            e.use_simulated_clock();
            e.start();
            run_for(e, 0.3, true);
            int shown = 0;
            for (const auto& c : e.containers())
                for (const auto& l : c->layouts) {
                    if (!l->shown) continue;
                    ++shown;
                    Surface s;
                    e.render(*l, s);
                }
            rep << narrow(fd.cFileName) << ": shown=" << shown << " warnings=" << e.skin().warnings().size()
                << " log=" << host.log_lines.size() << "\n"; // then warnings, log lines, unsupported parameters
            for (const auto& w : e.skin().warnings()) {
                rep << "  warn: " << w << "\n";
                counts["warn: " + w.substr(0, std::min(w.size(), size_t(80)))]++;
            }
            for (const auto& l : host.log_lines) {
                rep << "  " << l << "\n";
                counts[l.substr(0, l.find(':') == std::string::npos ? l.size() : std::min(l.size(), size_t(80)))]++;
            }
            e.note_toggle_gaps();
            e.note_cfg_gaps();
            e.stop(); // scripts' last setXmlParam calls count too
            for (const auto& g : e.param_gaps()) {
                rep << "  " << g << "\n";
                counts[g]++;
            }
        } catch (const std::exception& ex) {
            ++failed;
            rep << narrow(fd.cFileName) << ": FAILED " << ex.what() << "\n";
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    rep << "\n== " << n << " skins, " << failed << " failed\n";
    std::vector<std::pair<int, std::string>> sorted;
    for (const auto& [k, v] : counts) sorted.emplace_back(v, k);
    std::sort(sorted.rbegin(), sorted.rend());
    for (const auto& [v, k] : sorted) rep << v << "  " << k << "\n";
    printf("%d skins, %d failed\n", n, failed);
    return 0;
}

// Contact sheet: the main layout of skins [start, start+count) scaled into 360x200 cells, 4 per row.
int sheet(const std::wstring& dir, const std::wstring& out, int start, int count) {
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.wal").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    do files.push_back(fd.cFileName);
    while (FindNextFileW(h, &fd));
    FindClose(h);
    const int cw = 360, ch = 200, cols = 4;
    const int n = std::max(0, std::min(count, int(files.size()) - start));
    Surface sheet_s;
    sheet_s.resize(cols * cw, ((n + cols - 1) / cols) * ch);
    sheet_s.clear(0xFF202020);
    for (int i = 0; i < n; ++i) {
        FakeHost host;
        const int cx = (i % cols) * cw, cy = (i / cols) * ch;
        try {
            Engine e(host, SkinData::load(dir + L"\\" + files[start + i]));
            e.start();
            run_for(e, 0.4);
            Layout* main = nullptr;
            for (const auto& c : e.containers())
                if (c->visible && c->current && c->current->shown && (!main || iequals(c->id, "main"))) main = c->current;
            if (main) {
                Surface s;
                e.render(*main, s);
                const double k = std::min({1.0, double(cw - 4) / s.width(), double(ch - 4) / s.height()});
                const int dw = std::max(1, int(s.width() * k)), dh = std::max(1, int(s.height() * k));
                auto bmp = std::make_shared<Bitmap>();
                bmp->w = s.width();
                bmp->h = s.height();
                bmp->px.assign(s.data(), s.data() + size_t(s.width()) * s.height());
                BitmapRef ref;
                ref.img = bmp;
                ref.src = {0, 0, bmp->w, bmp->h};
                sheet_s.draw(ref, RECT{cx + 2, cy + 2, cx + 2 + dw, cy + 2 + dh});
            }
            e.stop();
        } catch (...) {
        }
        printf("%d %s\n", start + i, narrow(files[start + i]).c_str());
    }
    return write_png(sheet_s, out) ? 0 : 1;
}

// --- comparison with Winamp captures (--compare) ----------------------------------------------------

bool read_png(const std::wstring& path, Surface& out) {
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    if (FAILED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    if (FAILED(dec->GetFrame(0, &fr)) || FAILED(f->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    out.resize(int(w), int(h));
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, w * h * 4, reinterpret_cast<BYTE*>(out.data())));
}

struct CapturedWindow {
    std::string title;
    int w = 0, h = 0;
    std::wstring png;
};

// windows.txt: "#workarea<TAB>l,t,r,b", then "NN<TAB>class<TAB>title<TAB>x,y WxH<TAB>..."; skin windows only
// (Wasabi's BaseWindow_RootWnd).
std::vector<CapturedWindow> read_captures(const std::wstring& dir, RECT& work_area) {
    std::vector<CapturedWindow> out;
    std::ifstream in(dir + L"\\windows.txt");
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::vector<std::string> f = split(line, '\t');
        if (f.size() >= 2 && f[0] == "#workarea") {
            RECT r{};
            if (sscanf_s(f[1].c_str(), "%ld,%ld,%ld,%ld", &r.left, &r.top, &r.right, &r.bottom) == 4) work_area = r;
            continue;
        }
        if (f.size() < 4 || f[0].size() != 2 || !isdigit((unsigned char)f[0][0]) || f[1] != "BaseWindow_RootWnd") continue;
        CapturedWindow c;
        c.title = f[2];
        const size_t sp = f[3].find(' ');
        if (sp == std::string::npos || sscanf_s(f[3].c_str() + sp + 1, "%dx%d", &c.w, &c.h) != 2) continue;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\" + widen(f[0]) + L"_*.png").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        c.png = dir + L"\\" + fd.cFileName;
        FindClose(h);
        out.push_back(std::move(c));
    }
    return out;
}

// Ours composited on black (what PrintWindow gives for a layered window's transparent parts).
uint32_t opaque(uint32_t px) { return px | 0xFF000000u; }

// Writes Winamp | ours | diff (differing pixels red over a faded Winamp) side by side; returns the share of
// differing pixels over the union of both sizes.
double compare_images(const Surface& wa, const Surface& ours, const std::wstring& out) {
    const int w = std::max(wa.width(), ours.width()), h = std::max(wa.height(), ours.height()), gap = 4;
    Surface s;
    s.resize(w * 3 + gap * 2, h);
    s.clear(0xFFFF00FFu);
    int diff = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool in_a = x < wa.width() && y < wa.height(), in_b = x < ours.width() && y < ours.height();
            const uint32_t a = in_a ? opaque(wa.at(x, y)) : 0xFFFF00FFu, b = in_b ? opaque(ours.at(x, y)) : 0xFFFF00FFu;
            int d = 0;
            for (int sh = 0; sh < 24; sh += 8) d = std::max(d, std::abs(int((a >> sh) & 255) - int((b >> sh) & 255)));
            const bool differs = !in_a || !in_b || d > 24;
            diff += differs;
            uint32_t* row = s.data() + size_t(y) * s.width();
            if (in_a) row[x] = a;
            if (in_b) row[w + gap + x] = b;
            uint32_t faded = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) faded |= uint32_t(((a >> sh) & 255) / 3 + 120) << sh;
            row[2 * (w + gap) + x] = differs ? 0xFFFF0000u : faded;
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < gap; ++x) {
            s.data()[size_t(y) * s.width() + w + x] = 0xFFFFFFFFu;
            s.data()[size_t(y) * s.width() + 2 * w + gap + x] = 0xFFFFFFFFu;
        }
    write_png(s, out);
    return w && h ? double(diff) / (double(w) * h) : 0;
}

// The container for a captured window: same name, else Winamp's main window (titled with the
// Winamp version or the song), else an unused one with a layout of that size.
Container* match_container(Engine& e, const CapturedWindow& c, const std::vector<Container*>& used) {
    auto free = [&](Container* x) { return std::find(used.begin(), used.end(), x) == used.end() && !x->dynamic; };
    for (const auto& x : e.containers())
        if (free(x.get()) && !x->name.empty() && narrow(x->name) == c.title) return x.get();
    if (c.title.rfind("Winamp", 0) == 0)
        if (Container* m = e.find_container("main"); m && free(m)) return m;
    for (const auto& x : e.containers())
        if (free(x.get()))
            for (const auto& l : x->layouts)
                if (l->width() == c.w && l->height() == c.h) return x.get();
    return nullptr;
}

std::wstring find_skin(const std::wstring& dir, const std::wstring& name) {
    for (const wchar_t* ext : {L".wal", L".wsz", L""}) {
        const std::wstring p = dir + L"\\" + name + ext;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return {};
}

// Toggle buttons bound to a window ("action=TOGGLE param=pl") lit while it's open, as the real UI's
// sync_toggle_buttons keeps them (Wasabi's Button::onShowWindow/onHideWindow). Winamp's own windows that
// Winamp had open in the capture (no window of the skin's: its library, playlist, video, AVS) count as open.
void sync_toggle_buttons(Engine& e, const std::set<std::string>& open_aliases) {
    auto open = [&](const std::string& param) {
        const std::string alias = window_alias(param);
        if (!alias.empty() && open_aliases.count(alias)) return true;
        std::string id = trim(param);
        if (to_lower(id).rfind("guid:", 0) == 0) id = id.substr(5);
        std::vector<std::string> ids{id};
        if (alias == "pledit") ids = {"pledit", "pl", "playlist", "playlisteditor"};
        else if (alias == "library") ids = {"ml", "library"};
        else if (alias == "vis") ids = {"avs", "vis"};
        else if (alias == "video") ids = {"video"};
        else if (alias == "eq") ids = {"eq"};
        for (const std::string& i : ids)
            if (Container* c = e.find_container(i); c && c->visible) return true;
        return false;
    };
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& o : g.children) {
            if (auto* b = dynamic_cast<Button*>(o.get()); b && b->cfgattrib.empty() && b->action == "toggle") {
                const bool on = open(b->param);
                if (b->activated != on) {
                    b->activated = on;
                    b->invalidate();
                }
            } else if (auto* sub = dynamic_cast<Group*>(o.get())) {
                walk(*sub);
            }
        }
    };
    for (const auto& c : e.containers())
        for (const auto& l : c->layouts) walk(*l);
}

// The window_alias of a Winamp window by its title, for the windows Winamp shows itself.
std::string winamp_window_alias(const std::string& title) {
    if (iequals(title, "Playlist Editor")) return "pledit";
    if (iequals(title, "Media Library")) return "library";
    if (iequals(title, "Video")) return "video";
    if (iequals(title, "AVS") || iequals(title, "Visualization")) return "vis";
    if (iequals(title, "Equalizer")) return "eq";
    return {};
}

int compare(const std::wstring& skins, const std::wstring& captures, const std::wstring& out) {
    CreateDirectoryW(out.c_str(), nullptr);
    std::vector<std::pair<double, std::string>> results; // worst window share, report block
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((captures + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 1;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        const std::wstring name = fd.cFileName, cap_dir = captures + L"\\" + name;
        RECT work_area{0, 0, 1920, 1080};
        const std::vector<CapturedWindow> caps = read_captures(cap_dir, work_area);
        if (caps.empty()) continue;
        const std::wstring skin = find_skin(skins, name);
        std::string block = narrow(name);
        if (skin.empty()) {
            results.push_back({2.0, block + ": skin not found\n"});
            continue;
        }
        printf("%s\n", narrow(name).c_str());
        fflush(stdout);
        FakeHost host;
        host.idle = true;
        host.work_area = work_area;
        try {
            Engine e(host, SkinData::load(skin));
            e.use_simulated_clock();
            e.start();
            // Winamp's windows only: close what the skin opened by default, open the captured ones.
            std::vector<Container*> used;
            std::vector<std::pair<const CapturedWindow*, Container*>> pairs;
            for (const auto& c : caps) {
                Container* m = match_container(e, c, used);
                // Winamp's own windows (its playlist, library, ...) in the skin's generic frame, as our UI opens
                // its stand-ins: the playlist with the status bar (the command buttons), the others without.
                if (!m)
                    if (const std::string a = winamp_window_alias(c.title); !a.empty() && a != "eq")
                        m = e.open_component("fb2k.harness." + a, widen(c.title), a == "pledit");
                if (m) used.push_back(m);
                pairs.push_back({&c, m});
            }
            for (const auto& c : e.containers())
                if (c->visible && std::find(used.begin(), used.end(), c.get()) == used.end()) c->hide();
            for (Container* c : used) {
                if (!c->visible) c->show();
            }
            std::set<std::string> open_aliases;
            for (const auto& c : caps)
                if (std::string a = winamp_window_alias(c.title); !a.empty()) open_aliases.insert(a);
            sync_toggle_buttons(e, open_aliases);
            run_for(e, 4.0, true); // as long as winamp_capture lets Winamp run before capturing (--wait 4)
            const std::wstring skin_out = out + L"\\" + name;
            CreateDirectoryW(skin_out.c_str(), nullptr);
            double worst = 0, total_diff = 0, total_px = 0;
            std::string lines;
            for (const auto& [c, m] : pairs) {
                char buf[512];
                if (!m) {
                    snprintf(buf, sizeof buf, "  %-28s %dx%d  no matching window in the skin\n", c->title.c_str(), c->w, c->h);
                    lines += buf;
                    continue;
                }
                // the layout of the captured size if the container has one (e.g. a shaded state), unless the current
                // one already has it (a skin's modes can share a size)
                if (!m->current || m->current->width() != c->w || m->current->height() != c->h)
                    for (const auto& l : m->layouts)
                        if (l.get() != m->current && l->width() == c->w && l->height() == c->h) {
                            m->switch_to(l.get());
                            break;
                        }
                // else the captured size, as the real UI restores a window the user resized (the layout's
                // minimum/maximum still apply)
                if (m->current && (m->current->width() != c->w || m->current->height() != c->h)) m->current->set_size(c->w, c->h);
                run_for(e, 0.1, true);
                Surface wa, ours;
                if (!read_png(c->png, wa) || !m->current) continue;
                e.render(*m->current, ours);
                const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(m->id) + L".png");
                // A stand-in frame: Winamp's playlist or library content isn't drawn here (the UI hosts
                // foobar2000's), so it's listed for its frame and title but kept out of the totals.
                const bool frame_only = m->id.rfind("fb2k.harness.", 0) == 0;
                if (!frame_only) {
                    worst = std::max(worst, share);
                    const double px = double(std::max(wa.width(), ours.width())) * std::max(wa.height(), ours.height());
                    total_diff += share * px;
                    total_px += px;
                }
                snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ%s\n", c->title.c_str(), m->id.c_str(), wa.width(),
                         wa.height(), ours.width(), ours.height(), share * 100, frame_only ? " (frame only: content not drawn)" : "");
                lines += buf;
            }
            // Other modes, captured after a click (winamp_capture --modes): modes.txt "id<TAB>layout<TAB>png".
            std::ifstream modes_in(cap_dir + L"\\modes.txt");
            for (std::string line; std::getline(modes_in, line);) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const std::vector<std::string> f = split(line, '\t');
                if (f.size() < 3) continue;
                char buf[512];
                Container* m = e.find_container(f[0]);
                Layout* l = m ? m->get_layout(f[1]) : nullptr;
                Surface wa, ours;
                if (!l || !read_png(cap_dir + L"\\" + widen(f[2]), wa)) {
                    snprintf(buf, sizeof buf, "  %-28s %-12s no such layout or capture\n", ("[" + f[1] + "]").c_str(), f[0].c_str());
                    lines += buf;
                    continue;
                }
                if (!m->visible) m->show();
                m->switch_to(l);
                run_for(e, 0.1, true);
                e.render(*l, ours);
                const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(m->id + "_" + f[1]) + L".png");
                worst = std::max(worst, share);
                const double px = double(std::max(wa.width(), ours.width())) * std::max(wa.height(), ours.height());
                total_diff += share * px;
                total_px += px;
                snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", ("[" + f[1] + "]").c_str(), m->id.c_str(),
                         wa.width(), wa.height(), ours.width(), ours.height(), share * 100);
                lines += buf;
            }
            // The skin's About page (winamp_capture's about_WxH.png): skin.about.group drawn at that size.
            WIN32_FIND_DATAW afd;
            HANDLE ah = FindFirstFileW((cap_dir + L"\\about_*.png").c_str(), &afd);
            if (ah != INVALID_HANDLE_VALUE) {
                FindClose(ah);
                Surface wa, ours;
                if (read_png(cap_dir + L"\\" + afd.cFileName, wa)) {
                    char buf[512];
                    if (e.render_group("skin.about.group", wa.width(), wa.height(), ours)) {
                        const double share = compare_images(wa, ours, skin_out + L"\\about.png");
                        worst = std::max(worst, share);
                        const double px = double(wa.width()) * wa.height();
                        total_diff += share * px;
                        total_px += px;
                        snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", "[about]", "skin.about.group", wa.width(),
                                 wa.height(), ours.width(), ours.height(), share * 100);
                    } else {
                        snprintf(buf, sizeof buf, "  %-28s skin.about.group not drawn\n", "[about]");
                    }
                    lines += buf;
                }
            }
            char head[256];
            snprintf(head, sizeof head, ": %.1f%% of all pixels differ, worst window %.1f%%\n", total_px ? total_diff / total_px * 100 : 0.0, worst * 100);
            results.push_back({worst, block + head + lines});
            e.stop();
        } catch (const std::exception& ex) {
            results.push_back({2.0, block + ": load failed: " + ex.what() + "\n"});
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(results.begin(), results.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::ofstream rep(out + L"\\report.txt");
    for (const auto& [w, b] : results) rep << b;
    for (const auto& [w, b] : results) printf("%s", b.c_str());
    return 0;
}

// The click plan for winamp_capture --modes (see the top of the file).
int modes(const std::wstring& dir, const std::wstring& plan, const std::vector<std::wstring>& names) {
    std::vector<std::wstring> skins = names;
    if (skins.empty()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*.wal").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do skins.push_back(std::wstring(fd.cFileName).substr(0, wcslen(fd.cFileName) - 4));
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    std::ofstream out(plan, std::ios::binary | std::ios::trunc);
    int n = 0;
    for (const auto& name : skins) {
        const std::wstring path = find_skin(dir, name);
        if (path.empty()) continue;
        FakeHost host;
        host.idle = true;
        try {
            Engine e(host, SkinData::load(path));
            e.use_simulated_clock();
            e.start();
            run_for(e, 0.5, true);
            for (const auto& c : e.containers()) {
                Layout* l = c->current;
                if (!c->visible || !l || c->dynamic) continue;
                std::set<std::string> done;
                std::function<void(Group&)> walk = [&](Group& g) {
                    for (const auto& o : g.children) {
                        if (auto* sub = dynamic_cast<Group*>(o.get())) walk(*sub);
                        if (!o->is_visible() || o->ghost) continue;
                        std::string target, kind;
                        if (auto* b = dynamic_cast<Button*>(o.get()); b && b->action == "switch") {
                            target = b->param;
                            kind = "click";
                        } else if (const std::string a = to_lower(o->dblclick_action); a.rfind("switch;", 0) == 0) {
                            target = o->dblclick_action.substr(7);
                            kind = "dblclick";
                        } else if (a == "switch") {
                            target = o->dblclick_param;
                            kind = "dblclick";
                        }
                        Layout* to = target.empty() ? nullptr : c->get_layout(target);
                        if (!to || to == l || done.count(to->id)) continue;
                        // a visible point of the object, inside the window, where it is the topmost one hit
                        const RECT r = o->rect();
                        bool found = false;
                        POINT pt{};
                        for (int yy = r.top + 1; yy < r.bottom - 1 && !found; yy += 2)
                            for (int xx = r.left + 1; xx < r.right - 1 && !found; xx += 2) {
                                if (xx < 0 || yy < 0 || xx >= l->width() || yy >= l->height()) continue;
                                const POINT p{xx, yy};
                                for (GuiObject* hit = l->hit_child(p); hit && !found; hit = hit->parent())
                                    if (hit == o.get()) found = true, pt = p;
                            }
                        if (!found) continue;
                        done.insert(to->id);
                        out << narrow(name) << '\t' << c->id << '\t' << narrow(c->name) << '\t' << l->id << '\t' << to->id << '\t' << kind
                            << '\t' << pt.x << '\t' << pt.y << "\r\n";
                        ++n;
                    }
                };
                walk(*l);
            }
            e.stop();
        } catch (const std::exception&) {
        }
    }
    printf("%d mode switches\n", n);
    return 0;
}

LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    printf("CRASH code=%08lX at +0x%llX\n", ep->ExceptionRecord->ExceptionCode,
           (unsigned long long)(reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress) - base));
    void* frames[32];
    const USHORT n = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) printf("  frame +0x%llX\n", (unsigned long long)(reinterpret_cast<uintptr_t>(frames[i]) - base));
#if defined(_M_X64)
    // walk from the faulting context
    CONTEXT ctx = *ep->ContextRecord;
    for (int i = 0; i < 24; ++i) {
        DWORD64 img = 0;
        auto* rf = RtlLookupFunctionEntry(ctx.Rip, &img, nullptr);
        if (!rf) break;
        void* hd = nullptr;
        DWORD64 est = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, ctx.Rip, rf, &ctx, &hd, &est, nullptr);
        if (!ctx.Rip) break;
        printf("  ctx +0x%llX\n", (unsigned long long)(ctx.Rip - base));
    }
#endif
    fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    ULONG guarantee = 128 * 1024;
    SetThreadStackGuarantee(&guarantee);
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* ep) -> LONG {
        const DWORD code = ep->ExceptionRecord->ExceptionCode;
        if (code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_ACCESS_VIOLATION) {
            crash_filter(ep);
            TerminateProcess(GetCurrentProcess(), 3);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    });
    SetUnhandledExceptionFilter(crash_filter);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (argc >= 4 && std::wstring(argv[1]) == L"--batch") return batch(argv[2], argv[3]);
    if (argc >= 6 && std::wstring(argv[1]) == L"--sheet") return sheet(argv[2], argv[3], _wtoi(argv[4]), _wtoi(argv[5]));
    if (argc >= 5 && std::wstring(argv[1]) == L"--compare") return compare(argv[2], argv[3], argv[4]);
    if (argc >= 4 && std::wstring(argv[1]) == L"--modes") return modes(argv[2], argv[3], std::vector<std::wstring>(argv + 4, argv + argc));
    if (argc < 3) {
        printf("usage: modern_harness <skin> <outdir> [seconds] | --batch <dir> <report> | --compare <skins> <captures> <outdir> | --modes <skins> <plan.txt> [skin ...]\n");
        return 2;
    }
    return single(argv[1], argv[2], argc > 3 ? _wtof(argv[3]) : 1.0);
}
