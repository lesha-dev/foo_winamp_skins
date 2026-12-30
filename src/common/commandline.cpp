#include "common/stdafx.h"
#include "common/config.h"
#include "common/guids.h"
#include "common/version.h"
#include "classic/main_window.h"
#include "common/ui_host.h"
#include "modern/ui/modern_ui.h"

// foobar2000.exe "/winamp_skin:<path>" selects a skin from the command line (also forwarded to a running
// foobar2000): a .wal or folder with skin.xml for the modern engine, else a classic skin. It loads at once when
// our user interface runs (switching engines if needed), else it's remembered for its next start. "/winamp_skin_clock:HH:MM[:SS[.mmm]]" makes
// modern skins read that time of day from now on (until foobar2000 exits), so clocks show the same in every
// test run. "/winamp_skin_prefs:about" opens Preferences on the modern UI's Current skin page (the skin's about
// page). "/winamp_skin_vis:off" turns the running UI's visualizer off (the tracks state is captured that way, in the
// same foobar2000 as the start). "/winamp_skin_time:<ms>" puts modern skins' animations, timers and tickers on a
// virtual time that stands at 0 while the skin loads, then advances to ms and stands still (as the test Winamp's
// clock, unix/harness/gen_skintest), so looping animations show the same frame in both; given before
// "/winamp_skin:", for that load; "/winamp_skin_time:real" lets it run on. "/winamp_skin_tickers:off" (before "/winamp_skin:") stops modern skins' text tickers,
// as the test Winamp's gen_skintest does; "/winamp_skin_scale:1" (before "/winamp_skin:") puts every window of the
// skin at scale 1 once its scripts have started, and the running skin's at once (as gen_skintest in the test Winamp).
// "/winamp_skin_config:{item guid}/<attribute>=<value>" sets a setting of the running skin's scripts (Config.newItem's),
// as gen_skintest in the test Winamp: a plan's "config" step. "/winamp_skin_msgbox:off" writes skins' message boxes
// (System.messageBox) to the console instead of showing them. Used by the test tools (unix/harness/fb2k_capture) with a clean profile; harmless otherwise.
namespace wsz {
namespace {

constexpr char prefix[] = "/winamp_skin:";
constexpr char clock_prefix[] = "/winamp_skin_clock:";
constexpr char prefs_token[] = "/winamp_skin_prefs:about";
constexpr char vis_off_token[] = "/winamp_skin_vis:off";
constexpr char time_prefix[] = "/winamp_skin_time:";
constexpr char tickers_off_token[] = "/winamp_skin_tickers:off";
constexpr char scale_one_token[] = "/winamp_skin_scale:1";
constexpr char msgbox_off_token[] = "/winamp_skin_msgbox:off";
constexpr char config_prefix[] = "/winamp_skin_config:";


// Set when a /winamp_skin: skin is loaded (or selected for the UI's start): the event
// "Local\\foo_winamp_skins_loaded_<pid>" that unix/harness/fb2k_capture waits for.
struct signal_loaded {
    ~signal_loaded() {
        const std::wstring name = L"Local\\foo_winamp_skins_loaded_" + std::to_wstring(GetCurrentProcessId());
        if (HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, name.c_str())) {
            SetEvent(ev);
            // kept open for the process's life, so the tool still finds it set
        }
    }
};

class skin_commandline : public commandline_handler {
public:
    result on_token(const char* token) override {
        if (_stricmp(token, prefs_token) == 0) { // Preferences on the modern UI's Current skin page (its about page)
            ui_control::get()->show_preferences(guids::prefs_modern_skin_page);
            return RESULT_PROCESSED;
        }
        if (_stricmp(token, vis_off_token) == 0) {
            if (MainWindow* w = MainWindow::instance()) w->set_vis_mode(VisMode::off);
            else modern_ui::set_test_vis_off();
            return RESULT_PROCESSED;
        }
        if (_stricmp(token, tickers_off_token) == 0) { // for the next skin load (given before /winamp_skin:)
            modern_ui::set_test_tickers_off();
            return RESULT_PROCESSED;
        }
        if (_stricmp(token, msgbox_off_token) == 0) { // skins' message boxes to the console from now on
            modern_ui::set_test_msgbox_off();
            return RESULT_PROCESSED;
        }
        if (_stricmp(token, scale_one_token) == 0) { // for the next skin load (given before /winamp_skin:)
            modern_ui::set_test_scale_one();
            return RESULT_PROCESSED;
        }
        if (_strnicmp(token, config_prefix, sizeof(config_prefix) - 1) == 0) { // a skin setting in the running skin
            if (!modern_ui::set_test_config(token + sizeof(config_prefix) - 1))
                FB2K_console_formatter() << COMPONENT_NAME ": /winamp_skin_config: no such setting in the running skin: " << (token + sizeof(config_prefix) - 1);
            return RESULT_PROCESSED;
        }
        if (_strnicmp(token, time_prefix, sizeof(time_prefix) - 1) == 0) {
            const char* v = token + sizeof(time_prefix) - 1;
            int ms = 0;
            if (_stricmp(v, "real") == 0) modern_ui::set_test_time(-1);
            else if (sscanf_s(v, "%d", &ms) == 1 && ms >= 0) modern_ui::set_test_time(ms);
            else FB2K_console_formatter() << COMPONENT_NAME ": /winamp_skin_time: expected <ms> or real";
            return RESULT_PROCESSED;
        }
        if (_strnicmp(token, clock_prefix, sizeof(clock_prefix) - 1) == 0) {
            int h = 0, m = 0, s = 0, ms = 0;
            if (sscanf_s(token + sizeof(clock_prefix) - 1, "%d:%d:%d.%d", &h, &m, &s, &ms) >= 2 && h >= 0 && h < 24 && m >= 0 && m < 60 &&
                s >= 0 && s < 60 && ms >= 0 && ms < 1000)
                modern_ui::set_test_clock(((h * 60 + m) * 60 + s) * 1000 + ms);
            else
                FB2K_console_formatter() << COMPONENT_NAME ": /winamp_skin_clock: expected HH:MM[:SS[.mmm]]";
            return RESULT_PROCESSED;
        }
        const size_t n = sizeof(prefix) - 1;
        if (_strnicmp(token, prefix, n) != 0) return RESULT_NOT_OURS;
        const std::wstring arg = pfc::stringcvt::string_wide_from_utf8(token + n).get_ptr();
        wchar_t full[MAX_PATH * 4];
        const DWORD len = GetFullPathNameW(arg.c_str(), DWORD(std::size(full)), full, nullptr);
        const std::wstring path = len && len < std::size(full) ? std::wstring(full) : arg;
        const pfc::string8 path8 = pfc::stringcvt::string_utf8_from_wide(path.c_str()).get_ptr();
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            FB2K_console_formatter() << COMPONENT_NAME ": /winamp_skin: not found: " << path8;
            return RESULT_PROCESSED;
        }
        signal_loaded signal; // the test tools wait for it instead of a fixed time
        if (!ui_host::active()) FB2K_console_formatter() << COMPONENT_NAME ": /winamp_skin: the Winamp Skins UI isn't running; selected for its next start";
        ui_host::select_skin(path, false);
        return RESULT_PROCESSED;
    }
};

FB2K_SERVICE_FACTORY(skin_commandline);

} // namespace
} // namespace wsz
