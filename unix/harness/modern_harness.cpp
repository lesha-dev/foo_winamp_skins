// Development harness for the modern skin engine (not shipped): loads a .wal, runs its scripts without
// windows and writes every shown layout to PNG.
//
//   modern_harness.exe <skin.wal|folder> <out_dir> [seconds]
//   modern_harness.exe --batch <skins_dir> <report.txt> [skin ...]
//     per skin (all .wal in skins_dir, or the named ones): warnings, log lines and "param unknown/value/ignored" lines (Engine::note_param_gap);
//     then everything counted over all skins, most common first.
//   modern_harness.exe --compare <skins_dir> <captures_dir> <out_dir> [skin ...]
//     captures_dir: winamp_capture's output (<skin>\windows.txt + PNGs). For each captured skin (or the named
//     ones), opens the
//     windows Winamp had open, renders them idle (nothing playing, like the captures) and writes
//     <out_dir>\<skin>\<window>.png (Winamp | ours | differing pixels in red; only a window that differs) and <out_dir>\report.txt,
//     worst skins first. Mode captures (winamp_capture --modes: <skin>\modes.txt) are compared with the
//     window switched to that layout. Also writes our render alone (composited on black, as compared) to
//     <out_dir>\<skin>\ours\<window>.png and one line per compared window to <out_dir>\results.tsv:
//     "skin<TAB>key<TAB>winamp png<TAB>ours png<TAB>frame_only 0/1<TAB>share" (key: container id,
//     "<id>:<layout>" for a mode capture, "prefs-about": the about page in Preferences); a skin that can't be compared gets a "#error" key line
//     with the reason. Then every other layout of every declared window (playlists aside) is rendered too,
//     as "<id>:<layout>" lines with no Winamp png (for the golden comparison). This is the input of tests/skintest.py.
//   modern_harness.exe --modes <skins_dir> <plan.txt> [skin ...]
//     The click plan for winamp_capture / fb2k_capture --modes: how to open every declared window (a TOGGLE
//     button in an open window) and switch every window to each of its other layouts (a SWITCH button or
//     dblclickaction), as click sequences from a fresh start; see modes().

#include <sstream>
#include <functional>
#include <set>
#include "modern/objects.h"
#include "modern/engine.h"
#include "modern/list_colors.h"

#include <wincodec.h>
#include <wrl/client.h>
#include "trim.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <string>

using namespace wsz::modern;
using Microsoft::WRL::ComPtr;

namespace {

// The color theme the skin is tested in (the capture's plan "#colortheme<TAB>skin<TAB>gammaset", from skins.txt; the
// single render's COLORTHEME): every host starts with it as the theme saved for the skin, as the capture tools set it
// in Winamp's studio.xnf and foobar2000's profile.
static std::wstring g_color_theme;
// The skin's script settings the tests start with (the plan's "#config" lines, skins.txt's config.<guid>/<attribute>),
// as the store keys a ConfigAttribute reads: "config:<guid, lower case>/<attribute>"
static std::map<std::wstring, std::wstring> g_configs;

// The playlist holders of a layout the real UI gives its command bar (modern_ui's find_playlist_holders: a
// component or windowholder of Winamp's playlist; not a PlaylistEditor, a Wasabi ListWnd without one).
static void playlist_bar_holders(Group& g, std::vector<GuiObject*>& out) {
    for (const auto& c : g.children) {
        if (auto* sub = dynamic_cast<Group*>(c.get())) {
            playlist_bar_holders(*sub, out);
            continue;
        }
        if (!c->is_a(cls::WindowHolder) || c->tag == "playlisteditor") continue;
        const std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
        if (ref.find("45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d") != std::string::npos || ref.find("guid:pl") != std::string::npos) out.push_back(c.get());
    }
}

class FakeHost : public Host {
public:
    // as the UI's: the playlist's command buttons in the status bar its holder takes (playlist_status), which leaves
    // them room (paint_playlist_standin draws them)
    std::pair<int, int> status_button_widths(const GuiObject& status) override {
        if (!engine) return {0, 0};
        Group* root = status.parent();
        while (root && root->parent()) root = root->parent();
        if (!root) return {0, 0};
        std::vector<GuiObject*> hs;
        playlist_bar_holders(*root, hs);
        for (GuiObject* h : hs)
            if (playlist_status(*h) == &status) return status_button_span(*engine, status);
        return {0, 0};
    }
    std::vector<std::string> log_lines;
    std::map<std::wstring, std::wstring> store;
    int status = 1;
    bool idle = false; // nothing loaded, as in the Winamp captures
    RECT work_area{0, 0, 1920, 1080};
    RECT viewport() override { return work_area; }
    // the Winamp captures' screen (the sandbox's), not the desktop the harness runs on
    SIZE screen_size() override { return {1920, 1200}; }
    int play_status() override { return idle ? 0 : status; }
    bool quiet = false; // probes for the click plan: no prints
    // System.getMousePosX/Y: the screen point a "hover" plan step put the mouse on (else 0,0, as before)
    // parked as the capture tools park it (capture_util.h park_cursor: the screen's right edge, half way down; the
    // sandbox's 1920x1200 screen), off the windows: not over any object (GuiObject.isMouseOverRect)
    POINT cursor{1919, 600};
    POINT cursor_pos() override { return cursor; }
    // layout_hash's cache: each shown layout's pixel hash, until the engine invalidates it (a skin's 4000x3000
    // window, Scattershot's button canvas, rendered 100 times per settle_wait made its plan take hours)
    struct LayoutHash {
        int w = 0, h = 0;
        std::vector<RECT> looping;
        uint64_t pixels = 0;
    };
    std::map<Layout*, LayoutHash> layout_hashes;
    std::set<Layout*> dirty;
    void invalidate(Layout* l) override { dirty.insert(l); }
    void navigate_url(const std::wstring& url) override { if (!quiet) printf("navigate: %s\n", narrow(url).c_str()); }
    // ALTFONTS=1: Winamp's "Alternate Fonts" option on (7-bit texts keep their font); ALTFONTS=2: for every text.
    bool alt_fonts() override { return getenv("ALTFONTS") != nullptr; }
    bool alt_fonts_keep_7bit() override { const char* v = getenv("ALTFONTS"); return !v || atoi(v) != 2; }
    // a video started by System.playFile: foobar2000 plays none (a Playback error dialog), Winamp plays it in its own
    // time (austinold's drawer handle: austin.nsv); --modes leaves such clicks out
    bool played_video = false;
    // Application.shutdown (the player exits: action "close" from no window): --modes leaves such clicks out, Winamp
    // being gone after them (Ryoko_Asakura__Winamp_Skin_1_1's player.close, after its fade-out)
    bool app_closed = false;
    // the player minimized (System.minimizeApplication, a MINIMIZE button): --modes leaves such clicks out too, Winamp's
    // windows being gone from the screen after them (AudioRack, Helloween)
    bool app_minimized = false;
    void minimize_application() override { app_minimized = true; }
    static bool is_video(const std::string& f) {
        const std::string x = to_lower(f.substr(f.find_last_of('.') == std::string::npos ? f.size() : f.find_last_of('.')));
        for (const char* v : {".nsv", ".avi", ".wmv", ".asf", ".mpg", ".mpeg", ".mov", ".flv", ".m4v", ".mkv"})
            if (x == v) return true;
        return false;
    }
    void play_file(const std::wstring& f) override {
        if (!quiet) printf("playfile: %s\n", narrow(f).c_str());
        if (is_video(narrow(f))) played_video = true;
    }
    // System.playFile of a skin's own file (Lou_Reed_-_The_Raven's talking clock): played as Winamp plays it, the
    // playlist cleared and the file its only item, from 0:00 on the engine's clock until its end, then stopped
    // (its title and length kept); title "<artist> - <title>" (as Winamp's songname text shows it) from its ID3v1 tag, length and rate from its
    // MPEG audio frame header (constant bit rate)
    void play_skin_file(const std::string& rel, const std::vector<uint8_t>& d) override {
        if (!quiet) printf("playfile: skin file %s (%zu bytes)\n", rel.c_str(), d.size());
        if (is_video(rel)) played_video = true;
        if (!engine) return;
        played = mp3_info(rel, d);
        played_path = widen(rel);
        idle = false;
        status = 1;
        play_start = engine->now();
        title_text = played.title;
        len_ms = played.len_ms;
        engine->on_title_changed();
        engine->on_play_status_changed();
    }
    struct Played {
        bool on = false;
        std::wstring title;
        int len_ms = 0, kbps = 0, rate = 0, channels = 0;
    } played;
    double play_start = 0;
    static Played mp3_info(const std::string& rel, const std::vector<uint8_t>& d) {
        Played p;
        p.on = true;
        size_t end = d.size(), i = 0;
        std::string artist, title;
        auto field = [&](size_t at) { std::string s(reinterpret_cast<const char*>(&d[at]), 30); s.resize(strnlen(s.c_str(), 30)); while (!s.empty() && s.back() == ' ') s.pop_back(); return s; };
        if (end >= 128 && memcmp(&d[end - 128], "TAG", 3) == 0) {
            title = field(end - 125);
            artist = field(end - 95);
            end -= 128;
        }
        if (end >= 10 && memcmp(d.data(), "ID3", 3) == 0) i = 10 + ((d[6] & 127) << 21 | (d[7] & 127) << 14 | (d[8] & 127) << 7 | (d[9] & 127));
        while (i + 4 <= end && !(d[i] == 0xFF && (d[i + 1] & 0xE0) == 0xE0)) ++i;
        if (i + 4 <= end) {
            static const int l3_v1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
            static const int l3_v2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
            static const int rates[3] = {44100, 48000, 32000};
            const int ver = (d[i + 1] >> 3) & 3; // 3: MPEG 1, 2: MPEG 2, 0: MPEG 2.5
            p.kbps = (ver == 3 ? l3_v1 : l3_v2)[d[i + 2] >> 4];
            const int sr = (d[i + 2] >> 2) & 3;
            p.rate = sr < 3 ? rates[sr] / (ver == 3 ? 1 : ver == 2 ? 2 : 4) : 0;
            p.channels = (d[i + 3] >> 6) == 3 ? 1 : 2;
            if (p.kbps) p.len_ms = int((end - i) * 8 / p.kbps);
        }
        std::string name = rel.substr(rel.find_last_of('/') + 1);
        p.title = widen(!title.empty() ? (artist.empty() ? title : artist + " - " + title) : name.substr(0, name.rfind('.')));
        return p;
    }
    // a played file's end: stopped there, at 0:00 (run_for, each tick)
    void tick() {
        if (!played.on || status != 1 || !engine || (engine->now() - play_start) * 1000 < played.len_ms) return;
        status = 0;
        engine->on_play_status_changed();
    }
    int pos_ms = 83000, len_ms = 241000;
    int position_ms() override {
        if (played.on) return status == 1 && engine ? std::min(played.len_ms, int((engine->now() - play_start) * 1000)) : 0;
        return idle ? 0 : pos_ms;
    }
    int length_ms() override { return idle ? -1 : len_ms; }
    // System.getPlaylistIndex/Length: the tracks state's 4 test tracks, the current one (else an empty playlist)
    int pl_index = 0, pl_length = 0;
    int playlist_index() override { return pl_index; }
    int playlist_length() override { return pl_length; }
    // PlEdit: the same test tracks
    int pledit_count() override { return pl_length; }
    int pledit_index() override { return pl_index; }
    std::wstring pledit_title(int i) override {
        static const wchar_t* const t[] = {L"Sweep 20 Hz - 20 kHz, -12 dBFS, 20 s", L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, 0 dBFS, 2 s each",
                                           L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each", L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -12 dBFS, 2 s each"};
        return i >= 0 && i < std::min(pl_length, 4) ? std::wstring(L"Visualizer test - ") + t[i] : std::wstring();
    }
    std::wstring pledit_file(int i) override {
        static const wchar_t* const f[] = {L"01 Sweep", L"02 Tones", L"03 Tones", L"04 Tones"};
        return i >= 0 && i < std::min(pl_length, 4) ? std::wstring(L"C:\\Music\\") + f[i] + L".mp3" : std::wstring();
    }
    // the test tracks' lengths (skintest.py TRACKS: the Tones cut to 22.1 s)
    std::wstring pledit_metadata(int i, const std::wstring& field) override {
        static const int len[] = {20000, 22100, 22100, 22100};
        if (i < 0 || i >= std::min(pl_length, 4)) return {};
        std::wstring f = field;
        for (auto& ch : f) ch = towlower(ch);
        if (f == L"length") return std::to_wstring(len[i]);
        if (f == L"filename") return pledit_file(i);
        return {};
    }
    std::wstring title_text = L"1. Artist - Song Title (harness)";
    std::wstring title() override { return idle ? L"" : title_text; }
    // the playing file: a skin's own (playFile), else the test tracks' third, an MP3 as Winamp's
    std::wstring play_item_string() override { return idle ? L"" : played.on ? played_path : L"C:\\Music\\03 Tones.mp3"; }
    std::wstring played_path;
    // System.getDecoderName: Winamp's MP3 decoder (in_mp3) for an .mp3 name, as Winamp lists it; none for others
    std::wstring decoder_name(const std::wstring& arg) override {
        const size_t dot = arg.rfind(L'.');
        return dot != std::wstring::npos && _wcsicmp(arg.c_str() + dot, L".mp3") == 0 ? L"Nullsoft MPEG Audio Decoder v4.6" : L"";
    }
    // the playing track's tags (getPlayItemMetaDataString): none unless a state sets them
    std::wstring tag_artist, tag_album, tag_title;
    std::wstring metadata(const std::wstring& field) override {
        if (idle) return {};
        std::wstring f = field;
        for (auto& ch : f) ch = towlower(ch);
        if (f == L"artist") return tag_artist;
        if (f == L"album") return tag_album;
        if (f == L"title") return tag_title;
        // as foobar2000's (modern_ui.cpp metadata): "length" in ms, "bitrate" in kbps, "stereo"/"vbr" as "1"/"0"
        if (f == L"length") return length_ms() > 0 ? std::to_wstring(length_ms()) : std::wstring();
        if (f == L"bitrate") return bitrate() > 0 ? std::to_wstring(bitrate()) : std::wstring();
        if (f == L"stereo") return channels() >= 2 ? L"1" : L"0";
        if (f == L"vbr") return L"0";
        // the playing file's path (Azenis_2's file type: getExtension of it)
        if (f == L"filename") return play_item_string();
        return {};
    }
    std::wstring song_info() override {
        if (played.on) return status ? std::to_wstring(played.kbps) + L"kbps " + (played.channels == 1 ? L"mono " : L"stereo ") + std::to_wstring(played.rate / 1000) + L"." + std::to_wstring(played.rate / 100 % 10) + L"kHz" : L"";
        return idle ? L"" : L"320kbps stereo 44.1kHz";
    }
    // the test tracks (skintest): the first (0:20) selected of four, 1:26 in all
    std::wstring playlist_info() override {
        if (played.on) return L"0:00/" + std::to_wstring(played.len_ms / 60000) + (played.len_ms / 1000 % 60 < 10 ? L":0" : L":") + std::to_wstring(played.len_ms / 1000 % 60);
        return idle ? L"0:00/0:00" : L"0:20/1:26";
    }
    // PlDir lists: foobar2000's default playlist; idle (as Winamp's captures, no Media Library playlists): none
    std::vector<PlaylistEntry> playlists() override {
        if (idle || played.on) return {};
        return {{L"Default", 3, 4 * 60 + 18}, {L"Library Selection", 128, 9 * 3600 + 7 * 60 + 41}};
    }
    int active_playlist() override { return idle ? -1 : 0; }
    int bitrate() override { return played.on ? (status ? played.kbps : 0) : idle ? 0 : 320; }
    int samplerate() override { return played.on ? (status ? played.rate : 0) : idle ? 0 : 44100; }
    int channels() override { return played.on ? (status ? played.channels : 0) : idle ? 0 : 2; }
    // Winamp's Settings.clean volume (200); a script's setVolume sticks, as in Winamp (ProtoType sets 127 at load,
    // then cuts its volume arc by getVolume)
    int vol = 200;
    int volume() override { return vol; }
    int vu = 0; // the VU meter (0..255): 0 unless the tracks state is simulated (settle_tracks)
    int vu_meter(bool) override { return idle ? 0 : vu; }
    void set_volume(int v) override {
        const int old = vol;
        vol = std::clamp(v, 0, 255);
        if (!quiet) printf("set_volume %d\n", v);
        // a change is announced, as foobar2000's volume callback (and Winamp's) does: Copter's mute button
        // empties its volume bar from onVolumeChanged
        if (vol != old && engine) engine->on_volume_changed();
    }
    int pan = 0; // Winamp's config_pan: a script's balance setPosition sticks (EMP's 128 at load)
    int balance() override { return pan; }
    void set_balance(int v) override { pan = std::clamp(v, -127, 127); }
    int eq[11] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}; // bands 0..9, preamp; Winamp's 0 dB (level 31) reads 1
    int eq_band(int b) override { return b >= 0 && b < 10 ? eq[b] : 0; }
    void set_eq_band(int b, int v) override { if (b >= 0 && b < 10) eq[b] = v; }
    int eq_preamp() override { return eq[10]; }
    // as gen_ff (and foobar2000's host): the preamp reads back its level's value (Winamp's levels 0..63, 31 = 0 dB),
    // not the one set (X-Theme's preamp thumb, placed from it)
    void set_eq_preamp(int v) override { eq[10] = (63 - std::clamp(63 - (std::clamp(v, -127, 127) + 127) / 4, 0, 63)) * 4 - 127; }
    std::vector<BucketItem> bucket_items() override {
        return {{"pledit", L"Playlist Editor", true}, {"library", L"Album List", false}, {"vis", L"Spectrum", false}};
    }
    // Winamp's analyser data: a falling spectrum with ripples and a sine scope.
    bool sa_data(int* spec, int* scope) override {
        if (idle || status < 0) return false; // paused (-1): nothing new
        for (int i = 0; i < 75; ++i) spec[i] = int(255 * 0.9f * (1.0f - i / 90.0f) * (0.6f + 0.4f * ((i * 7) % 5) / 4.0f));
        for (int i = 0; i < 75; ++i) scope[i] = int(std::lround(10 * std::sin(i / 6.0)));
        spec[75] = scope[0] & 0xFF;
        return true;
    }
    std::wstring get_private(const std::wstring& s, const std::wstring& k, const std::wstring& d) override {
        auto it = store.find(s + L"/" + k);
        if (it == store.end() && !g_color_theme.empty() && s == L"foo_winamp_skins" && k.rfind(L"colortheme:", 0) == 0) return g_color_theme;
        if (it == store.end())
            if (auto c = g_configs.find(s + L"/" + k); c != g_configs.end()) return c->second;
        return it == store.end() ? d : it->second;
    }
    void set_private(const std::wstring& s, const std::wstring& k, const std::wstring& v) override { store[s + L"/" + k] = v; }
    // STATE's "size:<container>/<layout>" = "w,h": the saved size of a window resized by the user (ModernUI's pos2)
    bool saved_size(Layout& l, int& w, int& h) override {
        auto it = store.find(L"size:" + widen(l.container ? l.container->id : std::string()) + L"/" + widen(l.id));
        return it != store.end() && swscanf_s(it->second.c_str(), L"%d,%d", &w, &h) == 2;
    }
    // Wasabi's "Spectrum analyzer mode": the spectrum, as the capture tools start Winamp and foobar2000 without
    // tracks (SA=0 off, 2 oscilloscope); the tracks state has it off
    int sa_mode = 1;
    bool cfg_attrib(const std::string& key, int& v) override {
        if (key == cfg_tooltips) {
            v = tooltips;
            return true;
        }
        if (key == cfg_docking) { // Winamp's default, foobar2000's (config::snap)
            v = docking;
            return true;
        }
        if (key == cfg_shuffle || key == cfg_repeat) { // the test Winamp's and foobar2000's: off
            v = key == cfg_shuffle ? shuffle : repeat;
            return true;
        }
        if (key != cfg_sa_mode) return false;
        v = sa_mode;
        return true;
    }
    int tooltips = 1; // Winamp's default, foobar2000's (config::tooltips)
    int docking = 1;
    int shuffle = 0, repeat = 0;
    void set_cfg_attrib(const std::string& key, int v) override {
        if (key == cfg_tooltips) tooltips = v;
        if (key == cfg_docking) docking = v;
        if (key == cfg_shuffle) shuffle = v;
        if (key == cfg_repeat) repeat = v;
        if (key != cfg_sa_mode || sa_mode == v) return;
        sa_mode = v;
        if (engine) engine->sync_cfg_objects(); // every Vis follows, as in the real UI
    }
    void log(const std::string& m) override { log_lines.push_back(m); }
    void log_debug(const std::string& m) override { log_lines.push_back(m); } // reported as the rest (UNSUPPORTED.txt)
    // SWITCH and TOGGLE as the real UI does them (the rest are player actions: ignored)
    Engine* engine = nullptr;
    void action(const std::string& action, const std::string& param, Layout* from) override;
    int message_box(const std::wstring& t, const std::wstring& title, int, bool, bool&) override {
        log_lines.push_back("messagebox: " + narrow(title) + ": " + narrow(t));
        return 0;
    }
};

// keep_alpha: with its transparency (what the comparisons use: captures keep theirs too), else on mid gray.
bool write_png(const Surface& s, const std::wstring& path, bool keep_alpha = false) {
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
    // without its transparent right and bottom (trimmed_size), as the capture tools write a window
    int w = s.width(), h = s.height();
    trimmed_size(s.data(), s.width(), s.width(), s.height(), w, h);
    if (w <= 0 || h <= 0) return false;
    fr->SetSize(w, h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetPixelFormat(&fmt);
    // Surfaces are premultiplied; the PNG has straight alpha. Else composited over mid gray (transparency as gray).
    std::vector<uint32_t> px(size_t(w) * h);
    for (int y = 0; y < h; ++y) std::copy_n(s.data() + size_t(y) * s.width(), w, px.data() + size_t(y) * w);
    for (auto& p : px) {
        if (!keep_alpha) {
            p = over(0xFF808080u, p);
            continue;
        }
        // As the capture tools read a window (capture_util.h grab_transparent: over black and over white, the white
        // shot saturating): the same for ordinary pixels; a premultiplied channel above alpha (a color theme
        // brightening a semi-transparent edge, CD_Amp) comes out as more alpha.
        const int a0 = int(p >> 24);
        if (a0 == 255) continue;
        int d = 0;
        for (int sh = 0; sh < 24; sh += 8) {
            const int c = int((p >> sh) & 255);
            d += std::min(255, c + 255 - a0) - c;
        }
        const int a = 255 - (d + 1) / 3;
        if (a <= 0) {
            p = 0;
            continue;
        }
        uint32_t q = uint32_t(a) << 24;
        for (int sh = 0; sh < 24; sh += 8) q |= uint32_t(std::min(255, (int((p >> sh) & 255) * 255 + a / 2) / a)) << sh;
        p = q;
    }
    fr->WritePixels(h, w * 4, UINT(px.size() * 4), reinterpret_cast<BYTE*>(px.data()));
    fr->Commit();
    enc->Commit();
    return true;
}

// The playlist's command buttons in a status bar, as the UI's bar paints them (paint_bar): the skin's button art,
// the labels in Tahoma (GDI) in the skin's button text colour.
static void paint_status_buttons(Engine& e, const GuiObject& status, Surface& s) {
    const RECT sr = status.rect();
    static HFONT font = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                    CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Tahoma");
    for (int k = 0; k < 5; ++k) {
        const RECT r = status_button_rect(e, status, sr, k);
        if (IsRectEmpty(&r)) continue;
        draw_button_art(e.skin(), s, r, false, 255);
        // the label: drawn into a copy of the pixels there, copied back (their alpha kept)
        const RECT c{std::max<LONG>(r.left, 0), std::max<LONG>(r.top, 0), std::min<LONG>(r.right, s.width()), std::min<LONG>(r.bottom, s.height())};
        const int w = c.right - c.left, h = c.bottom - c.top;
        if (w <= 0 || h <= 0) continue;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp) {
            DeleteDC(dc);
            continue;
        }
        HGDIOBJ old = SelectObject(dc, bmp);
        auto* px = static_cast<uint32_t*>(bits);
        for (int y = 0; y < h; ++y)
            memcpy(px + size_t(y) * w, s.data() + size_t(c.top + y) * s.width() + c.left, size_t(w) * 4);
        HGDIOBJ old_font = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, e.skin().button_text());
        RECT tr{r.left - c.left, r.top - c.top, r.right - c.left, r.bottom - c.top};
        DrawTextW(dc, status_command_names[k], -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        GdiFlush();
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                uint32_t& d = s.data()[size_t(c.top + y) * s.width() + c.left + x];
                d = (px[size_t(y) * w + x] & 0xFFFFFFu) | (d & 0xFF000000u);
            }
        SelectObject(dc, old_font);
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
    }
}

// What the real UI shows in a layout's playlist holders (modern_ui: our playlist list, filled with the skin's playlist
// background; under it, or in the frame's status bar, Winamp's command buttons), as far as a harness can: the list
// area filled, the bar strip filled only where the skin leaves it transparent, the buttons in the status bar as the
// UI's bar paints them (paint_bar). No rows (idle).
void paint_playlist_standin(Group& root, Engine& e, Surface& s) {
    std::vector<GuiObject*> holders, editors;
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& c : g.children) {
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            // a PlaylistEditor: a Wasabi ListWnd, the skin's list background bitmap tiled, else the skin under it (modern_ui too)
            else if (c->is_a(cls::WindowHolder) && c->tag == "playlisteditor") editors.push_back(c.get());
            else if (c->is_a(cls::WindowHolder)) {
                const std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
                if (ref.find("45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d") != std::string::npos || ref.find("guid:pl") != std::string::npos) holders.push_back(c.get());
            }
        }
    };
    walk(root);
    BitmapRef lb = e.skin().bitmap("wasabi.list.background");
    if (!lb) lb = e.skin().bitmap("studio.list.background");
    for (GuiObject* h : editors)
        if (lb && h->is_visible() && h->width() > 0 && h->height() > 0) {
            s.push_clip(h->rect());
            s.tile(lb, h->rect());
            s.pop_clip();
        }
    if (holders.empty()) return;
    const COLORREF bg = playlist_colors(e.skin()).background;
    const uint32_t fill = premul(255, GetRValue(bg), GetGValue(bg), GetBValue(bg));
    std::set<GuiObject*> drawn;
    for (GuiObject* h : holders) {
        if (!h->is_visible() || h->width() <= 0 || h->height() <= 0) continue;
        GuiObject* status = playlist_status(*h);
        const bool in_status = status && status->is_visible() && status->width() > 0 && status->height() > 0;
        if (in_status && drawn.insert(status).second) paint_status_buttons(e, *status, s);
        const RECT r = h->rect();
        s.fill(r, fill); // no button bar without a status bar (as Winamp: modern_ui sync_embedded)
        if (in_status && status->rect().top > r.bottom) {
            // as the UI's: not outside the window's region without desktop alpha (its rendered pixels: Tuneup_v1)
            const auto* lay = dynamic_cast<const Layout*>(&root);
            const RECT gap{r.left, r.bottom, r.right, status->rect().top};
            if (!lay || lay->desktop_alpha_on()) {
                s.fill_under(gap, fill);
            } else {
                for (int y = std::max<int>(gap.top, 0); y < std::min<int>(gap.bottom, s.height()); ++y)
                    for (int x = std::max<int>(gap.left, 0); x < std::min<int>(gap.right, s.width()); ++x)
                        if (s.data()[size_t(y) * s.width() + x] >> 24) s.fill_under(RECT{x, y, x + 1, y + 1}, fill);
            }
        }
    }
}

// A window as the real UI shows it: the playlist stand-in, then the layout's window alpha (modern_ui: the layered
// window's SourceConstantAlpha, Engine::opacity; a noparent layout's setAlpha, e.g. opensource_notifier's fade-in).
// A window as a capture shows it: painted twice before, as a real window has been repainted by then. What a paint
// leaves behind shows in the next ones: an effect layer's interpolation reads past its grid into what the last paint
// left in its scratch buffer (Wasabi's FxDynamicMove, kept in Layer::fx_render), so its first two paints (alike) differ
// from every later one, which Winamp and foobar2000 show (Vex's shade vis rings).
void render_for_capture(Engine& e, Layout& l, Surface& s) {
    Surface before;
    e.render(l, before);
    e.render(l, before);
    e.render(l, s);
}

void finish_window(Layout& l, Engine& e, Surface& s) {
    paint_playlist_standin(l, e, s);
    const int a = std::clamp(e.opacity(&l), 0, 255);
    if (a == 255) return;
    uint32_t* p = s.data();
    for (size_t i = 0, n = size_t(s.width()) * s.height(); i < n; ++i) {
        const uint32_t c = p[i];
        auto ch = [&](int sh) { return ((((c >> sh) & 0xFF) * uint32_t(a) + 127) / 255) << sh; };
        p[i] = ch(24) | ch(16) | ch(8) | ch(0);
    }
}

void run_for(Engine& e, double seconds, bool simulated = false) {
    const double end = e.now() + seconds;
    if (simulated) { // batch: no waiting; steps of 10 ms that end on the end itself (summed, they'd overshoot it)
        for (;;) {
            if (auto* h = dynamic_cast<FakeHost*>(&e.host())) h->tick();
            e.tick();
            const double left = end - e.now();
            if (left <= 1e-9) break;
            e.advance_clock(std::min(0.01, left));
        }
        return; // ticked at the end too: a program held there has run its timers up to it (fb2k_capture)
    }
    while (e.now() < end) {
        if (auto* h = dynamic_cast<FakeHost*>(&e.host())) h->tick();
        e.tick();
        Sleep(10);
    }
    e.tick();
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
    if (const char* sa = getenv("SA")) host.sa_mode = atoi(sa);     // SA=0/1/2: the visualizer off, spectrum, oscilloscope
    if (const wchar_t* t = _wgetenv(L"TITLE")) host.title_text = t; // wide: getenv gives it in the ANSI code page
    if (const char* ps = getenv("POS")) host.pos_ms = atoi(ps); // POS=<ms>, LEN=<ms>: playback position and length
    if (const char* ls = getenv("LEN")) host.len_ms = atoi(ls);
    if (const wchar_t* ct = _wgetenv(L"COLORTHEME")) g_color_theme = ct; // COLORTHEME=<gammaset id>
    if (const char* wa = getenv("WORKAREA")) {
        int ww = 0, wh = 0;
        if (sscanf_s(wa, "%dx%d", &ww, &wh) == 2) host.work_area = RECT{0, 0, ww, wh};
    }
    // STATE=<file>: the stored settings (get/setPrivate*, the layouts' saved state) read from it before the start and
    // written back after the stop, one "key<TAB>value" line each (UTF-8): a second run is the program restarted.
    const char* state_file = getenv("STATE");
    if (state_file) {
        std::ifstream in(state_file, std::ios::binary);
        for (std::string line; std::getline(in, line);)
            if (const size_t tab = line.rfind('\t'); /* keys may hold tabs (menu labels) */ tab != std::string::npos) host.store[widen(line.substr(0, tab))] = widen(line.substr(tab + 1));
    }
    std::unique_ptr<Engine> e;
    try {
        e = std::make_unique<Engine>(host, SkinData::load(skin));
    } catch (const std::exception& ex) {
        printf("load failed: %s\n", ex.what());
        return 1;
    }
    e->start();
    // COMPONENT=<name>: opens a generic component window (a UI element window in the real UI);
    // STATUSBAR=1: in the frame with a status bar, as the playlist without a skin playlist window.
    if (const char* cn = getenv("COMPONENT"))
        if (Container* c = e->open_component("fb2k.element.test", widen(cn), getenv("STATUSBAR") != nullptr)) c->show();
    // SHOW=<container id>: shows that container. THEME=<gamma set>: applies a color theme.
    if (const char* sc = getenv("SHOW")) // SHOW=id[,id...]: also open these containers
        for (const std::string& id : split(sc, ','))
            for (const auto& c : std::vector<Ref<Container>>(e->containers())) // a copy: show() can add containers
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
    if (const wchar_t* et = _wgetenv(L"EDIT")) { // EDIT=<edit id>:<text>: typed into those edits, then Enter, with the 4 test tracks listed
        host.pl_length = 4;
        const std::wstring v = et;
        const size_t colon = v.find(L':');
        std::vector<EditBox*> boxes; // first: Enter can open windows
        const std::function<void(GuiObject&)> walk = [&](GuiObject& o) {
            if (auto* b = dynamic_cast<EditBox*>(&o); b && widen(b->id) == v.substr(0, colon)) boxes.push_back(b);
            if (auto* g = dynamic_cast<Group*>(&o))
                for (auto& c : g->children) walk(*c);
        };
        for (auto& c : e->containers())
            for (auto& l : c->layouts) walk(*l);
        for (EditBox* b : boxes) {
            b->edited(colon == std::wstring::npos ? L"" : v.substr(colon + 1));
            b->enter();
            // what a list of the results shows
            const std::function<void(GuiObject&)> lists = [&](GuiObject& o) {
                if (auto* gl = dynamic_cast<GuiList*>(&o))
                    for (int i = 0; i < gl->num_items(); ++i) printf("  list %s %d: %s\n", o.id.c_str(), i, narrow(gl->sub_text(i, 0)).c_str());
                if (auto* g = dynamic_cast<Group*>(&o))
                    for (auto& c : g->children) lists(*c);
            };
            for (auto& c : e->containers())
                for (auto& l : c->layouts)
                    if (l->shown) lists(*l);
        }
    }
    if (const char* lo = getenv("LAYOUT")) // LAYOUT=<container>:<layout>: switches to that layout
        if (const auto v = split(lo, ':'); v.size() == 2)
            for (const auto& c : e->containers())
                if (_stricmp(c->id.c_str(), v[0].c_str()) == 0)
                    if (Layout* l = c->get_layout(v[1])) c->switch_to(l);
    run_for(*e, secs);
    for (const auto& w : e->skin().warnings()) printf("warn: %s\n", w.c_str());
    for (const auto& w : e->skin().debug_warnings()) printf("warn: %s\n", w.c_str());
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
                if (GuiObject* o = l->hit_child(pt)) printf("  down handled=%d\n", o->mouse_down(pt, getenv("RBUTTON") ? MouseButton::right : MouseButton::left));
                if (getenv("CLICK")) // CLICK=1: also release (a full click); RBUTTON=1: right button
                    if (GuiObject* o = l->hit_child(pt)) o->mouse_up(pt, getenv("RBUTTON") ? MouseButton::right : MouseButton::left);
            }
            // WHERE=1: where the shown layout is after the clicks (screen position and size: a drawer opening upward)
            if (getenv("WHERE") && l->shown) printf("  at %d,%d %dx%d\n", l->screen_x, l->screen_y, l->width(), l->height());
            // MOVE=x,y: the layout moved there by a drag (onMove, then onEndMove); prints where scripts leave it.
            if (const char* mv = getenv("MOVE"); mv && l->shown) {
                l->screen_x = atoi(mv);
                l->screen_y = atoi(strchr(mv, ',') ? strchr(mv, ',') + 1 : mv);
                l->fire("onmove");
                printf("  after onMove: %d,%d %dx%d\n", l->screen_x, l->screen_y, l->width(), l->height());
                l->fire("onendmove");
                printf("  after onEndMove: %d,%d %dx%d\n", l->screen_x, l->screen_y, l->width(), l->height());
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
                        if (auto* b = dynamic_cast<Button*>(ch.get()); b && !b->action.empty())
                            printf("  %*s  action=%s param=%s ghost=%d\n", d * 2, "", b->action.c_str(), b->get_param("param").c_str(), b->ghost);
                        if (auto* sg = dynamic_cast<Group*>(ch.get())) dump(*sg, d + 1);
                    }
                };
                dump(*l, 0);
            }
            Surface s;
            e->render(*l, s);
            write_png(s, out + L"\\" + sanitize(c->id + "_" + l->id) + L".png");
            // SCALE=<factor>: also the window as a scaled one shows it (ModernUI::present), <id>_<layout>.scaled.png.
            if (const char* sc = getenv("SCALE")) {
                const double f = atof(sc);
                Surface big;
                big.scaled_from(s, std::max(1, int(std::lround(s.width() * f))), std::max(1, int(std::lround(s.height() * f))));
                write_png(big, out + L"\\" + sanitize(c->id + "_" + l->id) + L".scaled.png");
            }
        }
    }
    printf("skin options: %s\n", skin_declares_options(*e) ? "yes" : "no");
    { // the skin's about page, at the Preferences tab's size
        Surface s;
        if (e->render_group("skin.about.group", 480, 390, s)) write_png(s, out + L"\\skin.about.group.png");
    }
    e->stop();
    if (state_file) {
        std::ofstream o(state_file, std::ios::binary | std::ios::trunc);
        for (const auto& [k, v] : host.store) o << narrow(k) << '\t' << narrow(v) << '\n';
    }
    return 0;
}

std::wstring find_skin(const std::wstring& dir, const std::wstring& name);

// --tooltip <skin> <text> <out.png>: the skin's tooltip (Engine::open_tooltip, the mouse at 800,600) drawn, with its
// size and its tooltip.text's place and text width printed.
int tooltip(const std::wstring& path, const std::wstring& text, const std::wstring& out) {
    FakeHost host;
    Engine e(host, SkinData::load(path));
    e.start();
    if (!e.open_tooltip(text, POINT{800, 600})) {
        printf("no tooltip group\n");
        return 1;
    }
    Layout* l = e.tooltip_layout();
    if (!l) return 1;
    l->layout_now();
    printf("layout %d,%d %dx%d\n", l->screen_x, l->screen_y, l->width(), l->height());
    if (auto* t = dynamic_cast<Text*>(l->find_object("tooltip.text"))) {
        const RECT r = t->rect();
        printf("text rect %ld,%ld-%ld,%ld text_width %d drawn_width %d\n", r.left, r.top, r.right, r.bottom, t->text_width(), t->drawn_width());
    }
    if (GuiObject* g = l->find_object("tooltip.grid")) {
        const RECT r = g->rect();
        printf("grid rect %ld,%ld-%ld,%ld\n", r.left, r.top, r.right, r.bottom);
    }
    Surface s;
    e.render(*l, s);
    return write_png(s, out, true) ? 0 : 1;
}

// --scan <skin>: every script of a skin, loaded or not at startup (windows opened later, groups made by scripts):
// the gaps the engine logs when it loads each (unfired events, missing methods, no-ops called), one line per gap.
// With --dead: then each script no XML loads ("dead script: <file>") and the gaps only those add.
int scan(const std::wstring& path, bool dead) {
    FakeHost host;
    Engine e(host, SkinData::load(path));
    for (const auto& s : e.skin().script_files())
        if (!e.check_script(s)) printf("unreadable: %s\n", s.c_str());
    for (const auto& w : e.skin().warnings()) printf("warn: %s\n", w.c_str());
    for (const auto& w : e.skin().debug_warnings()) printf("warn: %s\n", w.c_str());
    for (const auto& l : host.log_lines) printf("%s\n", l.c_str());
    if (dead) {
        host.log_lines.clear();
        for (const auto& s : e.skin().script_files(false)) {
            printf("dead script: %s\n", s.c_str());
            e.check_script(s);
        }
        for (const auto& l : host.log_lines) printf("  dead only: %s\n", l.c_str());
    }
    return 0;
}

int batch(const std::wstring& dir, const std::wstring& report, const std::vector<std::wstring>& names) {
    std::ofstream rep(report);
    std::map<std::string, int> counts;
    std::vector<std::wstring> files; // file names in dir
    for (const auto& nm : names) {
        const std::wstring p = find_skin(dir, nm);
        if (p.empty()) {
            rep << narrow(nm) << ": FAILED not found\n";
            continue;
        }
        files.push_back(p.substr(dir.size() + 1));
    }
    if (names.empty()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*.wal").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return 1;
        do files.push_back(fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    int n = 0, failed = 0;
    for (const std::wstring& file : files) {
        const std::wstring path = dir + L"\\" + file;
        printf("%s\n", narrow(file).c_str());
        fflush(stdout);
        rep.flush();
        FakeHost host;
        ++n;
        try {
            Engine e(host, SkinData::load(path));
            e.use_simulated_clock();
            e.start();
            run_for(e, 0.3, true);
            // and every other script of the skin: those of windows opened later or groups scripts make
            for (const auto& sf : e.skin().script_files()) e.check_script(sf);
            int shown = 0;
            for (const auto& c : e.containers())
                for (const auto& l : c->layouts) {
                    if (!l->shown) continue;
                    ++shown;
                    Surface s;
                    e.render(*l, s);
                }
            std::vector<std::string> warnings = e.skin().warnings(); // debug ones too: the report's
            warnings.insert(warnings.end(), e.skin().debug_warnings().begin(), e.skin().debug_warnings().end());
            rep << narrow(file) << ": shown=" << shown << " warnings=" << warnings.size()
                << " log=" << host.log_lines.size() << "\n"; // then warnings, log lines, unsupported parameters
            for (const auto& w : warnings) {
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
            rep << narrow(file) << ": FAILED " << ex.what() << "\n";
        }
    }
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
    // winamp_capture's "skipped (duplicate)": open in Winamp, pixel for pixel another window's, not saved; opened here
    // too (Kaskus_v_1's spider windows light their toggle buttons), not compared
    bool duplicate = false;
    // Winamp's playlist editor among its child windows (windows.txt's last column, " | Playlist Editor | ..."): the
    // window holding it (tracks.txt has no child texts: the window of the same number in windows.txt)
    bool playlist = false;
    // Winamp's video window, untitled ("Winamp Video" among its child texts): open there, a TOGGLE of the video lit
    // (Ryoko_Asakura__Winamp_Skin_1_1_patched's openvideo)
    bool video = false;
};

// windows.txt's child window texts (" | a | b") naming Winamp's playlist editor
bool names_playlist(const std::string& children) {
    static const std::regex pl(R"(^\s*(Winamp )?Playlist Editor\s*$)", std::regex::icase);
    for (const std::string& t : split(children, '|'))
        if (std::regex_match(t, pl)) return true;
    return false;
}

// windows.txt: "#workarea<TAB>l,t,r,b", then "NN<TAB>class<TAB>title<TAB>x,y WxH<TAB>..."; skin windows only
// (Wasabi's BaseWindow_RootWnd).
// log/prefix: "tracks.txt"/"T" for the tracks state (its screenshots T<NN>_*.png).
std::vector<CapturedWindow> read_captures(const std::wstring& dir, RECT& work_area, const std::wstring& log = L"windows.txt",
                                          const std::wstring& prefix = L"") {
    std::vector<CapturedWindow> out;
    std::set<std::string> playlist_rows; // windows.txt's numbers of the windows holding Winamp's playlist
    std::set<std::string> video_rows;    // and of Winamp's video window
    {
        std::ifstream w(dir + L"\\windows.txt");
        for (std::string line; std::getline(w, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::vector<std::string> f = split(line, '\t');
            if (f.size() > 7 && f[0].size() == 2 && f[2].empty() && names_playlist(f.back())) playlist_rows.insert(f[0]);
            if (f.size() > 7 && f[0].size() == 2 && f[2].empty() && f.back().find("| Winamp Video |") != std::string::npos)
                video_rows.insert(f[0]);
        }
    }
    std::ifstream in(dir + L"\\" + log);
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
        // the title can hold a tab (a container name with %09 and its accelerator: wTunes' "Equalizer<TAB>Alt+G"):
        // the geometry is the first field after it that reads "x,y WxH"
        size_t g = 3;
        int gx = 0, gy = 0;
        while (g < f.size() && (sscanf_s(f[g].c_str(), "%d,%d %dx%d", &gx, &gy, &c.w, &c.h) != 4)) ++g;
        if (g == f.size()) continue;
        c.title = f[2];
        for (size_t i = 3; i < g; ++i) c.title += "\t" + f[i];
        c.playlist = prefix.empty() && c.title.empty() && playlist_rows.count(f[0]);
        c.video = prefix.empty() && c.title.empty() && video_rows.count(f[0]);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\" + prefix + widen(f[0]) + L"_*.png").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            c.png = dir + L"\\" + fd.cFileName;
            FindClose(h);
        } else if (const size_t s = g + 2; f.size() > s && f[s].rfind("skipped (duplicate)", 0) == 0) {
            c.duplicate = true;
        } else if (f.size() <= g + 2 || f[g + 2] != "skipped") {
            continue;
        }
        out.push_back(std::move(c)); // a skipped one (untested_window) still counts as open, for toggle buttons
    }
    // tracks.txt: no child texts, and the windows' order can differ (Steamed up 1.0's two untitled 530x723 ones):
    // an untitled window holds the playlist if the start state's most alike untitled one of its size did
    if (!prefix.empty()) {
        RECT unused{};
        std::vector<CapturedWindow> start = read_captures(dir, unused);
        for (auto& c : out) {
            // the video window, skipped (no screenshot): the start's untitled one of its size
            if (c.title.empty() && c.png.empty())
                for (const auto& s : start)
                    if (s.video && s.title.empty() && s.w == c.w && s.h == c.h) c.video = true;
            Surface a;
            if (!c.title.empty() || c.png.empty() || !read_png(c.png, a)) continue;
            long long best = -1;
            for (const auto& s : start) {
                Surface b;
                if (!s.title.empty() || s.w != c.w || s.h != c.h || s.png.empty() || !read_png(s.png, b) ||
                    b.width() != a.width() || b.height() != a.height())
                    continue;
                long long d = 0;
                for (size_t i = 0; i < size_t(a.width()) * a.height(); ++i) d += a.data()[i] != b.data()[i];
                if (best < 0 || d < best) best = d, c.playlist = s.playlist;
            }
        }
    }
    return out;
}

// For viewing: a transparent pixel over a gray checkerboard (8 px squares).
uint32_t on_checker(uint32_t px, int x, int y) { return over(((x >> 3) + (y >> 3)) & 1 ? 0xFF9C9C9Cu : 0xFF646464u, px); }

// The pixels compare_images counts: the union of both sizes, each trimmed (trimmed_size).
double compared_pixels(const Surface& wa, const Surface& ours) {
    int aw, ah, bw, bh;
    trimmed_size(wa.data(), wa.width(), wa.width(), wa.height(), aw, ah);
    trimmed_size(ours.data(), ours.width(), ours.width(), ours.height(), bw, bh);
    return double(std::max(aw, bw)) * std::max(ah, bh);
}

// Writes Winamp | ours | diff (differing pixels red over a faded Winamp) side by side; returns the share of
// differing pixels over the union of both sizes (each without its transparent right and bottom: trimmed_size).
// Pixels are compared premultiplied, alpha included (as tests/pngimg.py diff): a channel differing by more than 24
// counts, so do shapes and edges.
double compare_images(const Surface& wa, const Surface& ours, const std::wstring& out) {
    int aw, ah, bw, bh;
    trimmed_size(wa.data(), wa.width(), wa.width(), wa.height(), aw, ah);
    trimmed_size(ours.data(), ours.width(), ours.width(), ours.height(), bw, bh);
    const int w = std::max(aw, bw), h = std::max(ah, bh), gap = 4;
    // outside an image: transparent (a window larger only by transparent rows doesn't differ)
    auto pixel = [](const Surface& i, int x, int y) { return x < i.width() && y < i.height() ? i.at(x, y) : 0u; };
    auto differs_at = [&](int x, int y) {
        const uint32_t a = pixel(wa, x, y), b = pixel(ours, x, y);
        if (a == b) return false;
        int d = 0;
        for (int sh = 0; sh < 32; sh += 8) d = std::max(d, std::abs(int((a >> sh) & 255) - int((b >> sh) & 255)));
        return d > 24;
    };
    int diff = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) diff += differs_at(x, y);
    if (!diff) return 0; // the picture only where something differs: nothing reads the others
    Surface s;
    s.resize(w * 3 + gap * 2, h);
    s.clear(0xFFFF00FFu);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool in_a = x < wa.width() && y < wa.height(), in_b = x < ours.width() && y < ours.height();
            const uint32_t a = pixel(wa, x, y), b = pixel(ours, x, y);
            const bool differs = differs_at(x, y);
            uint32_t* row = s.data() + size_t(y) * s.width();
            const uint32_t va = in_a ? on_checker(a, x, y) : a;
            if (in_a) row[x] = va;
            if (in_b) row[w + gap + x] = on_checker(b, x, y);
            uint32_t faded = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) faded |= uint32_t(((va >> sh) & 255) / 3 + 120) << sh;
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

// A container with Winamp's playlist in a layout (a component/windowholder for guid:pl, or a PlaylistEditor)
bool holds_playlist(const Container& x) {
    std::function<bool(const Group&)> walk = [&](const Group& g) {
        for (const auto& c : g.children) {
            if (c->is_a(cls::WindowHolder)) {
                if (c->tag == "playlisteditor") return true;
                const std::string ref = to_lower(c->get_param("param") + ";" + c->get_param("hold") + ";" + c->get_param("component"));
                if (ref.find("45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d") != std::string::npos || ref.find("guid:pl") != std::string::npos) return true;
            }
            if (auto* sub = dynamic_cast<const Group*>(c.get()); sub && walk(*sub)) return true;
        }
        return false;
    };
    for (const auto& l : x.layouts)
        if (walk(*l)) return true;
    return false;
}

// A playlist container by its id (as the UI's find_toggle_target: not by name, X-Theme's plsedt "Playlist Editor" draws
// its own list) that can't show the playlist: no layout holds it (the UI's shows_playlist). Jessica_Alba_Modern_Skin_ver_1's Pledit, built empty (its Wasabi:PlaylistFrame:NoStatus is
// defined by the skin after it): Winamp's playlist opens in the skin's generic frame, as the UI's fallback playlist.
bool empty_playlist_container(const Container& c) {
    if (c.component == "pledit" || !(iequals(c.id, "pledit") || iequals(c.id, "pl") || iequals(c.id, "playlist") ||
                                     iequals(c.id, "playlisteditor")))
        return false;
    std::function<bool(const Group&)> holds = [&](const Group& g) {
        for (const auto& o : g.children) {
            if (auto* sub = dynamic_cast<const Group*>(o.get())) {
                if (holds(*sub)) return true;
                continue;
            }
            if (!dynamic_cast<const Placeholder*>(o.get()) || !o->is_a(cls::WindowHolder)) continue;
            const std::string ref = to_lower(o->get_param("param") + ";" + o->get_param("hold") + ";" + o->get_param("component"));
            if (ref.find("{45f3f7c1-a6f3-4ee6-a15e-125e92fc3f8d}") != std::string::npos || ref.find("guid:pl") != std::string::npos)
                return true;
        }
        return false;
    };
    for (const auto& l : c.layouts)
        if (holds(*l)) return false;
    return true;
}

// The container for a captured window: same name, else Winamp's main window (titled with the
// Winamp version or the song), else an unused one with a layout of that size.
// by_size: else a free container with a layout of the window's size (titles first, for every window: a size alone
// would give one window's container to another of the same size, Winamp's 320x200 playlist More_Blogz's colorwnd).
Container* match_container(Engine& e, const CapturedWindow& c, const std::vector<Container*>& used, bool by_size, bool after_show = false) {
    // (not one without a layout: no window shows it, Mogyoro's "Playlist Editor" container)
    // (a script's newDynamicContainer instance counts: Ebonite's sc.alphaframe frames; so does a dynamic one open,
    // shown at start by its default_visible: Kitties' notifier)
    auto free = [&](Container* x) {
        return std::find(used.begin(), used.end(), x) == used.end() && (!x->dynamic || x->script_made || x->visible) &&
               !x->layouts.empty() && !empty_playlist_container(*x);
    };
    // of several candidates of the window's size, the one whose render is closest to the capture (both trimmed:
    // trimmed_size)
    auto closest = [&](const std::vector<std::pair<Container*, Layout*>>& sized) {
        Surface wa;
        if (c.png.empty() || !read_png(c.png, wa)) return sized[0].first;
        Container* best = sized[0].first;
        long long best_diff = -1;
        for (auto& [x, l] : sized) {
            Surface ours;
            e.render(*l, ours);
            int aw, ah, bw, bh;
            trimmed_size(wa.data(), wa.width(), wa.width(), wa.height(), aw, ah);
            trimmed_size(ours.data(), ours.width(), ours.width(), ours.height(), bw, bh);
            if (aw != bw || ah != bh) continue;
            long long d = 0;
            for (int y = 0; y < ah; ++y)
                for (int x2 = 0; x2 < aw; ++x2) d += wa.data()[size_t(y) * wa.width() + x2] != ours.data()[size_t(y) * ours.width() + x2];
            if (best_diff < 0 || d < best_diff) best_diff = d, best = x;
        }
        return best;
    };
    // Several free containers with that name (Kaskus_v_1's eq and spider1..4, all "Equalizer"): one with a layout of
    // the window's size, the current one first; of several such, the one whose render is closest to the capture.
    std::vector<std::pair<Container*, Layout*>> named;
    for (const auto& x : e.containers())
        if (free(x.get()) && !x->name.empty() && narrow(x->name) == c.title) named.push_back({x.get(), nullptr});
    // (a dynamic one open since the start, default_visible, only for a window of its size: Winamp's other window of
    // that name is a script's instance the track events open, later (Date_a_Live's notifier: the 128x80 one shown
    // at start, the 158x80 "Playback Paused" one made by notifier.maki))
    auto fits = [&](const Container* x) {
        for (const auto& cand : x->layouts)
            if (cand->width() == c.w && cand->height() == c.h) return true;
        return false;
    };
    std::erase_if(named, [&](const auto& p) { return p.first->dynamic && !p.first->script_made && !fits(p.first); });
    if (named.size() == 1) return named[0].first;
    if (!named.empty()) {
        std::vector<std::pair<Container*, Layout*>> sized;
        for (auto& [x, l] : named) {
            Layout* fit = x->current && x->current->width() == c.w && x->current->height() == c.h ? x->current : nullptr;
            for (const auto& cand : x->layouts)
                if (!fit && cand->width() == c.w && cand->height() == c.h) fit = cand.get();
            if (fit) sized.push_back({x, fit});
        }
        if (sized.size() == 1) return sized[0].first;
        if (sized.empty()) return named[0].first;
        return closest(sized);
    }
    // the song: "<song> - Winamp", "<song> - Winamp [Paused]" (skintest.py window_key; WeeAmp_2's tracks main window,
    // whose width differs from ours)
    static const std::regex song_title(R"( - Winamp( \[\w+\])?$)");
    if (c.title.rfind("Winamp", 0) == 0 || std::regex_search(c.title, song_title))
        if (Container* m = e.find_container("main"); m && free(m)) return m;
    if (!by_size) return nullptr;
    // an untitled window (an unnamed container's: Winamp titles a window by its container's name only): an unnamed
    // container of its size first (Ebonite's frames: not its Video container, 250x250 too)
    if (c.title.empty()) {
        std::vector<std::pair<Container*, Layout*>> sized;
        for (const auto& x : e.containers())
            if (free(x.get()) && !x->named)
                for (const auto& l : x->layouts)
                    if (l->width() == c.w && l->height() == c.h) {
                        sized.push_back({x.get(), l.get()});
                        break;
                    }
        // the one holding Winamp's playlist if the window does (its child windows), else another (Steamed up 1.0's
        // pl-undl with the list and pl-ovl, the frame over it: both untitled, 530x723)
        std::vector<std::pair<Container*, Layout*>> same;
        for (const auto& s : sized)
            if (holds_playlist(*s.first) == c.playlist) same.push_back(s);
        // of those, one a script showed for a window shown before (Radiance's standardframeAVS.m: cont.clear.avs
        // around the Visualizer; its cont.clear.vd, the same size but for the video, renders nearly as close)
        auto shown = [](std::vector<std::pair<Container*, Layout*>> v) {
            std::vector<std::pair<Container*, Layout*>> s;
            for (const auto& p : v)
                if (p.first->visible) s.push_back(p);
            return s.empty() ? v : s;
        };
        if (!same.empty()) return closest(shown(same));
        if (!sized.empty()) return closest(shown(sized));
        // else one of nearly its size, which a script sizes once shown (Steamed up 1.0's pl-ovl: 530x725, its
        // background, until panes.m gives it the 530x723 of pl-undl under it)
        // Of several as near: one a script showed for a window shown before; else, before the windows are shown
        // (after_show false), none yet: the pass after they are decides (Radiance's 367x125 frame: cont.clear.avs,
        // shown by standardframeAVS.m around the Visualizer, not cont.clear.vd, both 365x125)
        std::vector<Container*> nearest;
        int best = 0;
        for (const auto& x : e.containers())
            if (free(x.get()) && !x->named && holds_playlist(*x) == c.playlist)
                for (const auto& l : x->layouts)
                    if (const int d = std::abs(l->width() - c.w) + std::abs(l->height() - c.h); d <= 4 && (nearest.empty() || d <= best)) {
                        if (nearest.empty() || d < best) nearest.clear();
                        if (std::find(nearest.begin(), nearest.end(), x.get()) == nearest.end()) nearest.push_back(x.get());
                        best = d;
                    }
        std::vector<Container*> vis;
        for (Container* x : nearest)
            if (x->visible) vis.push_back(x);
        if (vis.size() == 1 || (!vis.empty() && after_show)) return vis[0];
        if (nearest.size() == 1 || (!nearest.empty() && after_show)) return nearest[0];
        if (!nearest.empty()) return nullptr;
    }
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

// Buttons whose param names a window ("action=TOGGLE param=pl", but any action: Wasabi's Button::onShowWindow/
// onHideWindow compare only the param) lit while it's open, as the real UI's sync_toggle_buttons keeps them.
// Winamp's own windows that Winamp had open in the capture (no window of the skin's: its library, playlist,
// video, AVS) count as open. A param naming no window leaves other actions' buttons as they are.
void sync_toggle_buttons(Engine& e, const std::set<std::string>& open_aliases) {
    auto open = [&](const std::string& param, bool* known = nullptr) {
        if (known) *known = true;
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
        bool any = false;
        for (const std::string& i : ids)
            if (Container* c = e.find_container(i)) {
                any = true;
                if (c->visible) return true;
            }
        if (known) *known = any;
        return false;
    };
    std::function<void(Group&)> walk = [&](Group& g) {
        for (const auto& o : g.children) {
            if (auto* b = dynamic_cast<Button*>(o.get()); b && b->cfgattrib.empty() && !b->param.empty() &&
                                                         !own_state_action(b->action)) {
                bool known = true;
                // as modern_ui's: the playlist in a visible window holder is shown too for a param naming it by GUID
                // (MIDISUI's guid:pl, lit in Winamp; LCDx's "pledit", a container id, unlit); Winamp's other windows
                // open there or not as its capture says (open_aliases)
                const std::string lp = to_lower(trim(b->param));
                const bool by_guid = lp.rfind("guid:", 0) == 0 || lp.rfind("{", 0) == 0;
                const bool on = open(b->param, &known) || (by_guid && window_alias(b->param) == "pledit" && e.component_visible("pledit"));
                // as modern_ui's: a param naming no window (and not one of Winamp's own) leaves the button as it is
                if (!known && (b->action != "toggle" || window_alias(b->param).empty())) continue;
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

// The virtual time winamp_capture --clock held the start at (windows.txt "#virtual_time<TAB>ms"); -1 without.
int capture_virtual_ms(const std::wstring& dir) {
    std::ifstream in(dir + L"\\windows.txt");
    for (std::string line; std::getline(in, line);)
        if (line.rfind("#virtual_time\t", 0) == 0) return atoi(line.c_str() + 14);
    return -1;
}

// When winamp_capture took the first window of the start state (windows.txt "t=HH:MM:SS.mmm"), ms since
// midnight; -1 without.
int capture_time_ms(const std::wstring& dir) {
    std::ifstream in(dir + L"\\windows.txt");
    for (std::string line; std::getline(in, line);)
        for (const std::string& f : split(line, '\t'))
            if (f.rfind("t=", 0) == 0) {
                int h = 0, m = 0, s = 0, ms = 0;
                if (sscanf_s(f.c_str() + 2, "%d:%d:%d.%d", &h, &m, &s, &ms) == 4) return ((h * 60 + m) * 60 + s) * 1000 + ms;
            }
    return -1;
}

// The plan's "#settle<TAB>skin<TAB>ms" (how long the capture tools wait after the start); 1 s without one.
// The plan's "#colortheme<TAB>skin<TAB>gammaset" (skins.txt's colortheme): the theme the skin was captured in.
std::wstring plan_color_theme(const std::wstring& plan, const std::wstring& skin) {
    std::ifstream in(plan, std::ios::binary);
    const std::string key = "#colortheme\t" + narrow(skin) + "\t";
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(key, 0) == 0) return widen(line.substr(key.size()));
    }
    return {};
}

// The plan's "#config<TAB>skin<TAB>{guid}<TAB>attribute<TAB>value" lines: the skin's script settings (g_configs);
// and "#private<TAB>skin<TAB>section<TAB>item<TAB>value": a script's private value (System.getPrivateString/Int), as
// the host's get_private finds it ("<section>/<item>").
std::map<std::wstring, std::wstring> plan_configs(const std::wstring& plan, const std::wstring& skin) {
    std::map<std::wstring, std::wstring> out;
    std::ifstream in(plan, std::ios::binary);
    const std::string key = "#config\t" + narrow(skin) + "\t", pkey = "#private\t" + narrow(skin) + "\t";
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(pkey, 0) == 0) {
            const std::vector<std::string> f = split(line.substr(pkey.size()), '\t');
            if (f.size() >= 3) out[widen(f[0]) + L"/" + widen(f[1])] = widen(f[2]);
            continue;
        }
        if (line.rfind(key, 0) != 0) continue;
        const std::vector<std::string> f = split(line.substr(key.size()), '\t');
        if (f.size() >= 3) out[L"config:" + widen(to_lower(f[0])) + L"/" + widen(f[1])] = widen(f[2]);
    }
    return out;
}

int plan_settle_ms(const std::wstring& plan, const std::wstring& skin) {
    std::ifstream in(plan);
    const std::string key = "#settle\t" + narrow(skin) + "\t";
    for (std::string line; std::getline(in, line);)
        if (line.rfind(key, 0) == 0) return std::max(0, atoi(line.c_str() + key.size()));
    return 1000;
}

// The plan's wait after the last click of the steps reaching <container id>:<layout> (its mode line: steps
// "id|name|kind|x|y|target|target_name|settle_ms" joined by ';'); 100 ms without one.
int plan_mode_settle_ms(const std::wstring& plan, const std::wstring& skin, const std::string& id, const std::string& layout) {
    std::ifstream in(plan);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::vector<std::string> f = split(line, '\t');
        if (f.size() < 5 || f[0] != narrow(skin) || f[1] != id || f[3] != layout) continue;
        const std::vector<std::string> st = split(f[4].substr(f[4].rfind(';') == std::string::npos ? 0 : f[4].rfind(';') + 1), '|');
        if (st.size() >= 8) return std::max(0, atoi(st[7].c_str()));
    }
    return 100;
}

// Media Library, AVS and Video (Winamp's own windows or a skin's frames for them) are not tested.
bool is_untested_alias(const std::string& alias) {
    return alias == "library" || alias == "vis" || alias == "video";
}

bool is_untested_container(const Container& c) {
    return is_untested_alias(window_alias(c.id)) || is_untested_alias(winamp_window_alias(narrow(c.name)));
}

bool is_playlist_container(const Container& c) {
    return window_alias(c.id) == "pledit" || iequals(narrow(c.name), "Playlist Editor") || iequals(c.id, "playlist");
}

// gen_ff's createPl at start (SkinEmbedder): with Winamp's playlist open in the captures (a window of its own or one
// holding it) and no playlist window of the skin's, the scripts have their say as for a toggle
// (Engine::hook_component_toggle): Tuneup_v1 shows its hidden playlist group from onLookForComponent. As the UI's.
void startup_playlist(Engine& e, const std::wstring& cap_dir) {
    for (const auto& c : e.containers())
        if (!c->layouts.empty() && (is_playlist_container(*c) || c->component == "pledit") && !empty_playlist_container(*c)) return;
    bool open = false;
    std::ifstream w(cap_dir + L"\\windows.txt");
    for (std::string line; !open && std::getline(w, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::vector<std::string> f = split(line, '\t');
        if (f.size() < 4 || f[0].size() != 2 || f[1] != "BaseWindow_RootWnd") continue;
        open = iequals(f[2], "Playlist Editor") || names_playlist(f.back());
    }
    if (open) e.hook_component_toggle("pledit", false);
}

// open_captured's deferred containers (a script's, hidden at the start) still hidden after the settle wait: shown
void show_deferred(const std::vector<Container*>& deferred) {
    for (Container* c : deferred)
        if (!c->visible) c->show();
}

// Winamp's windows only: what the skin opened by default closed, the captured ones (caps) opened; each capture
// with the container shown for it (none: no match).
std::vector<std::pair<const CapturedWindow*, Container*>> open_captured(Engine& e, const std::vector<CapturedWindow>& caps,
                                                                        std::vector<Container*>* deferred = nullptr) {
    std::vector<Container*> used;
    std::vector<std::pair<const CapturedWindow*, Container*>> pairs;
    // by title first for every window, then the rest: Winamp's own windows (its playlist, library, ...) in
    // the skin's generic frame, as our UI opens its stand-ins (the playlist with the status bar: the command
    // buttons; the others without), else a container of the window's size
    std::vector<Container*> matched(caps.size(), nullptr);
    for (size_t i = 0; i < caps.size(); ++i) {
        const auto& c = caps[i];
        if (c.png.empty() || is_untested_alias(winamp_window_alias(c.title))) continue;
        if ((matched[i] = match_container(e, c, used, false))) used.push_back(matched[i]);
    }
    // the windows holding Winamp's playlist first: theirs is the container holding it, the others' another one
    std::vector<size_t> order(caps.size());
    for (size_t i = 0; i < caps.size(); ++i) order[i] = i;
    std::stable_partition(order.begin(), order.end(), [&](size_t i) { return caps[i].playlist; });
    for (size_t i : order) {
        const auto& c = caps[i];
        if (c.png.empty() || is_untested_alias(winamp_window_alias(c.title)) || matched[i]) continue;
        Container* m = nullptr;
        if (const std::string a = winamp_window_alias(c.title); !a.empty() && a != "eq")
        {
            m = e.open_component("fb2k.harness." + a, widen(c.title), a == "pledit");
            // as the UI's open_fallback_playlist: its holder shows the playlist (guid:pl), so the buttons whose param
            // is the playlist's GUID see it open (Engine::notify_window_toggled)
            if (m && a == "pledit") {
                std::function<GuiObject*(Group&)> holder = [&](Group& g) -> GuiObject* {
                    for (const auto& o : g.children) {
                        if (dynamic_cast<Placeholder*>(o.get()) && o->is_a(cls::WindowHolder)) return o.get();
                        if (auto* sub = dynamic_cast<Group*>(o.get()))
                            if (GuiObject* h = holder(*sub)) return h;
                    }
                    return nullptr;
                };
                for (const auto& l : m->layouts)
                    if (GuiObject* h = holder(*l)) {
                        h->set_param("param", "guid:pl");
                        h->set_param("noshowcmdbar", "1");
                    }
            }
        } else
            m = match_container(e, c, used, true);
        if ((matched[i] = m)) used.push_back(m);
    }
    // the duplicates: a free container of that name and size each, opened and not compared
    for (const auto& c : caps)
        if (c.duplicate)
            if (Container* m = match_container(e, c, used, true)) used.push_back(m);
    for (size_t i = 0; i < caps.size(); ++i) {
        const auto& c = caps[i];
        if (c.png.empty() || is_untested_alias(winamp_window_alias(c.title))) continue;
        pairs.push_back({&c, matched[i]});
    }
    for (const auto& c : e.containers())
        if (c->visible && std::find(used.begin(), used.end(), c.get()) == used.end()) c->hide();
    for (Container* c : used) {
        // a script's container (newDynamicContainer): its scripts show it (Winamp's capture tool opens only the
        // declared ones); shown here only if still hidden after the settle wait (deferred), else a script finds it
        // open already (InterPolinfoAMPv141's notifier: not faded in from alpha 0, as it isn't when visible)
        if (deferred && c->script_made && !c->visible) {
            deferred->push_back(c);
            continue;
        }
        if (!c->visible) c->show();
    }
    // the windows a shown one's script sizes only then (Braun_CC_50's standardframe.m: each frame's shadow,
    // newGroupAsLayout, sized to it in onSetVisible): matched by size after the others are shown
    for (size_t i = 0; i < caps.size(); ++i) {
        const auto& c = caps[i];
        if (c.png.empty() || is_untested_alias(winamp_window_alias(c.title)) || matched[i] || c.duplicate) continue;
        if (Container* m = match_container(e, c, used, true, true)) {
            matched[i] = m;
            used.push_back(m);
            if (!m->visible) m->show();
            for (auto& p : pairs)
                if (p.first == &c) p.second = m;
        }
    }
    std::set<std::string> open_aliases;
    for (const auto& c : caps)
        if (std::string a = c.video ? "video" : winamp_window_alias(c.title); !a.empty()) open_aliases.insert(a);
    sync_toggle_buttons(e, open_aliases);
    return pairs;
}

// A click of the plan (modes, "#vis_off"; see the comment at plan_settle below for the format).
struct PlanStep {
    std::string id, name, kind, target, target_name;
    POINT p{};
    int settle_ms = 0;
    std::string text() const {
        return id + "|" + name + "|" + kind + "|" + std::to_string(p.x) + "|" + std::to_string(p.y) + "|" + target + "|" + target_name + "|" +
               std::to_string(settle_ms);
    }
};

// The steps of the plan's line reaching <container id>:<layout> ("<layout>@<name>" for a panel); none without one.
std::vector<PlanStep> plan_mode_steps(const std::wstring& plan, const std::wstring& skin, const std::string& id, const std::string& layout) {
    std::vector<PlanStep> out;
    std::ifstream in(plan);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::vector<std::string> f = split(line, '\t');
        if (f.size() < 5 || f[0] != narrow(skin) || f[1] != id || f[3] != layout) continue;
        for (const std::string& t : split(f[4], ';')) {
            const std::vector<std::string> g = split(t, '|');
            if (g.size() < 8) continue;
            PlanStep st;
            st.id = g[0], st.name = g[1], st.kind = g[2], st.target = g[5], st.target_name = g[6];
            st.p = {atoi(g[3].c_str()), atoi(g[4].c_str())};
            st.settle_ms = atoi(g[7].c_str());
            out.push_back(st);
        }
        break;
    }
    return out;
}

// A step's click on the engine (an "open" step whose target is open already: nothing); false if its window or
// object isn't there.
// miss_ok: a click where no object is (on the window's empty or transparent part) does nothing, as in the capture tools'
// real clicks (a replay: The_Chronicles_of_Narnia's normal@phin clicks where its drawer isn't yet), not a failure
// (making plans: the object must be there)
bool click_step(Engine& e, const PlanStep& st, bool miss_ok = false) {
    Container* c = e.find_container(st.id);
    if (!c || !c->visible || !c->current) return false;
    if (st.kind == "config") { // "{item guid}/<attribute>=<value>": a skin setting, as gen_skintest sets it in Winamp
        const size_t slash = st.target.find('/'), eq = slash == std::string::npos ? std::string::npos : st.target.find('=', slash);
        if (eq == std::string::npos) return false;
        const std::string key = st.target.substr(0, slash) + ";" + st.target.substr(slash + 1, eq - slash - 1);
        // a setting the engine doesn't have (Winamp's own: AVS random presets, gen_ff's "Avs" item): nothing to set,
        // its button showing off as it does here
        if (std::wstring now; e.cfg_get_string(key, now)) e.cfg_set_string(key, widen(st.target.substr(eq + 1)));
        return true;
    }
    if (st.kind == "open")
        if (Container* t = e.find_container(st.target); t && t->visible) return true;
    Layout* l = c->current;
    GuiObject* o = l->hit_child(st.p);
    if (!o) return miss_ok;
    if (st.kind == "hover") {
        // the mouse put on the object and left there (the capture tools' SetCursorPos): it enters it, and a
        // script reading the mouse's position finds it there (Hellemium's drawer, closed once it's away)
        if (auto* h = dynamic_cast<FakeHost*>(&e.host())) h->cursor = POINT{l->screen_x + st.p.x, l->screen_y + st.p.y};
        o->on_mouse_enter();
        if (o->alive()) o->on_mouse_move(st.p);
        // and a second move there (SetCursorPos's own WM_MOUSEMOVE, then the posted one): an object no longer hit
        // once entered (a button's empty hover region: AquaNox_2's ttv.toggle) is left for the one under it now
        if (o->alive()) o->check_state();
        if (o->alive() && l->hit_child(st.p) != o) {
            GuiObject* under = l->hit_child(st.p);
            Ref<GuiObject> keep(under);
            o->on_mouse_leave();
            if (under && under->alive()) {
                under->on_mouse_enter();
                if (under->alive()) under->on_mouse_move(st.p);
            }
        }
    } else if (st.kind == "dblclick") {
        o->on_dblclick(st.p);
    } else {
        // the capture tools post WM_MOUSEMOVE before the click (capture_util.h post_click): the object is entered
        // first, and left after it, Wasabi finding the real cursor parked away (CLIENT's window buttons stay, faded
        // in by onEnterArea with no onLeaveArea; Buffy's hover images come and go)
        Ref<GuiObject> entered(o);
        // Wasabi's ClickWnd::onMouseMove enters it only where WindowFromPoint finds its own window: not under another
        // shown window kept on top (GrayZ's Notifier opens where the main window is, over its eq and vischange)
        bool nohover = false;
        const int sx = l->screen_x + st.p.x, sy = l->screen_y + st.p.y;
        for (const auto& c2 : e.containers())
            if (Layout* l2 = c2 ? c2->current : nullptr; l2 && l2 != l && l2->shown && l2->no_parent && l2->on_top &&
                sx >= l2->screen_x && sx < l2->screen_x + l2->width() && sy >= l2->screen_y && sy < l2->screen_y + l2->height())
                nohover = true;
        if (!nohover) o->on_mouse_enter();
        if (o->alive() && !nohover) o->on_mouse_move(st.p);
        if (!o->alive()) return true;
        o->mouse_down(st.p, MouseButton::left);
        // released with the real pointer parked away: left before its onLeftButtonUp (GuiObject::mouse_up); to the
        // object pressed, as the UI's capture (not what the press showed over it: Aria_of_the_Soul's seek guide)
        if (entered->alive()) entered->mouse_up(st.p, MouseButton::left, true);
        if (entered->alive() && entered->hovered && !entered->stays_entered_on_release()) entered->on_mouse_leave();
    }
    return true;
}

// "#vis_off<TAB>skin<TAB>steps" of the plan (with id and layout: "#vis_off_mode<TAB>skin<TAB>id<TAB>layout<TAB>steps",
// the clicks after that mode's steps): its steps ("id|name|kind|x|y|target|target_name|settle_ms", ';' between); none
// without the line.
std::vector<PlanStep> plan_vis_off(const std::wstring& plan, const std::wstring& skin, const std::string& id = "", const std::string& layout = "") {
    std::vector<PlanStep> out;
    std::ifstream in(plan);
    const std::string key = id.empty() ? "#vis_off\t" + narrow(skin) + "\t" : "#vis_off_mode\t" + narrow(skin) + "\t" + id + "\t" + layout + "\t";
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(key, 0) != 0) continue;
        for (const std::string& t : split(line.substr(key.size()), ';')) {
            const std::vector<std::string> f = split(t, '|');
            if (f.size() < 8) continue;
            PlanStep st;
            st.id = f[0], st.name = f[1], st.kind = f[2], st.target = f[5], st.target_name = f[6];
            st.p = {atoi(f[3].c_str()), atoi(f[4].c_str())};
            st.settle_ms = atoi(f[7].c_str());
            out.push_back(st);
        }
    }
    return out;
}

// A "#vis_off_mode<TAB>skin<TAB>id<TAB>layout<TAB>" line without steps: no click reaches that layout's Vis; turned off directly.
bool plan_vis_forced_off(const std::wstring& plan, const std::wstring& skin, const std::string& id, const std::string& layout) {
    std::ifstream in(plan);
    const std::string key = "#vis_off_mode\t" + narrow(skin) + "\t" + id + "\t" + layout + "\t";
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == key) return true;
    }
    return false;
}

int compare(const std::wstring& skins, const std::wstring& captures, const std::wstring& out, const std::vector<std::wstring>& only) {
    CreateDirectoryW(out.c_str(), nullptr);
    g_test_tickers_off = true; // as the test Winamp (gen_skintest) and foobar2000 (/winamp_skin_tickers:off) have them
    std::vector<std::pair<double, std::string>> results; // worst window share, report block
    std::ofstream tsv(out + L"\\results.tsv", std::ios::binary | std::ios::trunc);
    auto tsv_line = [&](const std::wstring& skin, const std::string& key, const std::wstring& wa, const std::wstring& ours, bool frame_only,
                        double share) {
        char sh[32];
        snprintf(sh, sizeof sh, "%.6f", share);
        tsv << narrow(skin) << '\t' << key << '\t' << narrow(wa) << '\t' << narrow(ours) << '\t' << (frame_only ? 1 : 0) << '\t' << sh << "\r\n";
    };
    std::vector<std::wstring> names; // capture folders to compare
    if (only.empty()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((captures + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return 1;
        do
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') names.push_back(fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h);
    } else {
        names = only;
    }
    for (const std::wstring& name : names) {
        const std::wstring cap_dir = captures + L"\\" + name;
        RECT work_area{0, 0, 1920, 1080};
        const std::vector<CapturedWindow> caps = read_captures(cap_dir, work_area);
        if (caps.empty()) {
            if (!only.empty()) tsv_line(name, "#error", L"", L"", false, 1.0), results.push_back({2.0, narrow(name) + ": no Winamp capture\n"});
            continue;
        }
        const std::wstring skin = find_skin(skins, name);
        std::string block = narrow(name);
        if (skin.empty()) {
            results.push_back({2.0, block + ": skin not found\n"});
            tsv_line(name, "#error", L"", L"", false, 1.0);
            continue;
        }
        printf("%s\n", narrow(name).c_str());
        fflush(stdout);
        g_color_theme = plan_color_theme(cap_dir + L"\\plan.txt", name);
        g_configs = plan_configs(cap_dir + L"\\plan.txt", name);
        FakeHost host;
        host.idle = true;
        host.work_area = work_area;
        try {
            Engine e(host, SkinData::load(skin));
            host.engine = &e;
            e.use_simulated_clock();
            // a start Winamp captured on its virtual clock: as long as it was held at, the multiplexer ticking every
            // resolution exactly (gen_skintest drives it so); else the plan's settle wait
            const int held_ms = capture_virtual_ms(cap_dir);
            if (held_ms >= 0) e.use_exact_timer_ticks();
            const int start_ms = held_ms >= 0 ? held_ms : plan_settle_ms(cap_dir + L"\\plan.txt", name);
            // the time of day Winamp's screenshot shows after the settle wait (its "t=" in windows.txt)
            if (const int at = capture_time_ms(cap_dir); at >= 0)
                e.set_simulated_start((at - start_ms + 24 * 3600 * 1000) % (24 * 3600 * 1000));
            e.start();
            startup_playlist(e, cap_dir);
            // Winamp's windows only: close what the skin opened by default, open the captured ones.
            std::vector<Container*> deferred;
            const std::vector<std::pair<const CapturedWindow*, Container*>> pairs = open_captured(e, caps, &deferred);
            run_for(e, start_ms / 1000.0, true); // as long as the capture tools wait
            show_deferred(deferred);
            const std::wstring skin_out = out + L"\\" + name, ours_dir = skin_out + L"\\ours";
            CreateDirectoryW(skin_out.c_str(), nullptr);
            CreateDirectoryW(ours_dir.c_str(), nullptr);
            // our render alone (for the golden comparison) and its results.tsv line
            std::set<std::string> rendered; // "id:layout" compared with Winamp
            auto record = [&](const std::string& key, const std::wstring& wa_png, const Surface& ours, bool frame_only, double share) {
                const std::wstring p = ours_dir + L"\\" + sanitize(key) + L".png";
                write_png(ours, p, true);
                tsv_line(name, key, wa_png, p, frame_only, share);
            };
            double worst = 0, total_diff = 0, total_px = 0;
            std::string lines;
            for (const auto& [c, m] : pairs) {
                char buf[512];
                if (!m) {
                    snprintf(buf, sizeof buf, "  %-28s %dx%d  no matching window in the skin\n", c->title.c_str(), c->w, c->h);
                    lines += buf;
                    tsv_line(name, "#nomatch:" + c->title, c->png, L"", false, 1.0);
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
                // its own size otherwise, as foobar2000 opens it (the skin's, linkwidth, minimum: not Winamp's, so a
                // size the engine gets wrong shows here too); a frame standing in for Winamp's own window (its playlist,
                // library) the captured size, as foobar2000 restores its window's (the layout's minimum/maximum apply)
                if (m->current && m->id.rfind("fb2k.harness.", 0) == 0 && (m->current->width() != c->w || m->current->height() != c->h))
                    m->current->set_size(c->w, c->h);
                // held on the virtual clock: every window at that same moment, as Winamp's (its time stands still)
                if (held_ms >= 0) e.tick();
                else run_for(e, 0.1, true);
                Surface wa, ours;
                if (!read_png(c->png, wa) || !m->current) continue;
                render_for_capture(e, *m->current, ours);
                finish_window(*m->current, e, ours);
                // a script's container instances share their id: keyed with the window's size (skintest.py too)
                const std::string key = m->script_made ? m->id + "_" + std::to_string(c->w) + "x" + std::to_string(c->h) : m->id;
                const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(key) + L".png");
                // A stand-in frame: Winamp's playlist or library content isn't drawn here (the UI hosts
                // foobar2000's), so it's listed for its frame and title but kept out of the totals.
                const bool frame_only = m->id.rfind("fb2k.harness.", 0) == 0;
                record(key, c->png, ours, frame_only, share);
                rendered.insert(m->id + ":" + m->current->id);
                if (!frame_only) {
                    worst = std::max(worst, share);
                    const double px = compared_pixels(wa, ours);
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
                if (f.size() < 3 || f[0].rfind("tracks:", 0) == 0) continue; // the tracks state's: below
                char buf[512];
                // a panel: its clicks replayed in a fresh start; every mode so when Winamp's start was held on the virtual
                // clock (winamp_capture run_modes: each from such a start, its clicks on the clock)
                if (f[1].find('@') != std::string::npos || held_ms >= 0) {
                    Surface wa, ours;
                    const std::vector<PlanStep> steps = plan_mode_steps(cap_dir + L"\\plan.txt", name, f[0], f[1]);
                    FakeHost ph;
                    ph.idle = true;
                    ph.work_area = work_area;
                    Engine pe(ph, SkinData::load(skin));
                    ph.engine = &pe;
                    pe.use_simulated_clock();
                    if (held_ms >= 0) pe.use_exact_timer_ticks();
                    // Winamp's: held at the start's settle time, then each click and its settle wait + 700 ms
                    // (winamp_capture run_modes); the time of day its screenshot shows then ("t=")
                    int total_ms = start_ms;
                    for (const PlanStep& st : steps) total_ms += st.settle_ms + 700;
                    for (const std::string& x : f) {
                        int h = 0, mi = 0, sec = 0, ms = 0;
                        if (x.rfind("t=", 0) == 0 && sscanf_s(x.c_str() + 2, "%d:%d:%d.%d", &h, &mi, &sec, &ms) == 4) {
                            const int day = 24 * 3600 * 1000, at = ((h * 60 + mi) * 60 + sec) * 1000 + ms;
                            pe.set_simulated_start(((at - total_ms) % day + day) % day);
                        }
                    }
                    pe.start();
                    startup_playlist(pe, cap_dir);
                    std::vector<Container*> deferred;
                    open_captured(pe, caps, &deferred);
                    run_for(pe, start_ms / 1000.0, true);
                    show_deferred(deferred);
                    bool ok = !steps.empty();
                    for (const PlanStep& st : steps) {
                        if (!(ok = click_step(pe, st, true))) break;
                        run_for(pe, (st.settle_ms + 700) / 1000.0, true);
                    }
                    Container* pm = ok ? pe.find_container(f[0]) : nullptr;
                    if (!pm || !pm->current || !read_png(cap_dir + L"\\" + widen(f[2]), wa)) {
                        snprintf(buf, sizeof buf, "  %-28s %-12s panel not reached or no capture\n", ("[" + f[1] + "]").c_str(), f[0].c_str());
                        lines += buf;
                        tsv_line(name, "#nomatch:" + f[0] + ":" + f[1], cap_dir + L"\\" + widen(f[2]), L"", false, 1.0);
                        continue;
                    }
                    render_for_capture(pe, *pm->current, ours);
                    finish_window(*pm->current, pe, ours);
                    const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(f[0] + "_" + f[1]) + L".png");
                    record(f[0] + ":" + f[1], cap_dir + L"\\" + widen(f[2]), ours, false, share);
                    rendered.insert(f[0] + ":" + f[1]);
                    worst = std::max(worst, share);
                    const double px = compared_pixels(wa, ours);
                    total_diff += share * px;
                    total_px += px;
                    snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", ("[" + f[1] + "]").c_str(), f[0].c_str(),
                             wa.width(), wa.height(), ours.width(), ours.height(), share * 100);
                    lines += buf;
                    continue;
                }
                Container* m = e.find_container(f[0]);
                Layout* l = m ? m->get_layout(f[1]) : nullptr;
                Surface wa, ours;
                if (!l || !read_png(cap_dir + L"\\" + widen(f[2]), wa)) {
                    snprintf(buf, sizeof buf, "  %-28s %-12s no such layout or capture\n", ("[" + f[1] + "]").c_str(), f[0].c_str());
                    lines += buf;
                    tsv_line(name, "#nomatch:" + f[0] + ":" + f[1], cap_dir + L"\\" + widen(f[2]), L"", false, 1.0);
                    continue;
                }
                if (!m->visible) m->show();
                m->switch_to(l);
                const int mode_settle_ms = std::max(100, plan_mode_settle_ms(cap_dir + L"\\plan.txt", name, f[0], f[1]));
                // the time of day of that mode's own screenshot ("t=", a start of its own in Winamp) when the settle
                // wait is over, as fb2k_capture's clock for it: the start's isn't it
                for (const std::string& x : f) {
                    int h = 0, mi = 0, sec = 0, ms = 0;
                    if (x.rfind("t=", 0) == 0 && sscanf_s(x.c_str() + 2, "%d:%d:%d.%d", &h, &mi, &sec, &ms) == 4) {
                        const long long at = ((h * 60LL + mi) * 60 + sec) * 1000 + ms, day = 24LL * 3600 * 1000;
                        const long long start = at - static_cast<long long>((e.now() * 1000.0) + 0.5) - mode_settle_ms;
                        e.set_simulated_start(int((start % day + day) % day));
                    }
                }
                // as long as the capture tools wait after the click (Neptune's shade shows "Volume:" for a second)
                run_for(e, mode_settle_ms / 1000.0, true);
                render_for_capture(e, *l, ours);
                finish_window(*l, e, ours);
                const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(m->id + "_" + f[1]) + L".png");
                record(m->id + ":" + f[1], cap_dir + L"\\" + widen(f[2]), ours, false, share);
                rendered.insert(m->id + ":" + f[1]);
                worst = std::max(worst, share);
                const double px = compared_pixels(wa, ours);
                total_diff += share * px;
                total_px += px;
                snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", ("[" + f[1] + "]").c_str(), m->id.c_str(),
                         wa.width(), wa.height(), ours.width(), ours.height(), share * 100);
                lines += buf;
            }
            // Every other layout of every declared window (playlists aside), for the golden comparison only: Winamp
            // has no capture of them.
            for (const auto& cref : e.containers()) {
                Container* c = cref.get();
                if (c->dynamic || is_playlist_container(*c) || is_untested_container(*c)) continue;
                for (const auto& lref : std::vector<Ref<Layout>>(c->layouts)) {
                    Layout* l = lref.get();
                    if (rendered.count(c->id + ":" + l->id)) continue;
                    if (!c->visible) c->show();
                    c->switch_to(l);
                    run_for(e, 0.1, true);
                    Surface ours;
                    render_for_capture(e, *l, ours);
                    finish_window(*l, e, ours);
                    record(c->id + ":" + l->id, L"", ours, false, 0);
                    rendered.insert(c->id + ":" + l->id);
                }
            }
            // The skin's About page (winamp_capture's about_WxH.png): skin.about.group live at that size, as
            // long as winamp_capture shows it before its screenshot (1 s: fades and timers under way), after the
            // layouts above so their time stays as it was.
            WIN32_FIND_DATAW afd;
            HANDLE ah = FindFirstFileW((cap_dir + L"\\about_*.png").c_str(), &afd);
            if (ah != INVALID_HANDLE_VALUE) {
                FindClose(ah);
                Surface wa, ours;
                if (read_png(cap_dir + L"\\" + afd.cFileName, wa)) {
                    char buf[512];
                    if (e.open_about(wa.width(), wa.height()) && (run_for(e, 1.0, true), e.render_about(ours))) {
                        // "prefs-about": not "about", which a skin's own window (e.g. Mini_Me's "About") may be
                        // called; file names ignore case
                        const double share = compare_images(wa, ours, skin_out + L"\\prefs-about.png");
                        record("prefs-about", cap_dir + L"\\" + afd.cFileName, ours, false, share);
                        worst = std::max(worst, share);
                        const double px = double(wa.width()) * wa.height();
                        total_diff += share * px;
                        total_px += px;
                        snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", "[about]", "skin.about.group", wa.width(),
                                 wa.height(), ours.width(), ours.height(), share * 100);
                    } else {
                        snprintf(buf, sizeof buf, "  %-28s skin.about.group not drawn\n", "[about]");
                        tsv_line(name, "#nomatch:prefs-about", cap_dir + L"\\" + afd.cFileName, L"", false, 1.0);
                    }
                    lines += buf;
                }
            }
            // The tracks state (tracks.txt, T<NN>_*.png) where Winamp captured it on its virtual clock ("#virtual_time<TAB>
            // ms<TAB>t=<TAB>from=ms0"): a fresh start held at from= (the start's settle time), the visualizer turned off
            // (the plan's "#vis_off" clicks, else its setting), the third test track played and paused at 0:05 with no
            // time between (the tools do it while the time is held), then on to ms; each window as "tracks:<id>".
            // The paused VU level the skin's scripts read there ("#vu<TAB>left<TAB>right", gen_skintest); without it
            // Winamp's after the seek while paused: its idle SA level, 96 (see VuMeter in modern_ui.cpp).
            int t_ms = -1, t_from = -1, t_at = -1, t_vu = 96;
            {
                std::ifstream tin(cap_dir + L"\\tracks.txt");
                for (std::string line; std::getline(tin, line);) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.rfind("#vu\t", 0) == 0) t_vu = atoi(line.c_str() + 4);
                    if (line.rfind("#virtual_time\t", 0) != 0) continue;
                    t_ms = atoi(line.c_str() + 14);
                    for (const std::string& x : split(line, '\t')) {
                        int h = 0, mi = 0, sec = 0, ms = 0;
                        if (x.rfind("t=", 0) == 0 && sscanf_s(x.c_str() + 2, "%d:%d:%d.%d", &h, &mi, &sec, &ms) == 4) t_at = ((h * 60 + mi) * 60 + sec) * 1000 + ms;
                        else if (x.rfind("from=", 0) == 0) t_from = atoi(x.c_str() + 5);
                    }
                }
            }
            RECT twa = work_area;
            const std::vector<CapturedWindow> tcaps = t_ms >= 0 && t_from >= 0 ? read_captures(cap_dir, twa, L"tracks.txt", L"T") : std::vector<CapturedWindow>{};
            if (!tcaps.empty()) {
                FakeHost th;
                th.idle = true;
                th.work_area = work_area;
                Engine te(th, SkinData::load(skin));
                th.engine = &te;
                te.use_simulated_clock();
                te.use_exact_timer_ticks();
                const int day = 24 * 3600 * 1000;
                if (t_at >= 0) te.set_simulated_start(((t_at - t_ms) % day + day) % day);
                // the visualizer setting off from the start without the clicks (winamp_capture: prepare_settings)
                const std::vector<PlanStep> vis = plan_vis_off(cap_dir + L"\\plan.txt", name);
                if (vis.empty()) th.sa_mode = 0;
                te.start();
                startup_playlist(te, cap_dir);
                std::vector<Container*> deferred;
                const auto tpairs = open_captured(te, tcaps, &deferred);
                run_for(te, t_from / 1000.0, true);
                show_deferred(deferred);
                te.tick(); // the ticks up to from= run (run_for stops before its last), as before Winamp's hold there
                if (vis.empty()) { // gen_skintest's setMode(0), /winamp_skin_vis:off: every Vis, its own mode= too
                    te.cfg_set(cfg_sa_mode, 0);
                    te.sync_cfg_objects();
                    te.set_every_vis_mode(0);
                }
                for (const PlanStep& st : vis) {
                    Container* c = te.find_container(st.id);
                    if (!c || !c->visible || !c->current) break;
                    Layout* l = c->current;
                    GuiObject* o = l->hit_child(st.p);
                    if (!o) break;
                    if (st.kind == "dblclick") o->on_dblclick(st.p);
                    else {
                        Ref<GuiObject> pressed(o);
                        o->mouse_down(st.p, MouseButton::left);
                        if (pressed->alive()) pressed->mouse_up(st.p, MouseButton::left); // the pressed one (capture)
                    }
                    te.tick();
                }
                // the third test track (skintest/tracks "03 Tones -6dB.mp3": 22.1 s, 320 kbps joint stereo 44.1 kHz) as
                // foobar2000's UI shows it in the tests (skintest's MAIN_TITLE_FORMAT for modern skins: [%artist% - ]%title%)
                th.played = {}; // replaces what a skin's playFile played since the start (Lou_Reed_-_The_Raven's clock)
                // stopped first, as the capture tools set it up: the tracks added (the first the current entry), then
                // the third made current, each title a System.onTitleChange (Baroque's cover pictures step on them).
                // Winamp posts its title callback (Set.cpp set_caption: PostMessage IPC_CB_MISC_TITLE), so the first's
                // comes once the third is current: a script reading the current entry there gets the third's (Ebonite_2_1's
                // notifier opens at the Tones title's width; Winamp has no Notifier window before the play)
                th.idle = false;
                th.status = 0;
                th.tag_artist = th.tag_album = L"Visualizer test"; // the current entry's tags (Wurlitzer's onTitleChange)
                th.tag_title = L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each";
                th.title_text = L"Visualizer test - Sweep 20 Hz - 20 kHz, -12 dBFS, 20 s";
                th.len_ms = 22000; // its length too (LG_Free's onTitleChange shows it)
                th.pl_length = 4; // the 4 test tracks (Danielle_Fishel_Double_Diamond_1_1's notifier "3/4")
                th.pl_index = 2;
                te.on_title_changed();
                th.tag_title = L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each";
                th.title_text = L"Visualizer test - Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each";
                th.len_ms = 22000;
                th.pl_index = 2;
                te.on_title_changed();
                th.status = 1;
                th.pos_ms = 0;
                th.len_ms = 22000;
                th.title_text = L"Visualizer test - Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each";
                th.tag_artist = th.tag_album = L"Visualizer test";
                th.tag_title = L"Tones 50 100 200 500 1k 2k 5k 10k 15k Hz, -6 dBFS, 2 s each";
                // nothing output yet when play starts (and pause comes with no time between): what onPlay reads
                // (Chevy_Number_8_Car's VU gauge), as in Winamp and foobar2000
                th.vu = 0;
                te.on_title_changed();
                te.on_play_status_changed();
                th.status = -1;
                th.pos_ms = 5000;
                th.vu = t_vu;
                te.on_play_status_changed();
                run_for(te, (t_ms - t_from) / 1000.0, true);
                // a window still unmatched: one the track events opened since, of its name (a skin's dynamic
                // notifier, opened by its script on the track change: Ebonite_2_1's)
                std::vector<Container*> tused;
                for (const auto& [c, m] : tpairs)
                    if (m) tused.push_back(m);
                auto late_match = [&](const CapturedWindow& c) -> Container* {
                    for (const auto& x : te.containers())
                        if (x->visible && x->current && !x->name.empty() && narrow(x->name) == c.title &&
                            std::find(tused.begin(), tused.end(), x.get()) == tused.end()) {
                            tused.push_back(x.get());
                            return x.get();
                        }
                    return nullptr;
                };
                for (auto [c, m] : tpairs) {
                    char buf[512];
                    if (!m && !c->png.empty()) m = late_match(*c);
                    if (!m || !m->current) {
                        tsv_line(name, "#nomatch:tracks:" + c->title, c->png, L"", false, 1.0);
                        continue;
                    }
                    if (is_playlist_container(*m)) continue; // playlists aren't compared with Winamp
                    if (m->current->width() != c->w || m->current->height() != c->h)
                        for (const auto& l : m->layouts)
                            if (l.get() != m->current && l->width() == c->w && l->height() == c->h) {
                                m->switch_to(l.get());
                                break;
                            }
                    Surface wa, ours;
                    if (!read_png(c->png, wa)) continue;
                    te.tick();
                    render_for_capture(te, *m->current, ours);
                    finish_window(*m->current, te, ours);
                    const std::string key = "tracks:" + (m->script_made ? m->id + "_" + std::to_string(c->w) + "x" + std::to_string(c->h) : m->id);
                    const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(key) + L".png");
                    record(key, c->png, ours, false, share);
                    worst = std::max(worst, share);
                    const double px = compared_pixels(wa, ours);
                    total_diff += share * px;
                    total_px += px;
                    snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", "[tracks]", m->id.c_str(), wa.width(), wa.height(),
                             ours.width(), ours.height(), share * 100);
                    lines += buf;
                }
                // its windowshade modes (modes.txt "tracks:<id><TAB>shade"): the plan's clicks for "<id>:shade" in this
                // engine one after another, in the capture tools' order, each with its settle wait + 700 ms as on
                // Winamp's virtual clock, then its Vis turned off by the plan's "#vis_off_mode" clicks; "tracks:<id>:shade"
                std::ifstream tm_in(cap_dir + L"\\modes.txt");
                for (std::string line; std::getline(tm_in, line);) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    const std::vector<std::string> f = split(line, '\t');
                    if (f.size() < 3 || f[0].rfind("tracks:", 0) != 0) continue;
                    const std::string id = f[0].substr(7), key = f[0] + ":" + f[1];
                    char buf[512];
                    std::vector<PlanStep> steps = plan_mode_steps(cap_dir + L"\\plan.txt", name, id, f[1]);
                    bool ok = !steps.empty();
                    if (ok)
                        for (const PlanStep& st : plan_vis_off(cap_dir + L"\\plan.txt", name, id, f[1])) steps.push_back(st);
                    for (const PlanStep& st : steps) {
                        if (!(ok = click_step(te, st, true))) break;
                        run_for(te, (st.settle_ms + 700) / 1000.0, true);
                    }
                    // a "#vis_off_mode" line without steps: its Vis turned off directly (gen_skintest, /winamp_skin_vis:off)
                    if (ok && plan_vis_forced_off(cap_dir + L"\\plan.txt", name, id, f[1])) {
                        te.set_every_vis_mode(0);
                        run_for(te, 0.3, true);
                    }
                    Container* pm = ok ? te.find_container(id) : nullptr;
                    Surface wa, ours;
                    if (!pm || !pm->current || !read_png(cap_dir + L"\\" + widen(f[2]), wa)) {
                        snprintf(buf, sizeof buf, "  %-28s %-12s not reached or no capture\n", ("[tracks " + f[1] + "]").c_str(), id.c_str());
                        lines += buf;
                        tsv_line(name, "#nomatch:" + key, cap_dir + L"\\" + widen(f[2]), L"", false, 1.0);
                        continue;
                    }
                    te.tick();
                    render_for_capture(te, *pm->current, ours);
                    finish_window(*pm->current, te, ours);
                    const double share = compare_images(wa, ours, skin_out + L"\\" + sanitize(key) + L".png");
                    record(key, cap_dir + L"\\" + widen(f[2]), ours, false, share);
                    worst = std::max(worst, share);
                    const double px = compared_pixels(wa, ours);
                    total_diff += share * px;
                    total_px += px;
                    snprintf(buf, sizeof buf, "  %-28s %-12s Winamp %dx%d, ours %dx%d: %5.1f%% differ\n", ("[tracks " + f[1] + "]").c_str(), id.c_str(),
                             wa.width(), wa.height(), ours.width(), ours.height(), share * 100);
                    lines += buf;
                }
                te.stop();
            }
            char head[256];
            snprintf(head, sizeof head, ": %.1f%% of all pixels differ, worst window %.1f%%\n", total_px ? total_diff / total_px * 100 : 0.0, worst * 100);
            results.push_back({worst, block + head + lines});
            e.stop();
        } catch (const std::exception& ex) {
            results.push_back({2.0, block + ": load failed: " + ex.what() + "\n"});
            tsv_line(name, "#error", L"", L"", false, 1.0);
        }
    }
    std::sort(results.begin(), results.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::ofstream rep(out + L"\\report.txt");
    for (const auto& [w, b] : results) rep << b;
    for (const auto& [w, b] : results) printf("%s", b.c_str());
    return 0;
}

// A button Winamp's mouse doesn't reach: no image (its region is the image's) and no rectrgn="1" (BaseWnd::ptInRegion:
// its rectangle then); clicked through gen_skintest's Button.leftClick instead ("leftclick" plan steps).
bool unreachable_button(GuiObject* o) {
    return dynamic_cast<Button*>(o) && o->get_param("image").empty() && !o->id.empty() && atoi(o->get_param("rectrgn").c_str()) == 0;
}

// A visible point of o inside layout l where o is the topmost object hit (window coordinates): the one nearest its
// middle (rings of a 2 px grid around it), where a user clicks; a corner can be outside what Winamp takes (the
// region of a group drawn from its image: REM_-_Morning_Team_-'s shade "move" handle takes no click at its top left).
bool click_point(Layout& l, GuiObject* o, POINT& pt) {
    const RECT r = o->rect();
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int kmax = std::max(r.right - r.left, r.bottom - r.top) / 4 + 1;
    auto hits = [&](int xx, int yy) {
        if (xx <= r.left || yy <= r.top || xx >= r.right - 1 || yy >= r.bottom - 1) return false;
        if (xx < 0 || yy < 0 || xx >= l.width() || yy >= l.height()) return false;
        const POINT p{xx, yy};
        for (GuiObject* hit = l.hit_child(p); hit; hit = hit->parent())
            if (hit == o) {
                pt = p;
                return true;
            }
        return false;
    };
    for (int k = 0; k <= kmax; ++k)
        for (int j = -k; j <= k; ++j)
            for (int i = -k; i <= k; i += (j == -k || j == k) ? 1 : 2 * k) {
                if (hits(cx + 2 * i, cy + 2 * j)) return true;
                if (k == 0) break;
            }
    return false;
}

// The skin container a TOGGLE button's param opens (not Winamp's own windows: playlist editor, library...).
Container* toggle_target(Engine& e, const std::string& param) {
    const std::string alias = window_alias(param);
    if (alias == "pledit" || alias == "preferences" || alias == "about") return nullptr; // playlists aren't tested
    std::vector<std::string> ids;
    if (alias == "eq") ids = {"eq"};
    else if (alias == "library") ids = {"ml", "library"};
    else if (alias == "vis") ids = {"avs", "vis"};
    else if (alias == "video") ids = {"video"};
    else {
        std::string id = trim(param);
        if (const size_t semi = id.find(';'); semi != std::string::npos) id = trim(id.substr(0, semi));
        if (to_lower(id).rfind("guid:", 0) == 0) id = id.substr(5);
        ids = {id};
    }
    for (const std::string& i : ids)
        if (Container* c = e.find_container(i); c && !c->dynamic) return c;
    return nullptr;
}

void FakeHost::action(const std::string& action, const std::string& param, Layout* from) {
    const std::string a = to_lower(action);
    if (a == "switch" && from && from->container) {
        if (Layout* l = from->container->get_layout(param)) from->container->switch_to(l);
    } else if (a == "close" && !from) {
        app_closed = true;
    } else if (a == "minimize") {
        app_minimized = true;
    } else if (a == "toggle" && engine) {
        Container* c = toggle_target(*engine, param);
        // the scripts' say first, as the UI's (Engine::hook_component_toggle)
        const bool held = window_alias(param) == "pledit" && !(c && c->visible) && engine->playlist_in_holder(); // as the UI's
        if (engine->hook_component_toggle(window_alias(param), (c && c->visible) || held) != Engine::ComponentHook::none) return;
        if (held) return;
        if (c) c->visible ? c->hide() : c->show();
    }
}

// Every object of a layout, depth first.
void each_object(Group& g, const std::function<void(GuiObject*)>& f) {
    for (const auto& o : g.children) {
        if (auto* sub = dynamic_cast<Group*>(o.get())) each_object(*sub, f);
        f(o.get());
    }
}

// The "#animated" lines (see --modes) of a layout's looping animations (autoplay + autoreplay AnimatedLayers that show),
// where their frames differ, as layout lay_name (a panel state's "<layout>@<name>" too: Manutd's EQ panel, hidden at
// the start, loops ani.intro). With an engine (panel states): where the window's pixels change with its frames, as that
// engine renders the layout, so an animation a panel covers (JetBlue_Card's dance under its EQ panel) masks nothing.
template <class C, class L>
static void write_looping(std::ostream& out, const std::string& skin, C& c, L& l, const std::string& lay_name, Engine* render_with = nullptr) {
    each_object(l, [&](GuiObject* o) {
        auto* a = dynamic_cast<AnimatedLayer*>(o);
        if (!a || !a->autoplay || !a->autoreplay || a->frame_count() < 2) return;
        // hidden (itself or a group around it, e.g. a panel a script hides at load): nothing shows
        if (!a->is_visible()) return;
        const RECT r = a->rect();
        // only where its frames differ (4x4 blocks merged into rects): a window-sized animation
        // (WinAMPloid's flashing glow) leaves the rest of the window compared
        const int W = r.right - r.left, H = r.bottom - r.top, B = 4;
        if (W <= 0 || H <= 0) return;
        const int bw = (W + B - 1) / B, bh = (H + B - 1) / B;
        std::vector<char> blk(size_t(bw) * bh, 0);
        std::vector<uint32_t> first(size_t(W) * H);
        const int saved = a->frame, fc = a->frame_count();
        for (int f = 0; f < fc; ++f) {
            a->frame = f;
            Surface surf;
            if (render_with) render_with->render(l, surf);
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) {
                    const int sx = r.left + x, sy = r.top + y;
                    const uint32_t px = !render_with ? a->pixel_at(POINT{sx, sy})
                                        : sx >= 0 && sy >= 0 && sx < surf.width() && sy < surf.height() ? surf.data()[size_t(sy) * surf.width() + sx] : 0;
                    if (f == 0) first[size_t(y) * W + x] = px;
                    else if (px != first[size_t(y) * W + x]) blk[size_t(y / B) * bw + x / B] = 1;
                }
        }
        a->frame = saved;
        struct Run { int x0, x1, y0, y1; };
        std::vector<Run> open, done;
        for (int by = 0; by <= bh; ++by) {
            std::vector<Run> row;
            for (int bx = 0; by < bh && bx < bw;) {
                if (!blk[size_t(by) * bw + bx]) { ++bx; continue; }
                int e = bx;
                while (e < bw && blk[size_t(by) * bw + e]) ++e;
                row.push_back({bx, e, by, by + 1});
                bx = e;
            }
            std::vector<Run> next;
            for (auto& o2 : open) {
                auto it = std::find_if(row.begin(), row.end(), [&](const Run& q) { return q.x0 == o2.x0 && q.x1 == o2.x1; });
                if (it != row.end()) { o2.y1 = by + 1; next.push_back(o2); row.erase(it); }
                else done.push_back(o2);
            }
            for (auto& q : row) next.push_back(q);
            open = std::move(next);
        }
        for (const Run& q : done) {
            const int x = r.left + q.x0 * B, y = r.top + q.y0 * B;
            const int w = std::min(q.x1 * B, W) - q.x0 * B, h = std::min(q.y1 * B, H) - q.y0 * B;
            out << "#animated\t" << skin << '\t' << c.id << '\t' << lay_name << '\t' << x << ',' << y << ','
                << w << ',' << h << "\r\n";
        }
    });
}

// The "#browser" and "#bucket" lines (see --modes) for what a layout shows: browser objects (with browsers) and
// component buckets that show (the Thinger: Winamp's plug-in icons, ours foobar2000's windows), as layout lay_name
// (a panel state's "<layout>@<name>" too: a Thinger its click opens, D-K9's).
template <class C, class L>
static void write_shown_parts(std::ostream& out, const std::string& skin, Engine& e, C& c, L& l, const std::string& lay_name, bool browsers) {
    each_object(l, [&](GuiObject* o) {
        // shown only: a browser on a hidden tab (Mini_Me's User Guide) leaves the rest compared
        // a bucket with the skin's own contents (wndtype other than "buck": Loonatics' characters) is
        // drawn the same in both programs: compared
        std::string wt = o->get_param("wndtype");
        std::transform(wt.begin(), wt.end(), wt.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
        const bool bucket = dynamic_cast<ComponentBucket*>(o) != nullptr && (wt.empty() || wt == "buck");
        // a window holder of Winamp's own Media Library, Video or AVS window (Nitrous_Audio_CTI's): Winamp's window
        // there, ours empty: masked as a stand-in. Not the playlist's (its window, or a PlaylistEditor: Shark_by_HH's
        // drawer): empty in these states, compared (by request)
        bool own = false;
        if (o->is_a(cls::WindowHolder)) {
            const std::string ref = to_lower(o->get_param("param") + ";" + o->get_param("hold") + ";" + o->get_param("component"));
            for (const char* g : {"6b0edf80-c9a5-11d3-9f26-00c04f39ffc6", "f0816d7b-fffc-4343-80f2-e8199aa15cc3", "0000000a-000c-0010-ff7b-01014263450c",
                                  "guid:ml", "guid:video", "guid:avs"})
                own |= ref.find(g) != std::string::npos;
        }
        if ((!browsers || o->class_id() != cls::Browser) && !bucket && !own) return;
        if (!o->is_visible()) return;
        const RECT r = o->rect();
        if (own) {
            out << "#standin\t" << skin << '\t' << c.id << '\t' << lay_name << '\t' << r.left << ',' << r.top << ',' << (r.right - r.left) << ','
                << (r.bottom - r.top) << '\t' << l.width() << ',' << l.height() << "\r\n";
            return;
        }
        if (bucket) {
            // only where it shows: a bucket covered or clipped away (Official_Hot_Action_Cop_Skin's,
            // under the layout's art) draws the same in both programs
            Surface with, without;
            e.render(l, with);
            o->set_visible(false);
            e.render(l, without);
            o->set_visible(true);
            bool shows = false;
            for (int y = std::max(0L, r.top); !shows && y < std::min<long>(r.bottom, with.height()); ++y)
                for (int x = std::max(0L, r.left); x < std::min<long>(r.right, with.width()); ++x)
                    if (with.at(x, y) != without.at(x, y)) {
                        shows = true;
                        break;
                    }
            if (!shows) return;
        }
        out << (bucket ? "#bucket\t" : "#browser\t") << skin << '\t' << c.id << '\t' << lay_name << '\t' << r.left << ',' << r.top << ','
            << (r.right - r.left) << ',' << (r.bottom - r.top) << '\t' << l.width() << ',' << l.height() << "\r\n";
    });
}

// The click plan for winamp_capture / fb2k_capture --modes: every window state (a declared window open, a
// window in another layout) that clicks reach from a fresh start, found by clicking every visible object in
// a fresh engine and seeing what opens or switches (TOGGLE / SWITCH buttons, dblclick actions and the skin's
// own scripts), two clicks deep. One line per state: "skin<TAB>container id<TAB>container name<TAB>layout<TAB>
// steps", steps "id|name|kind|x|y|target id|target name" joined by ";" (the window clicked: container id and
// name; window coordinates; kind click, dblclick, or open: a click that opens the target window, skipped when
// it's already open). Panels: a click that shows, hides or slides a panel in a window that keeps its layout (a group
// with panel content, a one-shot animation played to its end, other objects of 1000 square px; not an effect's
// animations and buttons alone) and makes it look different is a state too, its layout "<layout>@<clicked object
// id>"; past the first click only where an earlier click revealed the object clicked. Playlist windows are left out; windows nothing opens are listed as
// "#unreachable<TAB>skin<TAB>container id", and every declared window as "#container<TAB>skin<TAB>id<TAB>name<TAB>layout" (name empty: no name= given; layout: the one it starts in)
// (the capture tools open them all at start), "#animated<TAB>skin<TAB>id<TAB>layout<TAB>x,y,w,h" (the parts its frames differ at, several lines) for each looping
// animation, "#browser<TAB>skin<TAB>id<TAB>layout<TAB>x,y,w,h<TAB>layout w,h" for each embedded web page (it
// stretches with a resized window), "#bucket<TAB>..." in the same form for each component bucket (the Thinger:
// Winamp's plug-in icons, ours foobar2000's windows) and "#about<TAB>skin" when
// the skin declares skin.about.group; "#ticker<TAB>skin<TAB>id<TAB>layout<TAB>x,y,w,h" for each song text that scrolls
// (ticker=1), masked in every state.
// "#vis_off<TAB>skin<TAB>steps": the clicks (steps as above) that turn the visualizer off, replayed before the
// tracks state is set up (no line: it starts with the visualizer off instead).
// "#vis_off_mode<TAB>skin<TAB>id<TAB>layout<TAB>steps": the same for a windowshade replayed in the tracks state, clicked
// after its steps; no steps: no click reaches its Vis (a layer over it), turned off directly.
// Waits: "#settle<TAB>skin<TAB>ms" after the start, "#settle_tracks<TAB>skin<TAB>ms" after the tracks state is
// set up, and each step's 8th field after that click: how long the capture tools wait before capturing
// (settle_wait).
// (struct PlanStep: above, by open_captured)

// The looping animations of a layout (autoplay + autoreplay AnimatedLayers) and its scrolling tickers (a
// title wider than its text box): their rects. They never settle; comparisons mask them ("#animated").
std::vector<RECT> looping_rects(Layout& l) {
    std::vector<RECT> out;
    each_object(l, [&](GuiObject* o) {
        auto* a = dynamic_cast<AnimatedLayer*>(o);
        if (a && a->autoplay && a->autoreplay && a->frame_count() >= 2) out.push_back(a->rect());
        auto* t = dynamic_cast<Text*>(o);
        if (t && t->ticker && t->drawn_width() > t->width()) out.push_back(t->rect());
    });
    return out;
}

// Simulated ms from now until the shown windows stop changing (which windows, their layouts and pixels; looping
// animations left out), looked at every 100 ms over horizon_ms; -1 when they still change in its last second
// (an endless animation: a clock, a script's timer).
// A hash of the shown windows (which windows, their layouts and pixels; looping animations left out).
// A layout's look: a hash of its render with its looping animations left out. Kept (FakeHost::layout_hashes) until
// the engine invalidates the layout, its size changes or its looping animations move (a skin's 4000x3000 canvas,
// Scattershot's, is rendered again only when something changed).
// Where a layout can show anything: its visible objects' rects and the groups (the layout too) whose background
// isn't fully transparent; the layout's size when the whole window is drawn opaque
// (no desktop alpha, no window region: Engine::render). Past it a render is transparent, so it needn't be rendered
// (Scattershot's 4000x3000 canvas of a transparent pixel, its buttons in the top left 371x221).
SIZE content_extent(Layout& l) {
    const SIZE full{std::max(1, l.width()), std::max(1, l.height())};
    if (!l.desktop_alpha_on() && !l.base_texture() && std::none_of(l.children.begin(), l.children.end(), [](const auto& c) { return c->region_op() != 0; }))
        return full;
    auto opaque_somewhere = [](const BitmapRef& b) {
        for (int y = 0; y < b.height(); ++y)
            for (int x = 0; x < b.width(); ++x)
                if (b.pixel(x, y) >> 24) return true;
        return false;
    };
    LONG r = 1, b = 1;
    auto add = [&](const RECT& rc) {
        if (rc.right > rc.left && rc.bottom > rc.top) r = std::max(r, rc.right), b = std::max(b, rc.bottom);
    };
    std::function<void(Group&)> walk = [&](Group& g) {
        if (const BitmapRef& bg = g.base_texture(); bg && opaque_somewhere(bg)) add(g.rect());
        for (const auto& c : g.children) {
            if (!c->visible) continue;
            if (auto* sub = dynamic_cast<Group*>(c.get())) walk(*sub);
            else add(c->rect());
        }
    };
    walk(l);
    return SIZE{std::min<LONG>(r, full.cx), std::min<LONG>(b, full.cy)};
}

uint64_t layout_hash(Engine& e, Layout& l) {
    auto* host = dynamic_cast<FakeHost*>(&e.host());
    const std::vector<RECT> looping = looping_rects(l);
    auto same_rects = [](const std::vector<RECT>& a, const std::vector<RECT>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!EqualRect(&a[i], &b[i])) return false;
        return true;
    };
    if (host) {
        const auto it = host->layout_hashes.find(&l);
        if (it != host->layout_hashes.end() && !host->dirty.count(&l) && it->second.w == l.width() && it->second.h == l.height() &&
            same_rects(it->second.looping, looping))
            return it->second.pixels;
    }
    // only what can show anything (content_extent), hashed to the exact extent of what it shows: as a full render's would be
    Surface s;
    const SIZE ext = content_extent(l);
    e.render(l, s, ext.cx, ext.cy);
    for (const RECT& r : looping)
        for (int y = std::max(0, int(r.top)); y < std::min(s.height(), int(r.bottom)); ++y)
            for (int x = std::max(0, int(r.left)); x < std::min(s.width(), int(r.right)); ++x) s.data()[size_t(y) * s.width() + x] = 0;
    int tw, th;
    trimmed_size(s.data(), s.width(), s.width(), s.height(), tw, th, 0, 0);
    uint64_t ph = 1469598103934665603ull;
    auto pmix = [&](uint64_t v) { ph = (ph ^ v) * 1099511628211ull; };
    pmix(uint64_t(l.width()) << 32 | uint32_t(l.height()));
    pmix(uint64_t(tw) << 32 | uint32_t(th));
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x) pmix(s.data()[size_t(y) * s.width() + x]);
    if (host) {
        host->layout_hashes[&l] = {l.width(), l.height(), looping, ph};
        host->dirty.erase(&l);
    }
    return ph;
}

// The open windows' looks (layout_hash); a layout not shown in a snapshot is forgotten (the engine doesn't
// invalidate hidden layouts).
uint64_t windows_hash(Engine& e) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    auto* host = dynamic_cast<FakeHost*>(&e.host());
    std::set<Layout*> shown;
    for (const auto& c : e.containers()) {
        if (c->dynamic || !c->visible || !c->current) continue;
        Layout& l = *c->current;
        for (char ch : c->id + ":" + l.id) mix(uint8_t(ch));
        mix(layout_hash(e, l));
        shown.insert(&l);
    }
    if (host)
        for (auto it = host->layout_hashes.begin(); it != host->layout_hashes.end();)
            it = shown.count(it->first) ? std::next(it) : host->layout_hashes.erase(it);
    return h;
}

int quiet_after(Engine& e, int horizon_ms = 10000, bool* low_res_last = nullptr) {
    auto snapshot = [&] { return windows_hash(e); };
    uint64_t prev = snapshot();
    int last = 0;
    bool lr_last = false;
    const long long runs = e.low_res_timer_runs();
    const double start = e.now();
    for (int step = 1; step * 100 <= horizon_ms; ++step) {
        run_for(e, 0.1, true);
        // the simulated time passed: a run_for ends on a timer tick, a little past its 0.1 s (ATL's spinner fade,
        // over at 8.5 s, counted 7.9 s after 79 steps)
        const int ms = int(std::lround((e.now() - start) * 1000));
        const uint64_t h = snapshot();
        if (h != prev) {
            last = ms;
            lr_last = e.low_res_timer_runs() != runs; // a low precision timer ran before it (and may have led to it)
        }
        prev = h;
    }
    if (low_res_last) *low_res_last = lr_last;
    return last > horizon_ms - 1000 ? -1 : last;
}

// How long the capture tools wait before capturing: until the windows stop changing, plus 0.1 s (an
// endless animation counts as none: it's masked).
// When a low precision timer (1 s or more: Wasabi checks those only every few multiplexer ticks) ran before
// the last change, one check interval more: when it fires, and so whatever it starts, depends on where the
// start or click falls between the checks, which differs between this run, a replay, foobar2000 and Winamp.
int settle_wait(Engine& e) {
    bool low_res = false;
    const int q = quiet_after(e, 10000, &low_res);
    const int slack = low_res && q > 0 ? int(Engine::timer_tick_ms * (Engine::timer_slices / Engine::timer_low_res_div) + 0.5) : 0;
    return (q < 0 ? 0 : q) + slack + 100;
}

// How long a Probe's start runs before its clicks (s): in --modes the skin's start settle wait (its plan's #settle), as
// the capture tools hold a start there and only then click: a click point found earlier misses where a start
// animation moves its object (Scion's radio slides down from y=60 to 165: the shade button's 293,97 hit nothing).
static double g_probe_start_wait = 0.5;
// --modes --workarea=l,t,r,b: the work area the captures run in (skins sizing their windows to it: Bento's main
// window, 0.85 of its height); the click points and masks of the plan are for the windows at that size
static RECT g_probe_work_area{0, 0, 1920, 1080};

struct Probe {
    FakeHost host;
    std::unique_ptr<Engine> e;
    // Started as the capture tools start a skin: every declared window open (Winamp's saved "activated" windows,
    // our saved open windows), Media Library, Video and AVS aside.
    void start(const std::wstring& path) {
        host.idle = true;
        host.quiet = true;
        host.work_area = g_probe_work_area;
        e = std::make_unique<Engine>(host, SkinData::load(path));
        host.engine = e.get();
        e->use_simulated_clock();
        // the time of day of Winamp's captures on gen_skintest's virtual clock (00:00:01 at its 0), not the engine's
        // 12:00: a script's time-of-day branch then shows what Winamp will (Casio-G-Shocked-V2's night glow over its vis)
        e->set_simulated_start(1000);
        e->start();
        // a copy: showing a window can make containers (Ebonite_2_1's), which would move the engine's list
        const std::vector<Ref<Container>> all = e->containers();
        for (const auto& c : all)
            if (!c->dynamic && !c->layouts.empty() && !c->visible && !is_untested_container(*c)) c->show();
    }
    // a fresh engine with the steps done; false if a step's window or object isn't there
    // step_wait: after each click (panels: as long as the capture tools wait, so a later click finds the panel in place)
    bool run(const std::wstring& path, const std::vector<PlanStep>& steps, double step_wait = 0.3) {
        start(path);
        run_for(*e, g_probe_start_wait, true);
        for (const PlanStep& st : steps) {
            if (!step(st)) return false;
            run_for(*e, step_wait, true);
        }
        return true;
    }
    // A step's click (an "open" step whose target is open already: nothing); false if its window or object isn't there.
    bool step(const PlanStep& st) { return click_step(*e, st); }
    // The visualizers' areas (container id, rect) in the tracks state reached after the steps (from a settled
    // start; as settle_tracks). Bare: only the first keep steps (those that reach a layout) but as much time (a
    // ticker crossing the areas has scrolled as far) and every Vis hidden: what the areas show with no visualizer at all.
    std::vector<uint32_t> area_pixels(const std::wstring& path, const std::vector<PlanStep>& steps, const std::vector<std::pair<std::string, RECT>>& areas, bool bare,
                                      size_t keep = 0) {
        double until = 0;
        if (bare) {
            Probe timed;
            timed.area_pixels(path, steps, {}, false);
            until = timed.m_steps_done_at;
        }
        start(path);
        settle_wait(*e);
        for (const PlanStep& st : bare ? std::vector<PlanStep>(steps.begin(), steps.begin() + std::min(keep, steps.size())) : steps) {
            if (!step(st)) return {};
            settle_wait(*e);
        }
        if (bare && e->now() < until) run_for(*e, until - e->now(), true);
        m_steps_done_at = e->now();
        if (bare)
            for (const auto& c : e->containers())
                if (c->current) each_object(*c->current, [&](GuiObject* o) {
                    if (dynamic_cast<Vis*>(o)) o->visible = false;
                });
        host.idle = false;
        host.status = 1;
        host.vu = 150;
        e->on_play_status_changed();
        run_for(*e, 0.3, true);
        host.status = -1;
        host.vu = 80;
        e->on_play_status_changed();
        settle_wait(*e);
        std::vector<uint32_t> v;
        for (const auto& [id, r] : areas) {
            Container* c = e->find_container(id);
            if (!c || !c->visible || !c->current) continue;
            Surface srf;
            e->render(*c->current, srf);
            for (int y = std::max(0, int(r.top)); y < std::min(srf.height(), int(r.bottom)); ++y)
                for (int x = std::max(0, int(r.left)); x < std::min(srf.width(), int(r.right)); ++x) v.push_back(srf.data()[size_t(y) * srf.width() + x]);
        }
        return v;
    }
    // settle_wait after the start (first) and after each step, in a fresh engine.
    std::vector<int> settle(const std::wstring& path, const std::vector<PlanStep>& steps) {
        start(path);
        std::vector<int> out{settle_wait(*e)};
        for (const PlanStep& st : steps) {
            if (!step(st)) break;
            out.push_back(settle_wait(*e));
        }
        return out;
    }
    // The clicks that turn the visualizer off, as a user would, from a settled start: the capture tools replay them
    // before setting up the tracks state, in Winamp and foobar2000 alike. A click on a Vis moves that Vis to its
    // next mode (Wasabi's SAWnd; the others keep theirs: Vis::on_mouse_down), and a start with the global mode off
    // leaves a Vis with its own (mode="1" in the XML, a script's setMode) on in Winamp: each shown Vis still on is
    // clicked until it's off. A Vis under a layer (Max_Payne's player.eq.cuts) can't be clicked, in Winamp either. Scripts that handle the click (-Flo-'s own modes) run as they do there. Each
    // step's wait: settle_wait after it. False when 12 clicks don't turn every Vis off, or a click changes a
    // window, or nothing shown is on (none to click: Juke_Box_1950's appears later): the tools then start the
    // tracks state with the visualizer off instead.
    // pre: clicks done first (each settled), the visualizer's own off clicks and a mode's steps: the clicks that then
    // turn off the Vis of the layout they reach (a shade's, made only when it's first shown: "#vis_off_mode").
    bool vis_left_on = false; // vis_off: false with a shown Vis still on that no click turns off (a layer over it)
    bool vis_off(const std::wstring& path, std::vector<PlanStep>& out, const std::vector<PlanStep>& pre = {}) {
        start(path);
        settle_wait(*e);
        for (const PlanStep& st : pre) {
            if (!step(st)) return false;
            settle_wait(*e);
        }
        auto with_pre = [&] {
            std::vector<PlanStep> all = pre;
            all.insert(all.end(), out.begin(), out.end());
            return all;
        };
        const auto before = state();
        auto shown_vis = [&](bool on_only) {
            std::vector<std::pair<Container*, Vis*>> v;
            for (const auto& c : e->containers()) {
                if (c->dynamic || !c->visible || !c->current) continue;
                each_object(*c->current, [&](GuiObject* o) {
                    // shown only: each Vis keeps its own mode (SAWnd), so a hidden one (a closed panel's) stays as it is
                    if (auto* vis = dynamic_cast<Vis*>(o); vis && vis->is_visible() && (!on_only || vis->mode != 0)) v.push_back({c.get(), vis});
                });
            }
            return v;
        };
        PlanStep last;
        std::vector<std::pair<std::string, RECT>> areas; // where the visualizers were on at the start
        for (const auto& [c, vis] : shown_vis(true)) areas.push_back({c->id, vis->rect()});
        for (int n = 0; n <= 12; ++n) {
            const auto on = shown_vis(true);
            // no Vis on: off once the areas look as with no visualizer at all; while the clicks show something else
            // there instead (-Flo-'s script cycles through animations before its "none"), the same click again
            if (on.empty() && (n == 0 || Probe().area_pixels(path, with_pre(), areas, false) == Probe().area_pixels(path, with_pre(), areas, true, pre.size()))) return n > 0;
            if (n == 12) break;
            // a shown Vis, preferably one still on, clicked where it's on top (else at its middle: what's there gets the click)
            std::vector<std::pair<Container*, Vis*>> order = on;
            for (const auto& cv : shown_vis(false)) order.push_back(cv);
            PlanStep st;
            bool found = false;
            for (const auto& [c, vis] : order) {
                if (on.empty()) break;
                if (!vis->is_visible()) continue;
                POINT pt{};
                if (!click_point(*c->current, vis, pt)) {
                    const RECT r = vis->rect();
                    pt = POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
                    if (!c->current->hit_child(pt)) continue;
                }
                st = PlanStep{c->id, narrow(c->name), "click", "", "", pt};
                found = true;
                break;
            }
            if (!found && on.empty()) {
                st = last;
                found = true;
            }
            if (!found || !step(st)) {
                vis_left_on = !on.empty();
                return false;
            }
            last = st;
            st.settle_ms = settle_wait(*e);
            if (state() != before) return false;
            out.push_back(st);
        }
        vis_left_on = true; // 12 clicks, still on
        return false;
    }
    // The tracks state as the capture tools set it up (a track played for 0.3 s, paused, moved to 0:05), from a
    // settled start (the visualizer turned off by vis_steps' clicks, else by its setting): settle_wait after it's reached. The VU meter has a level while playing and keeps one at the
    // paused position (Winamp's export_vu_get: the level decoded for the output time), so what scripts drive from
    // it (3Sat's speaker) and what starts with playback are waited for.
    int settle_tracks(const std::wstring& path, const std::vector<PlanStep>* vis_steps) {
        settle(path, vis_steps ? *vis_steps : std::vector<PlanStep>{});
        if (!vis_steps) e->cfg_set(cfg_sa_mode, 0); // the visualizer off in the tracks state (foobar2000: /winamp_skin_vis:off)
        host.idle = false;
        host.status = 1;
        host.pos_ms = 0;
        host.len_ms = 30000;
        host.title_text = L"3. Visualizer test - Tones";
        host.vu = 150; // made-up levels (150 playing, 80 paused), not measured: only so VU-driven parts change
        e->on_title_changed();
        e->on_play_status_changed();
        run_for(*e, 0.3, true);
        host.status = -1;
        host.pos_ms = 5000;
        host.vu = 80;
        e->on_play_status_changed(); // an outside seek: no System.onSeek (as foobar2000, Winamp)
        return settle_wait(*e);
    }
    double m_steps_done_at = 0; // area_pixels: the engine time after its steps
    std::map<std::string, std::string> state() const { // container id -> current layout ("" hidden)
        std::map<std::string, std::string> s;
        for (const auto& c : e->containers())
            if (!c->dynamic) s[c->id] = c->visible && c->current ? c->current->id : "";
        return s;
    }
    // What each open window's layout shows (container id -> one entry per object in tree order: shown, a group,
    // its rect): a click that changes it without switching the layout shows or hides a panel (Motorcycle's bottom
    // panel, -Flo-'s equalizer controls).
    // group: a group with content of a panel in it (not only animations and buttons: Motorcycle's smoke is an effect,
    // not a panel); effect: an AnimatedLayer or a button (shown or hidden with an effect's on/off); frame: a one-shot
    // AnimatedLayer's played to an end frame (setEndFrame, -Flo-'s reveal; -1: none; not one a value sets with
    // gotoFrame, ProjectDU_Fridge's equalizer bands)
    struct Shown { bool on; bool group; bool effect; RECT r; int frame; std::string id; };
    // What each open window looks like (container id -> a hash of its render, looping animations and tickers left
    // out): two panel states are one if they look the same (an object moved where nothing shows it: Motorcycle's
    // top panel past the window's edge).
    std::map<std::string, size_t> looks() const {
        std::map<std::string, size_t> s;
        for (const auto& c : e->containers())
            if (!c->dynamic && c->visible && c->current) s[c->id] = size_t(layout_hash(*e, *c->current));
        return s;
    }
    std::map<std::string, std::vector<Shown>> shown() const {
        std::map<std::string, std::vector<Shown>> s;
        for (const auto& c : e->containers()) {
            if (c->dynamic || !c->visible || !c->current) continue;
            auto& v = s[c->id];
            const RECT win{0, 0, c->current->width(), c->current->height()};
            each_object(*c->current, [&](GuiObject* o) {
                // shown: visible and within the window (a panel slid out of it isn't: Motorcycle's top panel)
                RECT r = o->rect(), in{};
                const bool on = o->is_visible() && IntersectRect(&in, &r, &win);
                auto* a = dynamic_cast<AnimatedLayer*>(o);
                const bool effect = a || dynamic_cast<Button*>(o);
                bool panel_group = false;
                if (auto* g = dynamic_cast<Group*>(o))
                    each_object(*g, [&](GuiObject* x) {
                        if (!dynamic_cast<Group*>(x) && !dynamic_cast<AnimatedLayer*>(x) && !dynamic_cast<Button*>(x)) panel_group = true;
                    });
                // a group of animations and buttons only (Motorcycle's exhaust cloud, "wolke"): an effect too, unless it has
                // a background of its own (The_Official_Slither_Winamp5_Skin's drawer: its art, with two buttons on it)
                auto* og = dynamic_cast<Group*>(o);
                const bool effect_group = og && !panel_group && !og->base_texture();
                if (og && og->base_texture()) panel_group = true;
                v.push_back({on, panel_group, effect || effect_group, r, a && !a->autoreplay && a->end_frame >= 0 ? a->frame : -1, o->id});
            });
        }
        return s;
    }
};

// A panel shown, hidden or slid between two states of one layout (Probe::shown): a group with panel content whose
// visibility, place or size changed (-Flo-'s drawer slides: gotoTarget), a one-shot animation of 1000 square px left on
// another frame (-Flo-'s equalizer reveal), or other objects of 1000 square px together shown or hidden; animations
// and buttons alone are an effect switched on or off, not a panel (Motorcycle's smoke and exhaust), unless one of
// 1000 square px slides (Official_Mad_Magazine_Skin's scalp and jaw); the
// signature of what the layout shows then (to tell panel states apart).
bool panel_change(const std::vector<Probe::Shown>& a, const std::vector<Probe::Shown>& b, const std::vector<bool>& blink = {}) {
    if (a.size() != b.size()) return true; // groups instantiated or removed
    if (getenv("SKINTEST_PANEL_DEBUG")) // what changed (modern_harness --modes, for a skin's panel states)
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].on != b[i].on || a[i].frame != b[i].frame || (a[i].on && b[i].on && !EqualRect(&a[i].r, &b[i].r)))
                fprintf(stderr, "  %s on %d->%d group %d effect %d frame %d->%d rect %ld,%ld,%ld,%ld\n", a[i].id.c_str(), a[i].on, b[i].on, a[i].group,
                        a[i].effect, a[i].frame, b[i].frame, b[i].r.left, b[i].r.top, b[i].r.right, b[i].r.bottom);
    long long area = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (i < blink.size() && blink[i]) continue; // changes on its own
        if (a[i].group && a[i].on && b[i].on && !EqualRect(&a[i].r, &b[i].r)) return true;
        // an effect's object of 1000 square px slid while shown (Official_Mad_Magazine_Skin's scalp, a group of one button,
        // and its jaw, a button: their scripts move them to open the head and the mouth); shown or hidden it's still an effect
        if (a[i].effect && a[i].on && b[i].on && !EqualRect(&a[i].r, &b[i].r) &&
            (long long)(b[i].r.right - b[i].r.left) * (b[i].r.bottom - b[i].r.top) >= 1000) return true;
        // a one-shot animation played to another frame and left there (-Flo-'s "EQ and Systems" button)
        if (a[i].on && b[i].on && a[i].frame != b[i].frame &&
            (long long)(a[i].r.right - a[i].r.left) * (a[i].r.bottom - a[i].r.top) >= 1000) return true;
        if (a[i].on == b[i].on) continue;
        if (a[i].group) return true;
        if (a[i].effect) continue; // an effect's animation or its on/off buttons
        const RECT& r = a[i].on ? a[i].r : b[i].r;
        area += std::max(0L, r.right - r.left) * std::max(0L, r.bottom - r.top);
    }
    return area >= 1000;
}
// What must hold still for a panel state; blink: the objects that change on their own, left out
// (The_Official_Slither_Winamp5_Skin's slugs1/slugs2, swapped all the time by its script)
std::string shown_signature(const std::vector<Probe::Shown>& v, const std::vector<bool>& blink = {}) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) {
        const auto& x = v[i];
        if (i < blink.size() && blink[i]) {
            s += '-';
            continue;
        }
        s += x.on ? '1' : '0';
 if (x.frame >= 0 && x.on) s += "[" + std::to_string(x.frame) + "]";
        if (x.group && x.on) s += "(" + std::to_string(x.r.left) + "," + std::to_string(x.r.top) + "," + std::to_string(x.r.right) + "," + std::to_string(x.r.bottom) + ")";
    }
    return s;
}

int modes(const std::wstring& dir, const std::wstring& plan, const std::vector<std::wstring>& names) {
    // "--state=<id>:<layout>@<name>=<object id>,..." after a skin: a panel state given for it (below); "--workarea=l,t,r,b"
    // anywhere: g_probe_work_area
    std::vector<std::wstring> skins;
    std::map<std::wstring, std::vector<std::string>> given;
    for (const auto& a : names) {
        if (a.rfind(L"--workarea=", 0) == 0) {
            RECT r{};
            if (swscanf_s(a.c_str() + 11, L"%ld,%ld,%ld,%ld", &r.left, &r.top, &r.right, &r.bottom) == 4 && r.right > r.left && r.bottom > r.top)
                g_probe_work_area = r;
            continue;
        }
        // "--private=<section>/<item>=<value>": a private value the skin starts with (skins.txt's private.*; one skin
        // per --modes run), as the captures seed it
        if (a.rfind(L"--private=", 0) == 0) {
            const size_t eq = a.find(L'=', 10);
            if (eq != std::wstring::npos) g_configs[a.substr(10, eq - 10)] = a.substr(eq + 1);
            continue;
        }
        if (a.rfind(L"--state=", 0) == 0) {
            if (!skins.empty()) given[skins.back()].push_back(narrow(a.substr(8)));
        } else skins.push_back(a);
    }
    int failed = 0;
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
        try {
            g_probe_start_wait = std::max(0.5, Probe().settle(path, {})[0] / 1000.0);
            Probe start;
            start.run(path, {});
            const auto start_state = start.state();
            std::set<std::string> seen; // "id:layout" reached (or open at start)
            std::map<std::string, std::wstring> names_of;
            std::set<std::string> playlists, untested;
            for (const auto& c : start.e->containers()) {
                names_of[c->id] = c->name;
                if (is_playlist_container(*c)) playlists.insert(c->id);
                if (is_untested_container(*c)) untested.insert(c->id);
            }
            for (const auto& [id, lay] : start_state)
                if (!lay.empty()) seen.insert(id + ":" + lay);
            std::set<std::string> panel_names; // "id:layout@name" given
            // the given states' names ("id:layout@name"): one the search below finds too is the given one (its own steps:
            // Bento_patched's Visualization tab with the AVS random setting turned off)
            std::set<std::string> given_names;
            for (const std::string& spec : given[name])
                if (const size_t eq = spec.find('='); eq != std::string::npos) given_names.insert(spec.substr(0, eq));
            std::set<std::string> start_points; // "id|x|y": the start's click points
            {   // the start's panels (what each window shows as it starts), so a click back to them isn't a state
                Probe settled;
                if (settled.run(path, {}))
                {
                    run_for(*settled.e, 3.0, true);
                    for (const auto& [id, h] : settled.looks()) seen.insert(id + ":" + start_state.at(id) + "@" + std::to_string(h));
                }
            }
            // The "#standin" lines of a window state (layout l of container c, shown in engine eng) as lay_name: stand-ins,
            // masked in comparisons with Winamp only: where our system skin's art shows instead of Winamp's own (its standard
            // frame, panel border, buttons... the skin lacks), a TabSheet's tabs and frame, and buttons toggling Winamp's
            // embedded windows (library, visualizations: Winamp lights them only on a show event after start, a bug we don't copy)
            auto write_standins = [&](std::ostream& o, Engine& eng, Container& c0, Layout& l0, const std::string& lay_name) {
                Container* c = &c0;
                Layout* l = &l0;
                auto line = [&](const RECT& r) {
                    if (r.right <= r.left || r.bottom <= r.top) return;
                    o << "#standin\t" << narrow(name) << '\t' << c->id << '\t' << lay_name << '\t' << r.left << ',' << r.top << ','
                      << (r.right - r.left) << ',' << (r.bottom - r.top) << '\t' << l->width() << ',' << l->height() << "\r\n";
                };
                for (const RECT& r : eng.fallback_texture_area(*l, {}, true)) line(r);

                // a TabSheet's tabs and frame (not the stack bar of type 2: the skin's own group): Winamp draws them from its
                // system skin, laid out otherwise (won't be matched); the pages inside are compared. Winamp's frame
                // (wasabi.tabsheet.content): the tab bar and the page's 2 px top edge, 2 px sides and bottom.
                std::function<void(Group&)> sheets = [&](Group& g) {
                    for (const auto& o : g.children) {
                        if (auto* t = dynamic_cast<WasabiContainer*>(o.get()); t && t->kind == "tabsheet" && t->type != 2) {
                            const RECT r = t->rect();
                            const LONG top = std::min(r.bottom, r.top + WasabiContainer::tab_h + 2), bottom = std::max(top, r.bottom - 2);
                            line(RECT{r.left, r.top, r.right, top});
                            line(RECT{r.left, top, std::min(r.right, r.left + 2), bottom});
                            line(RECT{std::max(r.left, r.right - 2), top, r.right, bottom});
                            line(RECT{r.left, bottom, r.right, r.bottom});
                        }
                        if (auto* sub = dynamic_cast<Group*>(o.get())) sheets(*sub);
                    }
                };
                sheets(*l);
                each_object(*l, [&](GuiObject* ob) {
                    auto* b = dynamic_cast<Button*>(ob);
                    if (!b || !b->visible || b->param.empty()) return; // its own flag: other layouts aren't shown now
                    // only while that window is open at start: Winamp's bug shows then
                    const std::string a = window_alias(b->param);
                    if (a != "library" && a != "vis") return;
                    bool open = false;
                    for (const auto& t : start.e->containers())
                        if (t->visible && !t->dynamic && window_alias(t->id) == a) open = true;
                    if (Container* t = toggle_target(*start.e, b->param); t && t->visible) open = true;
                    for (const XmlNode* cn : start.e->skin().containers()) // by its component= (Vodafone_Zoozoo's MLibrary)
                        if (window_alias(cn->get("component")) == a)
                            if (Container* t = start.e->find_container(cn->get("id")); t && t->visible) open = true;
                    if (open) line(ob->rect());
                });
            };
            // A panel state's masks (it doesn't take its window's: the panel can cover them, JetBlue_Card's EQ over its dance):
            // what it shows that's masked there, as engine pe shows it (animations where its pixels change)
            auto state_masks = [&](Engine& pe, const std::string& id, const std::string& lay, const std::string& name_l) {
                for (const auto& c : pe.containers())
                    if (c->id == id)
                        if (auto* l = c->get_layout(lay)) {
                            write_shown_parts(out, narrow(name), pe, *c, *l, name_l, true);
                            write_looping(out, narrow(name), *c, *l, name_l, &pe);
                            write_standins(out, pe, *c, *l, name_l);
                        }
            };
            // the window states (open at start, or a layout the clicks switch to) and their steps: their tabs below
            struct WindowState {
                std::string id, layout;
                std::vector<PlanStep> steps;
            };
            std::vector<WindowState> window_states;
            for (const auto& c : start.e->containers())
                if (!c->dynamic && c->visible && c->current && !playlists.count(c->id) && !untested.count(c->id))
                    window_states.push_back({c->id, c->current->id, {}});
            std::vector<std::vector<PlanStep>> frontier{{}};
            for (int depth = 0; depth < 2 && !frontier.empty(); ++depth) {
                std::vector<std::vector<PlanStep>> next;
                for (const auto& base : frontier) {
                    Probe here;
                    if (!here.run(path, base, 3.0)) continue;
                    const auto before = here.state();
                    // candidate clicks: every visible object of every open window, at a point where it's on top
                    std::vector<PlanStep> cands;
                    std::vector<std::string> cand_ids; // the clicked object's id (a panel state's name)
                    run_for(*here.e, 3.0, true); // a sliding panel there (drawer) in place, an opening animation over
                    const auto before_shown = here.shown();
                    const auto before_looks = here.looks();
                    for (const auto& c : here.e->containers()) {
                        if (c->dynamic || !c->visible || !c->current) continue;
                        std::set<std::pair<int, int>> pts;
                        if (depth == 0) // what the first clicks can click (the start's objects)
                            each_object(*c->current, [&](GuiObject* o) {
                                POINT pt{};
                                if (o->is_visible() && !o->ghost && click_point(*c->current, o, pt))
                                    start_points.insert(c->id + "|" + std::to_string(pt.x) + "|" + std::to_string(pt.y));
                            });
                        each_object(*c->current, [&](GuiObject* o) {
                            if (!o->is_visible() || o->ghost) return;
                            POINT pt{};
                            if (!click_point(*c->current, o, pt) || !pts.insert({pt.x, pt.y}).second) return;
                            if (getenv("SKINTEST_PANEL_DEBUG")) fprintf(stderr, "cand %s %s at %ld,%ld\n", c->id.c_str(), o->id.c_str(), pt.x, pt.y);
                            // a button without an image: Winamp's mouse doesn't reach it (its region is the image's;
                            // BaseWnd::ptInRegion), so winamp_capture clicks it through gen_skintest ("leftclick":
                            // Button.leftClick), the others with the mouse (Official_Midnight_Club_2_skin's vistoggle);
                            // not with rectrgn="1", whose rectangle takes the mouse (REM_-_Morning_Team_-'s shade
                            // "move" handle: its script waits for onLeftButtonUp, which Button.leftClick doesn't send)
                            const bool no_image = unreachable_button(o);
                            cands.push_back({c->id, narrow(c->name), no_image ? "leftclick" : "click", no_image ? o->id : "", "", pt});
                            cand_ids.push_back(o->id);
                            // a double-click, not on a grip: Winamp's press there starts a resize (Layer::onLeftButtonDown,
                            // Group::mouseResize: its own message loop, which takes the double-click; foobar2000 the
                            // same), so its dblClickAction never runs (Tewnz's top.left, resize="topleft")
                            const bool grip = !c->current->user_resize_mode(o->resize_mode).empty() || (!o->scale_mode.empty() && c->current->scalable);
                            if (!o->dblclick_action.empty() && !grip) {
                                cands.push_back({c->id, narrow(c->name), "dblclick", "", "", pt});
                                cand_ids.push_back(o->id + "-dbl");
                            }
                            // the mouse resting on an object whose script acts on it entering (Hellemium's drawer
                            // handle): a "hover" step, the mouse left there for the capture
                            if (here.e->handles(o, "onenterarea")) {
                                cands.push_back({c->id, narrow(c->name), "hover", "", "", pt});
                                cand_ids.push_back(o->id + "-hover");
                            }
                        });
                    }
                    // what changes on its own (blinking, swapped by a script): watched for 2 s without a click, left
                    // out of the tests below (a click's state is read at another moment)
                    std::map<std::string, std::vector<bool>> blink;
                    for (int k = 0; k < 4; ++k) {
                        run_for(*here.e, 0.5, true);
                        for (const auto& [id, v] : here.shown()) {
                            const auto b0 = before_shown.find(id);
                            if (b0 == before_shown.end() || b0->second.size() != v.size()) continue;
                            auto& m = blink[id];
                            m.resize(v.size());
                            for (size_t i = 0; i < v.size(); ++i) {
                                const auto& x = b0->second[i];
                                if (x.on != v[i].on || (x.on && x.frame != v[i].frame) || ((x.group || x.effect) && x.on && !EqualRect(&x.r, &v[i].r))) m[i] = true;
                            }
                        }
                    }
                    // a video the skin starts in that time without a click (Official_Smallville_Skin_-_The_WB's, a while
                    // after its start) isn't any click's
                    bool video_anyway = false;
                    if (Probe q; q.run(path, base, 3.0)) {
                        q.host.played_video = false;
                        run_for(*q.e, 3.3, true);
                        video_anyway = q.host.played_video;
                    }
                    for (size_t ci = 0; ci < cands.size(); ++ci) {
                        const PlanStep& st = cands[ci];
                        std::vector<PlanStep> steps = base;
                        steps.push_back(st);
                        Probe p;
                        if (!p.run(path, base, 3.0)) continue;
                        p.host.played_video = false; // a video the skin starts on its own (Official_Charmed's) isn't the click's
                        if (!p.step(st)) continue;
                        run_for(*p.e, 0.3, true);
                        bool found = false;
                        // a panel shown or hidden in a window that keeps its layout, steady a second later (not a
                        // blinking object): "<layout>@<clicked object id>"
                        run_for(*p.e, 3.0, true); // a sliding panel (drawer) in place, an opening animation over (-Flo-'s)
                        if (p.host.played_video && !video_anyway) continue; // the click played a video: not comparable (FakeHost::played_video)
                        if (p.host.app_closed || p.host.app_minimized) continue; // the click exits or minimizes the player
                        // past the first click, only a panel the earlier clicks revealed the clicked object in (Motorcycle:
                        // its bottom panel, then the EQ button on it), not every combination of independent toggles (what
                        // the others show isn't read then)
                        const bool revealed = depth == 0 || !start_points.count(st.id + "|" + std::to_string(st.p.x) + "|" + std::to_string(st.p.y));
                        const auto after_shown = revealed ? p.shown() : decltype(p.shown()){};
                        const auto after_looks = revealed ? p.looks() : decltype(p.looks()){};
                        const auto after_state = p.state();
                        run_for(*p.e, 1.0, true);
                        const auto later_shown = revealed ? p.shown() : decltype(p.shown()){};
                        for (const auto& [id, v] : revealed ? after_shown : decltype(after_shown){}) {
                            const std::string lay = after_state.at(id);
                            if (lay.empty() || before.at(id) != lay || playlists.count(id) || untested.count(id)) continue;
                            const auto b = before_shown.find(id);
                            const auto l = later_shown.find(id);
                            if (b == before_shown.end() || l == later_shown.end() || shown_signature(l->second, blink[id]) != shown_signature(v, blink[id])) {
                                if (getenv("SKINTEST_PANEL_DEBUG") && l != later_shown.end())
                                    fprintf(stderr, "  %s: not steady\n    %s\n    %s\n", cand_ids[ci].c_str(), shown_signature(v, blink[id]).c_str(), shown_signature(l->second, blink[id]).c_str());
                                continue;
                            }
                            if (!panel_change(b->second, v, blink[id])) continue;
                            // and it shows: the window looks different (not the same as before, nor as a state found)
                            if (before_looks.count(id) && after_looks.count(id) && before_looks.at(id) == after_looks.at(id)) continue;
                            const std::string key = id + ":" + lay + "@" + std::to_string(after_looks.count(id) ? after_looks.at(id) : 0);
                            if (seen.count(key)) continue;
                            seen.insert(key);
                            std::string label;
                            for (char ch : cand_ids[ci]) label += (isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.') ? ch : '_';
                            if (label.empty()) label = "panel";
                            std::string name_l = lay + "@" + label;
                            for (int k = 2; panel_names.count(id + ":" + name_l); ++k) name_l = lay + "@" + label + std::to_string(k);
                            panel_names.insert(id + ":" + name_l);
                            std::vector<PlanStep> s2 = steps;
                            if (given_names.count(id + ":" + name_l)) { // given in skins.txt: written there (below)
                                next.push_back(s2);
                                continue;
                            }
                            Probe sp;
                            const std::vector<int> waits = sp.settle(path, s2);
                            if (sp.host.app_closed || sp.host.app_minimized) continue; // the player exits (or minimizes) once the click's animation is over
                            for (size_t k = 0; k < s2.size(); ++k) s2[k].settle_ms = k + 1 < waits.size() ? waits[k + 1] : 100;
                            // the last click: at least as long as the panel was watched for here (a panel can start
                            // sliding in a while after it: Motorcycle's top panel)
                            s2.back().settle_ms = std::max(s2.back().settle_ms, 3000);
                            std::string txt;
                            for (const auto& x : s2) txt += (txt.empty() ? "" : ";") + x.text();
                            out << narrow(name) << '\t' << id << '\t' << narrow(names_of[id]) << '\t' << name_l << '\t' << txt << "\r\n";
                            // what the click shows that's masked there: a Thinger (D-K9's mainthingertoggle), a web page (Nokia_5800's), Winamp's own windows
                            // (Nitrous_Audio_CTI's), a looping animation (Manutd's EQ panel)
                            state_masks(*p.e, id, lay, name_l);
                            ++n;
                            next.push_back(s2);
                        }
                        for (const auto& [id, lay] : p.state()) {
                            if (lay.empty() || before.at(id) == lay || playlists.count(id) || untested.count(id) || seen.count(id + ":" + lay)) continue;
                            std::vector<PlanStep> s2 = steps;
                            if (before.at(id).empty()) { // opened: an "open" step, skipped where it's open already
                                s2.back().kind = "open";
                                s2.back().target = id;
                                s2.back().target_name = narrow(names_of[id]);
                            }
                            seen.insert(id + ":" + lay);
                            Probe sp;
                            const std::vector<int> waits = sp.settle(path, s2);
                            if (sp.host.app_closed || sp.host.app_minimized) continue; // the player exits (or minimizes) once the click's animation is over
                            for (size_t k = 0; k < s2.size(); ++k) s2[k].settle_ms = k + 1 < waits.size() ? waits[k + 1] : 100;
                            std::string txt;
                            for (const auto& x : s2) txt += (txt.empty() ? "" : ";") + x.text();
                            out << narrow(name) << '\t' << id << '\t' << narrow(names_of[id]) << '\t' << lay << '\t' << txt << "\r\n";
                            ++n;
                            found = true;
                            next.push_back(s2);
                            window_states.push_back({id, lay, s2});
                        }
                        (void)found;
                    }
                }
                frontier = std::move(next);
            }
            // Given panel states (skintest: skins.txt "click.<id>:<layout>@<name> = <object id> ..."; a "config:" one sets a
            // skin setting instead, see below): a panel our engine
            // doesn't show on its clicks, which the search above can't find then (IPHONE_THEME_ALBUM_ART_SUPPORT's EQ
            // drawer): its objects clicked in turn, each where it's on top after the clicks before it; Winamp shows the
            // panel, foobar2000 is compared with it
            for (const std::string& spec : given[name]) {
                const size_t colon = spec.find(':'), at = spec.find('@'), eq = spec.find('=');
                if (colon == std::string::npos || at == std::string::npos || eq == std::string::npos || !(colon < at && at < eq)) {
                    fprintf(stderr, "%s: bad state %s\n", narrow(name).c_str(), spec.c_str());
                    ++failed;
                    continue;
                }
                const std::string id = spec.substr(0, colon), name_l = spec.substr(colon + 1, eq - colon - 1),
                                  lay = spec.substr(colon + 1, at - colon - 1);
                std::vector<std::string> objs;
                for (size_t i = eq + 1; i <= spec.size();) {
                    size_t j = spec.find(',', i);
                    if (j == std::string::npos) j = spec.size();
                    if (j > i) objs.push_back(spec.substr(i, j - i));
                    i = j + 1;
                }
                std::vector<PlanStep> steps;
                std::string why;
                for (const std::string& obj : objs) {
                    // "config:{item guid}/<attribute>=<value>" (%XX escapes: skins.txt splits at spaces): a "config" step,
                    // the skin setting set as gen_skintest sets it in Winamp (Bento's top panel content, which a script's
                    // popup menu chooses)
                    if (_strnicmp(obj.c_str(), "config:", 7) == 0) {
                        std::string spec;
                        for (size_t i = 7; i < obj.size(); ++i)
                            if (obj[i] == '%' && i + 2 < obj.size() && isxdigit(static_cast<unsigned char>(obj[i + 1])) && isxdigit(static_cast<unsigned char>(obj[i + 2]))) {
                                spec += static_cast<char>(std::stoi(obj.substr(i + 1, 2), nullptr, 16));
                                i += 2;
                            } else spec += obj[i];
                        steps.push_back({id, narrow(names_of[id]), "config", spec, "", POINT{0, 0}});
                        if (Probe q; !q.run(path, steps, 3.0)) { why = "the clicks before " + spec + " failed"; break; }
                        continue;
                    }
                    // "hover:<object>": the mouse left resting on it (a "hover" step), not a click
                    const bool hover = _strnicmp(obj.c_str(), "hover:", 6) == 0;
                    const std::string obj_spec = hover ? obj.substr(6) : obj;
                    Probe p;
                    if (!p.run(path, steps, 3.0)) { why = "the clicks before " + obj + " failed"; break; }
                    run_for(*p.e, 3.0, true); // a sliding panel (drawer) in place
                    bool found = false;
                    // "<group id>/<id>": the object in that group (Winamp_Modern's options pages, every one's button
                    // "btn"); "action:<action>": a button by its action (the page list's id-less scroll arrows), "|" for its
                    // ";" (a comment in skins.txt)
                    const size_t slash = obj_spec.find('/');
                    const std::string want = slash == std::string::npos ? obj_spec : obj_spec.substr(slash + 1);
                    const std::string in_group = slash == std::string::npos ? std::string() : obj_spec.substr(0, slash);
                    const bool by_action = _strnicmp(obj_spec.c_str(), "action:", 7) == 0;
                    std::string action = by_action ? obj_spec.substr(7) : std::string();
                    std::replace(action.begin(), action.end(), '|', ';');
                    auto matches = [&](GuiObject* o) {
                        if (by_action) return _stricmp(o->get_param("action").c_str(), action.c_str()) == 0;
                        if (_stricmp(o->id.c_str(), want.c_str())) return false;
                        if (in_group.empty()) return true;
                        // the group's id, or its groupdef's (a bucket's entries: id-less groups of their groupdefs)
                        for (Group* g = o->parent(); g; g = g->parent())
                            if (!_stricmp(g->id.c_str(), in_group.c_str()) || !_stricmp(g->groupdef_id.c_str(), in_group.c_str())) return true;
                        return false;
                    };
                    for (const auto& c : p.e->containers()) {
                        if (found || c->dynamic || !c->visible || !c->current) continue;
                        each_object(*c->current, [&](GuiObject* o) {
                            POINT pt{};
                            if (found || !matches(o) || !o->is_visible() || o->ghost || !click_point(*c->current, o, pt)) return;
                            const bool no_image = unreachable_button(o);
                            steps.push_back({c->id, narrow(c->name), hover ? "hover" : no_image ? "leftclick" : "click", !hover && no_image ? o->id : "", "", pt});
                            found = true;
                        });
                    }
                    if (!found) { why = obj + " not shown or not clickable there"; break; }
                }
                if (objs.empty()) why = "no objects to click";
                if (!why.empty()) {
                    fprintf(stderr, "%s: state %s:%s: %s\n", narrow(name).c_str(), id.c_str(), name_l.c_str(), why.c_str());
                    ++failed;
                    continue;
                }
                const std::vector<int> waits = Probe().settle(path, steps);
                for (size_t k = 0; k < steps.size(); ++k) steps[k].settle_ms = k + 1 < waits.size() ? waits[k + 1] : 100;
                steps.back().settle_ms = std::max(steps.back().settle_ms, 3000);
                std::string txt;
                for (const auto& x : steps) txt += (txt.empty() ? "" : ";") + x.text();
                out << narrow(name) << '\t' << id << '\t' << narrow(names_of[id]) << '\t' << name_l << '\t' << txt << "\r\n";
                panel_names.insert(id + ":" + name_l);
                Probe q;
                if (q.run(path, steps, 3.0)) {
                    run_for(*q.e, 3.0, true);
                    state_masks(*q.e, id, lay, name_l);
                }
                ++n;
            }
            // Tabs: every page of a TabSheet (Wasabi:TabSheet with tabs; not the stack bar's menu, type 2) past its first
            // in each window state, as a panel state "<layout>@tab<page>" (page from 1; "@tab<sheet>-<page>" for a later
            // sheet of the layout, sheets in XML order): a "tab" step, a click on that tab (winamp_capture: gen_skintest's
            // TabSheet.setCurPage, Winamp's tabs being laid out otherwise; target "<sheet>:<page index>").
            for (const WindowState& ws : window_states) {
                Probe here;
                if (!here.run(path, ws.steps, 3.0)) continue;
                Container* c = here.e->find_container(ws.id);
                if (!c || !c->visible || !c->current || c->current->id != ws.layout) continue;
                std::vector<WasabiContainer*> sheets;
                std::function<void(Group&)> walk = [&](Group& g) {
                    for (const auto& o : g.children) {
                        if (auto* t = dynamic_cast<WasabiContainer*>(o.get()); t && t->kind == "tabsheet") sheets.push_back(t);
                        if (auto* sub = dynamic_cast<Group*>(o.get())) walk(*sub);
                    }
                };
                walk(*c->current);
                for (int si = 0; si < int(sheets.size()); ++si) {
                    WasabiContainer* t = sheets[si];
                    if (t->type == 2 || t->pages.size() < 2 || !t->is_visible()) continue;
                    // the tabs as WasabiContainer lays them out: Arial 13 text + 16 px, neighbours sharing an edge (tx)
                    Text style(here.e.get(), cls::Text, nullptr);
                    style.font = "Arial";
                    style.font_size = 13;
                    const RECT r = t->rect();
                    for (int k = 1, tx = r.left, tw = 0; k <= int(t->tab_names.size()) && k <= int(t->pages.size()); ++k, tx += tw - 1) {
                        tw = here.e->measure_text(t->tab_names[k - 1], style) + 16;
                        if (k >= 2) {
                            PlanStep st{c->id, narrow(c->name), "tab", std::to_string(si) + ":" + std::to_string(k - 1), "",
                                        POINT{tx + tw / 2, r.top + WasabiContainer::tab_h / 2 + 2}};
                            Probe p;
                            if (!p.run(path, ws.steps, 3.0) || !p.step(st)) continue;
                            Container* pc = p.e->find_container(ws.id);
                            std::vector<WasabiContainer*> ps;
                            std::function<void(Group&)> walk2 = [&](Group& g) {
                                for (const auto& o : g.children) {
                                    if (auto* x = dynamic_cast<WasabiContainer*>(o.get()); x && x->kind == "tabsheet") ps.push_back(x);
                                    if (auto* sub = dynamic_cast<Group*>(o.get())) walk2(*sub);
                                }
                            };
                            if (pc && pc->current) walk2(*pc->current);
                            if (si >= int(ps.size()) || ps[si]->current_tab != k - 1) {
                                fprintf(stderr, "%s: %s tab %d of sheet %d not reached by a click at %ld,%ld\n", narrow(name).c_str(),
                                        ws.id.c_str(), k, si, st.p.x, st.p.y);
                                continue;
                            }
                            std::vector<PlanStep> s2 = ws.steps;
                            s2.push_back(st);
                            const std::vector<int> waits = Probe().settle(path, s2);
                            for (size_t q = 0; q < s2.size(); ++q) s2[q].settle_ms = q + 1 < waits.size() ? waits[q + 1] : 100;
                            const std::string name_l = ws.layout + "@tab" + (si ? std::to_string(si) + "-" : std::string()) + std::to_string(k);
                            std::string txt;
                            for (const auto& x : s2) txt += (txt.empty() ? "" : ";") + x.text();
                            out << narrow(name) << '\t' << ws.id << '\t' << narrow(names_of[ws.id]) << '\t' << name_l << '\t' << txt << "\r\n";
                            run_for(*p.e, 3.0, true);
                            state_masks(*p.e, ws.id, ws.layout, name_l);
                            ++n;
                        }
                    }
                }
            }
            // every declared window: the capture tools open them all at start (Winamp: its saved "activated"
            // windows; foobar2000: our saved open windows)
            for (const auto& c : start.e->containers())
                if (!c->dynamic && !c->layouts.empty() && !is_untested_container(*c)) out << "#container\t" << narrow(name) << '\t' << c->id << '\t' << (c->named ? narrow(c->name) : std::string())
                                                                                                 << '\t' << (c->current ? c->current->id : std::string()) << "\r\n";
            // looping animations (autoplay, autoreplay AnimatedLayers): their rects, masked in foobar2000 comparisons
            // (real time: caught at any frame)
            for (const auto& c : start.e->containers()) {
                if (c->dynamic) continue;
                for (const auto& l : c->layouts)
                    // not a layout shadowed by an earlier one of its id (never shown: Mutant1's Thinger, included
                    // again inside its main container, adds a second "normal" there)
                    if (c->get_layout(l->id) == l.get()) write_looping(out, narrow(name), *c, *l, l->id);
            }
            // the song texts' tickers (ticker=1 on a title, artist, album, length or info display): their rects,
            // whatever the text at start (the tracks state shows the long title), masked in every state for now
            for (const auto& c : start.e->containers()) {
                if (c->dynamic) continue;
                for (const auto& l : c->layouts)
                    if (c->get_layout(l->id) == l.get()) each_object(*l, [&](GuiObject* o) {
                        auto* t = dynamic_cast<Text*>(o);
                        if (!t || !t->ticker) return;
                        const std::string& d = t->display;
                        if (d != "songname" && d != "songtitle" && d != "songartist" && d != "songalbum" && d != "songlength" &&
                            d != "songinfo" && d != "songinfo_localise")
                            return;
                        const RECT r = t->rect();
                        if (r.right <= r.left || r.bottom <= r.top) return;
                        out << "#ticker\t" << narrow(name) << '\t' << c->id << '\t' << l->id << '\t' << r.left << ',' << r.top << ','
                            << (r.right - r.left) << ',' << (r.bottom - r.top) << "\r\n";
                    });
            }
            // embedded web pages (browser objects) and component buckets: their rects, masked in comparisons with
            // Winamp (Winamp shows the page in Internet Explorer, ours its address; its Thinger lists Winamp's
            // plug-ins, ours foobar2000's windows)
            for (const auto& c : start.e->containers()) {
                if (c->dynamic) continue;
                for (const auto& l : c->layouts)
                    // not a layout shadowed by an earlier one of its id (never shown: Mutant1's Thinger, included
                    // again inside its main container, adds a second "normal" there)
                    if (c->get_layout(l->id) == l.get()) write_shown_parts(out, narrow(name), *start.e, *c, *l, l->id, true);
            }
            // stand-ins (write_standins) of every layout as it starts, and the layouts Winamp draws opaque
            for (const auto& c : start.e->containers()) {
                if (c->dynamic) continue;
                for (const auto& lref : c->layouts) {
                    Layout* l = lref.get();
                    if (c->get_layout(l->id) != l) continue; // shadowed by an earlier layout of its id: never shown
                    write_standins(out, *start.e, *c, *l, l->id);
                    // a layout asking for desktop alpha with a web page in it: Winamp draws it opaque (a real child window
                    // turns desktop alpha off: Group::isDesktopAlphaSafe); we keep the alpha, compared over black
                    bool real_child = false;
                    // every object, shown or not (Group::isDesktopAlphaSafe doesn't look at visibility)
                    each_object(*l, [&](GuiObject* o) { real_child |= o->class_id() == cls::Browser; });
                    if (l->desktop_alpha && real_child)
                        out << "#opaque\t" << narrow(name) << '\t' << c->id << '\t' << l->id << "\t0,0," << l->width() << ',' << l->height() << "\r\n";
                }
            }
            // how long after the start the windows settle (the capture tools wait that long)
            out << "#settle\t" << narrow(name) << '\t' << Probe().settle(path, {})[0] << "\r\n";
            // the clicks that turn the visualizer off before the tracks state ("#vis_off<TAB>skin<TAB>steps", steps
            // as above); no line: the tools start the tracks state with it off instead
            std::vector<PlanStep> vis_steps;
            const bool vis_ok = Probe().vis_off(path, vis_steps);
            if (vis_ok) {
                std::string txt;
                for (const auto& x : vis_steps) txt += (txt.empty() ? "" : ";") + x.text();
                out << "#vis_off\t" << narrow(name) << '\t' << txt << "\r\n";
            }
            out << "#settle_tracks\t" << narrow(name) << '\t' << Probe().settle_tracks(path, vis_ok ? &vis_steps : nullptr) << "\r\n";
            // the windowshades replayed in the tracks state ("tracks:<id><TAB>shade"): their Vis made on when first shown,
            // after the off clicks above; the clicks that turn it off there too, as above, clicked after the mode's
            // steps ("#vis_off_mode<TAB>skin<TAB>id<TAB>layout<TAB>steps")
            if (vis_ok)
                for (const WindowState& ws : window_states) {
                    if (ws.layout != "shade") continue;
                    std::vector<PlanStep> pre = vis_steps, mode_off;
                    pre.insert(pre.end(), ws.steps.begin(), ws.steps.end());
                    Probe vp;
                    if (!vp.vis_off(path, mode_off, pre)) {
                        // on, and no click reaches it (iRobot's shade: a layer over its Vis, in Winamp too): no steps, the
                        // tools turn it off directly
                        if (vp.vis_left_on) out << "#vis_off_mode\t" << narrow(name) << '\t' << ws.id << '\t' << ws.layout << "\t\r\n";
                        continue;
                    }
                    std::string txt;
                    for (const auto& x : mode_off) txt += (txt.empty() ? "" : ";") + x.text();
                    out << "#vis_off_mode\t" << narrow(name) << '\t' << ws.id << '\t' << ws.layout << '\t' << txt << "\r\n";
                }
            // the skin's about page (skin.about.group): captured in Preferences only when declared
            {
                Surface about;
                if (start.e->render_group("skin.about.group", 480, 390, about)) out << "#about\t" << narrow(name) << "\r\n";
            }
            for (const auto& [id, lay] : start_state)
                if (lay.empty() && !playlists.count(id)) {
                    bool any = false;
                    for (const std::string& k : seen) any |= k.rfind(id + ":", 0) == 0;
                    if (!any) out << "#unreachable\t" << narrow(name) << '\t' << id << "\r\n";
                }
        } catch (const std::exception& ex) {
            // the skin's plan cut short (no "#" lines: settle, containers, vis off): a failure, not a shorter plan
            // (skintest.py would store it with the capture, its states then replayed at the default settle time)
            fprintf(stderr, "%s: plan not finished: %s\n", narrow(name).c_str(), ex.what());
            ++failed;
        }
    }
    printf("%d plan entries\n", n);
    return failed ? 1 : 0;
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
    // A memory cap (a job object's process limit; HARNESS_MEM_MB, 4096 by default, 0: none): a skin script that
    // allocates without end (an endless loop adding items) fails with "bad allocation" instead of taking the
    // machine's memory; the harness runs on the user's desktop, many at once.
    if (const char* mb = getenv("HARNESS_MEM_MB"); !mb || atoll(mb) > 0) {
        if (HANDLE job = CreateJobObjectW(nullptr, nullptr)) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
            li.ProcessMemoryLimit = SIZE_T(mb ? atoll(mb) : 4096) * 1024 * 1024;
            if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) || !AssignProcessToJobObject(job, GetCurrentProcess()))
                CloseHandle(job); // already in a job that refuses nesting: no cap
        }
    }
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
    if (argc >= 5 && std::wstring(argv[1]) == L"--tooltip") return tooltip(argv[2], argv[3], argv[4]);
    if (argc >= 4 && std::wstring(argv[1]) == L"--batch") return batch(argv[2], argv[3], std::vector<std::wstring>(argv + 4, argv + argc));
    if (argc >= 3 && std::wstring(argv[1]) == L"--scan") {
        const bool dead = argc >= 4 && std::wstring(argv[2]) == L"--dead";
        return scan(argv[dead ? 3 : 2], dead);
    }
    if (argc >= 6 && std::wstring(argv[1]) == L"--sheet") return sheet(argv[2], argv[3], _wtoi(argv[4]), _wtoi(argv[5]));
    if (argc >= 5 && std::wstring(argv[1]) == L"--compare") return compare(argv[2], argv[3], argv[4], std::vector<std::wstring>(argv + 5, argv + argc));
    if (argc >= 4 && std::wstring(argv[1]) == L"--modes") return modes(argv[2], argv[3], std::vector<std::wstring>(argv + 4, argv + argc));
    if (argc < 3) {
        printf("usage: modern_harness <skin> <outdir> [seconds] | --batch <dir> <report> [skin ...] | --scan [--dead] <skin> | --compare <skins> <captures> <outdir> [skin ...] | --modes <skins> <plan.txt> [skin ...]\n");
        return 2;
    }
    return single(argv[1], argv[2], argc > 3 ? _wtof(argv[3]) : 1.0);
}
