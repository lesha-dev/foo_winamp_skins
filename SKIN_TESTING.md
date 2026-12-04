# Testing modern skins: harness, Winamp captures, status documents

How the modern (`.wal`) engine of foo_winamp_skins is checked against Winamp 5.9.2, skin by skin.
Read the workspace's `CLAUDE.md` and `BUILD.md` ("Skin tests") first; this file is the working procedure. Paths below are relative to the
workspace root, the folder that holds this repo (`foo_winamp_skins/`) next to `skintest/`, `winamp/` and the test installs.

## Workspace layout

| Path | What |
|---|---|
| `foo_winamp_skins/unix/harness/` | `modern_harness.cpp`, `winamp_capture.cpp`, `fb2k_capture.cpp`, `skins_report.py` (dev tools, not shipped) |
| `foo_winamp_skins/unix/build-x64/` | built `modern_harness.exe`, `winamp_capture.exe`, `fb2k_capture.exe` (and the component DLL) |
| `foo_winamp_skins/tests/` | `skintest.py` (the test suite) |
| `skintest/` | test data outside the repo: `skins.txt` (skins under test, accepted results), `goldens/`, `fb2k_goldens/`, `batch/` (accepted harness reports), `fb2k-x64/` + `fb2k-x86/` (test foobar2000 installs and profile templates), `runs/` (last run, `show` crops) |
| `skins_modern/` | 740 sample `.wal` skins (the test corpus) |
| `winamp-portable/` | portable Winamp 5.9.2 (`paths.ini`, class `WinampPortable`); ours to start/close freely |
| `skintest/winamp_captures/<skin>/` | Winamp screenshots per skin (outside the repo: they contain skin/Winamp art) |
| `foobar2000_x64/`, `foobar2000_x32/` | portable foobar2000 test installs |
| `winamp/` | Winamp source: check constants/algorithms only, never copy code |
| `tools/` | small PNG/MAKI analysis scripts (below) |
| `SKINS.txt`, `UNSUPPORTED.txt`, `FLO.txt`, `MINIME.txt`, `ALYSON.txt` | status documents (below) |
| `YYYY-MM-DD_HH-MM-SS.png` | screenshots the user drops in the root (Winamp vs foobar2000) |

## Building and running from WSL

- `cmake --build foo_winamp_skins/unix/build-x64 --target modern_harness` (or `winamp_capture`, or no target for everything incl. the DLL). Also build `build-x86` after component changes: both must compile.
- Both tools are Windows exes run through WSL interop: pass paths with `"$(wslpath -w <path>)"`; always wrap in `timeout`.
- Environment variables reach the exe only through `WSLENV`: `SHOW=playlist IDLE=1 WSLENV="SHOW:IDLE" ./modern_harness.exe ...` (names joined by `:`, no flags).
- Put temporary output (renders, compare dirs, batch reports) in the session scratchpad, not in the workspace.
- `'windows.h' file not found` / `msvcrtd.lib` errors after the WSL home directory changed: the build dirs cache the old `~/.xwin` path; reconfigure both with `cmake --fresh` and the commands in BUILD.md (they include `-DCMAKE_TRY_COMPILE_CONFIGURATION=Release`).

## Test suite (skintest) - use it first

`python3 foo_winamp_skins/tests/skintest.py <command>` runs and judges everything below without looking at
images; reference: `foo_winamp_skins/BUILD.md`, "Skin tests". Commands: `check [skin ...] [--fb2k x64|x86|both]`,
`fb2k`, `show <skin> [window]`, `accept`, `add`, `recapture`, `stabilize`, `list`, `remove`, `gaps`, `fb2k-setup`.

- Output is one line per failure and a summary; passes print nothing. Exit 0 / 1 (failed or unaccepted) / 2 (setup).
- Captures keep window transparency (screen over a black and a white backdrop); comparisons count alpha, so shapes,
  holes and edges are checked. Captures need the windows on a monitor and the desktop left alone.
- Clocks show Winamp's capture time in foobar2000 and the harness too (`t=` in the capture files); no clock masks.
- The visualizer is on (spectrum) without tracks and off in the tracks state, in both programs and the harness. In Winamp, a modern skin's Vis that keeps its own mode (`mode="1"`) is turned off by the plan's `#vis_off` clicks, or, where no click reaches it (`ghost="1"`), by the test plug-in `gen_skintest` (`unix/harness/gen_skintest.cpp`, x86; `winamp_capture --plugin` installs it for the run only).
- Media Library, Video and AVS windows are not tested (Winamp starts with them closed, as foobar2000): listed as `skipped` in `windows.txt`, no screenshot, no comparison.
- Each differing window (vs golden or Winamp) gets a labelled sheet, current | reference | difference, in
  `skintest/runs/diffs/[<skin>]_<window>_<src>_<dst>.png` (src `engine` = harness render, `fb2k-x64`/`fb2k-x86`; dst `golden`/`winamp`), for the user to look at; none when it doesn't differ.
- Never read whole compare PNGs to find a difference: `show` writes small zoomed crops of just the differing
  regions and prints their coordinates. Read a crop only when the coordinates alone don't explain it.
- `accept` changes the expected results: only when the user asked, or the change is the intended effect of the
  current task (say so in the reply).
- The tools below (`--compare`, `HIT=`, `DUMP=`, `tools/*.py`) are for investigating a failure, not for routine checks.

## modern_harness

Loads a skin with a fake host (no windows), runs its scripts, renders layouts to PNG. Modes:

- `modern_harness.exe <skin.wal|folder> <out_dir> [seconds]` - single skin: runs `seconds` (default 1), prints warnings/log lines, every container/layout with size, writes `<container>_<layout>.png` of each shown layout. Env switches:
  - `IDLE=1` nothing loaded (as in the Winamp captures); `STATUS=0/1/3` stopped/playing/paused; `TITLE=`, `POS=<ms>`, `LEN=<ms>`; `WORKAREA=WxH`
  - `SHOW=id[,id]` open containers; `LAYOUT=<container>:<layout>` switch; `THEME=<gammaset>` color theme
  - `COMPONENT=<name>` open a generic component window (stand-in for a foobar2000 UI element) and dump its holders; `STATUSBAR=1` uses the frame with a status bar (as the playlist does when the skin has no playlist window)
  - `HIT=x,y[;x,y;w<sec>;e<band>=<v>]` mouse downs in the shown layout (`CLICK=1` full click, `RBUTTON=1` right button), prints the hit chain
  - `DUMP=<container id>` prints every object of the shown layout (rect, visibility, text, font)
  - `MEASURE=font,size,text` prints the engine's text width/height
- `--batch <skins_dir> <report.txt>` - loads every skin, records warnings, script errors, unimplemented methods/events and no-op calls (in code that can run, `Script::reach`; of every `.maki` the skin's XML loads, also those not loaded at startup; unreferenced leftovers are skipped), features the skin offers that we don't (`feature:`), unknown XML attributes and values. `--scan [--dead] <skin>`: the script gaps of one skin; `--dead` also lists the scripts no XML loads (base-skin leftovers, not supported by decision) and the gaps only they would add. Input for `skins_report.py`. Takes ~10-20 s for all 742.
- `--modes <skins_dir> <plan.txt> [skin ...]` - writes the click plan for `winamp_capture --modes` (where a SWITCH button / dblclick switches each window to its other layouts). An object whose script handles `onEnterArea` is also tried with a `hover` step: the capture tools put the real mouse on it with `SetCursorPos` and leave it there for the capture (a script may read where the mouse is: Hellemium's drawer closes once it's away), then park it again after each mode; the harness enters the object and sets its `System.getMousePosX/Y` to that point. Skin names in the plan must be stems (no `.wal`).
- `--compare <skins_dir> <captures_dir> <out_dir>` - for each captured skin opens the same windows as Winamp had, renders them idle (as long as the capture tools waited: the plan's `#settle`, toggle buttons lit for open windows), writes `<out_dir>/<skin>/<window>.png` (Winamp | ours | red diff, side by side) and `report.txt`, worst skin first:
  - one line per window with sizes and `% differ`; `[layout]` lines for mode captures, `[about]` for `about_WxH.png` (`skin.about.group`)
  - Winamp windows with no skin container (Media Library, Winamp's own Playlist Editor) are drawn as our generic frame stand-ins: marked `(frame only: content not drawn)` and excluded from the totals; their % is expected to be high
  - to compare only some skins, copy their capture folders into a scratch captures dir and point `--compare` at it

The harness cannot draw what foobar2000 paints inside the skin (playlist contents, UI elements, the fb2k side of `paint_playlist_area`): those are checked in foobar2000 only.

## Capturing Winamp (winamp_capture)

```sh
cd foo_winamp_skins/unix/build-x64
SK=/mnt/winamp-foobar/skins_modern
timeout 900 ./winamp_capture.exe "$(wslpath -w /mnt/winamp-foobar/winamp-portable)" \
  "$(wslpath -w /mnt/winamp-foobar/skintest/winamp_captures)" --close-running "$(wslpath -w $SK/Foo.wal)" ...
```

- Per skin: restores `winamp-portable/Settings` from `Settings.clean` (clean defaults), starts Winamp with the skin, waits, saves every visible top-level window as `NN_<title>_WxH.png` plus `windows.txt` (work area + one line per window). A new capture replaces the skin's old folder. The Settings found at start are restored at the end.
- `--close-running`: Winamp is single-instance; this closes a running one (the portable Winamp is ours to use - always pass it). Without it the tool waits.
- Start-up prompts (ml_pmp "portable music player" for drive E:) are answered No automatically.
- `about_WxH.png`: if the skin declares `skin.about.group`, the tool opens Preferences > Skins > Modern Skins > Current skin and saves that group.
- Other layouts (shade, alternate modes): first `modern_harness --modes "$SK" plan.txt Foo.wal`, then `winamp_capture ... --modes plan.txt Foo.wal`: a fresh Winamp per click, saves `M<n>_*.png` and `modes.txt`.
- Waits: after the start, the plan's `#settle` time for the skin (from its skin window showing), after each click that step's own; `--wait secs` only where the plan has none; `--list file` for many skins.
- Captures show Winamp idle (nothing playing). Clocks in some skins show the current time when stopped.

### Test plug-in (gen_skintest)

A Winamp general-purpose plug-in for changing Winamp's state from inside its process, where nothing outside reaches (not shipped, test use only).

- Source `foo_winamp_skins/unix/harness/gen_skintest.cpp`; CMake target `gen_skintest`, x86 only (the test Winamp is 32-bit): `cmake --build foo_winamp_skins/unix/build-x86 --target gen_skintest`. `skintest.py` rebuilds it when the source is newer.
- Installed per run: `winamp_capture --plugin <gen_skintest.dll>` copies it to `winamp-portable/Plugins` before the first skin and deletes it after the last, with `in_skintest.dll` from beside it (`unix/harness/in_skintest.cpp`, CMake target `in_skintest`, x86): Winamp loads input plug-ins before general ones, and that one loads `gen_skintest.dll` and returns no input module (Winamp frees it), so gen_skintest is in before Winamp loads gen_ff and the skin; Winamp then loads it as its general plug-in, the same module. `skintest.py` passes it whenever modern skins are captured. Never leave it in the user's Plugins folder.
- Interface: on `init` it creates a message-only window of class `skintest_winamp`. Commands are messages sent to it (`FindWindowExW(HWND_MESSAGE, 0, L"skintest_winamp", 0)`); they run on Winamp's main thread.
  - `WM_APP + 1`, wParam = mode (0 off, 1 spectrum, 2 oscilloscope): sets every Vis in the skin's windows to that mode, as a skin script's `Vis.setMode` does. Returns how many Vis were set. `winamp_capture` sends it with 0 in the tracks state of modern skins whose plan has no `#vis_off` clicks (it logs the count; no plug-in window: a warning).
  - `WM_COPYDATA`, dwData 2, data `{uint32 layout window, wchar_t layout id[64]}`: shows that layout in the container of the given top-level layout window, as a skin script's `Container.switchToLayout` does (an unknown id is refused rather than falling back to the first layout). Returns 1 when already shown, 2 when switched, 10-15 when a lookup fails (see the source). `winamp_capture` sends it after each mode's clicks with the plan line's layout: a no-op where the clicks worked; where Winamp ignores them (Official_Midnight_Club_2_skin's top panel buttons) it switches, waits as after a click and logs "gen_skintest switched it".
  - `WM_COPYDATA`, dwData 3, data `{uint32 layout window, wchar_t object id[64]}`: clicks that object of the layout (`findObject`, in its groups too) as a skin script's `Button.leftClick` does (its `onLeftClick` and action). Returns 2 when clicked, 10-14 when a lookup fails. For the plan's `leftclick` steps: `modern_harness --modes` writes one (with the object id as its target) for a click on a button without an image and without `rectrgn="1"`, which Winamp's mouse doesn't reach (its region is the image's, `BaseWnd::ptInRegion`: Official_Midnight_Club_2_skin's `vistoggle`); with `rectrgn="1"` its rectangle takes the mouse, so it's a mouse click like any other (REM_-_Morning_Team_-'s shade `move` handle, whose script waits for `onLeftButtonUp`, which `Button.leftClick` doesn't send); the harness and foobar2000 replay it as a mouse click. Click points are the visible point of the object nearest its middle (the harness's hit test; a corner can be outside what Winamp takes, e.g. the region a group's image gives).
  - `WM_COPYDATA`, dwData 4, data `{uint32 layout window, wchar_t "<sheet>:<page>"[64]}`: shows that page (from 0) of the layout's sheet-th `Wasabi:TabSheet` (script objects with `setCurPage`, windows walked depth first, a parent first) through its `TabSheet.setCurPage`. Returns 2 when set, 10 not a Wasabi window, 13 no such sheet. For the plan's `tab` steps (below): Winamp's tabs aren't laid out as ours, so the click point (ours) can't be used there; the harness and foobar2000 replay it as a mouse click on our tab.
- Panel states (`<layout>@<name>`) get the plan masks of what they show (all of them, written for the state; not their window's, which the panel can cover: JetBlue_Card's EQ panel over its looping `dance`): `#bucket` (a default Thinger the click opens: D-K9's), `#browser` (Nokia_5800's web page), `#animated` (Manutd's EQ panel loops `ani.intro`) and `#standin` for a window holder (or `PlaylistEditor`) of Winamp's own Media Library, Video or AVS window (Nitrous_Audio_CTI); not the playlist's (its window or a `PlaylistEditor`: Shark_by_HH's drawer), which is empty there and compared; start windows get the same `#standin` lines.
  - `WM_APP + 2`, wParam = command, lParam = ms: the virtual clock, only when Winamp was started with `SKINTEST_CLOCK=1` (else -1). gen_skintest patches timer.w5s's and gen_ff.dll's `GetTickCount` / `QueryPerformanceCounter` to read a virtual time that stands at 0 while the skin loads, and takes over timer.w5s's server timer: it calls the multiplexer's proc once per resolution (33 ms) of virtual time. gen_skintest loads before gen_ff (in_skintest), so it patches gen_ff as it loads, and timer.w5s too when gen_ff loads it (gen_ff's `LoadLibraryW`/`LoadLibraryExW` hooked; only gen_ff's: patching every Winamp module's crashed playback in the tracks state); timer.w5s's first `SetTimer` is hooked (no OS timer, and it doesn't count as the multiplexer's first event), and an OS timer set before the plug-in loaded (older setups) has its WM_TIMERs dropped (a `WH_GETMESSAGE` hook; the proc, its timer id and the 33 ms period are taken from them: the multiplexer finds its server by that id, so a made-up one runs nothing and every animation stands still); the multiplexer's first event runs at virtual 0 when the clock starts. Loaded after gen_ff (before in_skintest), the low precision timers (1 s or more, due at `GetTickCount` + delay) a script started at load took the real tick count, some 50-100 ms before the clock's 0, and fired a check early (The_Chronicles_of_Narnia's 4000 ms sparkle timer, three frames ahead); otherwise it came at whatever point the skin's load pumped messages, and the frames changed from run to run. Its ticks stay on the 33 ms grid from virtual 0 after a hold at a time off it. The time of day follows the virtual time too: gen_ff's `_time64` and `GetSystemTimeAsFileTime` read today's 00:00:01 plus the virtual time (not 00:00:00: Maki's `getTimeOfDay` takes a first reading of 0 as "the same second" and adds the tick count since boot), command 4 returns it (ms since midnight), so a held skin's clock shows exactly the `t=` winamp_capture records, the same in every capture (clock goldens don't change with a recapture); skintest then passes it to foobar2000 with its milliseconds (real-time captures' are cut to the second). Commands: 0 none, 1 advance to ms at the real pace and stand still there, 2 run on with real time; returns the virtual time. `skintest.py add`/`recapture` (clock on by default; `SKINTEST_CLOCK=0` off) holds the start at the settle wait (`#virtual_time<TAB>ms<TAB>t=` in windows.txt); the harness (`use_exact_timer_ticks`) and foobar2000 (`/winamp_skin_time:<ms>`, from the plan's `#virtual_time` line) then render that same moment, and the start windows' `#animated` masks are dropped. To match Winamp's frames, ours on exact ticks: a tick every 33 ms, every tick run in turn at its own time however late the UI timer comes, a timer set while the skin loads first runs in tick 0 (Winamp's first multiplexer event comes at virtual 0 after the load and runs slice 0), and the skipped-run count is a float as in `MultiplexedTimer::lost`. An AnimatedLayer's unset start frame stays -1 as in Wasabi (autoplay sets 0): a script's `play()` starts at -1, a step behind (Vodafone_Zoozoo's character). Before its first step (-1) an AnimatedLayer draws nothing, past its last frame frame 0 (`getSourceOffsetX/Y`). The clock is released (command 2, `/winamp_skin_time:real`) once the start's windows are taken, so the about page runs on real time. Each mode capture has a start of its own on the clock: held at the start's settle time, every click sent while it stands still and followed by its settle wait + 700 ms on the virtual clock, so the capture (and its `t=`) comes at the same virtual time in every run. The tracks state (modern skins) has a start of its own on the clock: held at the start's settle time, the visualizer turned off and the tracks set up while held (playback itself is Winamp's core, not Wasabi's clock), then on by the tracks settle wait + 700 ms and held for the captures (`#virtual_time<TAB>ms<TAB>t=<TAB>from=<start's>` in tracks.txt). foobar2000 does the same in a fresh start (`#virtual_time_tracks` plan line: `/winamp_skin_time:<from>` at the launch, `/winamp_skin_vis:off` or the `#vis_off` clicks, the tracks, then `/winamp_skin_time:<ms>`), the harness too (`tracks:<id>` keys: the third test track played and paused at once, as `[%artist% - ]%title%`), and the tracks windows' `#animated` masks are dropped. Scripts' VU meter (`System.getLeftVuMeter`, VU-driven animations): in the tracks state Winamp's level is a constant 96 on both channels, not the music: paused and moved to 0:05, its output takes no data, so nothing is decoded there, `vu_get` finds no block within 200 ms and gen_ff's fallback, the SA data, gives its idle pattern (`7 * sin`, peak 6, x16). foobar2000's VuMeter gives the same after a seek while paused; gen_skintest's command 5 returns what gen_ff reads (left | right << 8 | from-SA << 16), recorded after the tracks captures as `#vu<TAB>left<TAB>right<TAB>sa=` in tracks.txt (not before them: without data, every SA read moves Winamp's idle spectrum, `sa_get`'s bouncing dot, which a skin's `getVisBand` shows, e.g. More_Blogz), and the harness pauses at that level (96 without the line). What the spectrum drives stays masked. Text tickers don't scroll in tests: `WM_APP + 3` sets `ticker="0"` on every Text (its `setXmlParam`, found through the GuiObject ancestor controller; `Text::setTickering` also puts the text back at its start), sent by winamp_capture as the skin shows and again before every capture; foobar2000 gets `/winamp_skin_tickers:off` and the harness (`--compare`) the same switch (`g_test_tickers_off`: `ticker="1"` ignored). So the `#ticker` plan lines are no longer masked. Panels: `modern_harness --modes` also finds clicks that show, hide or slide a panel inside a window that keeps its layout (a group with panel content, a one-shot animation played to its end frame, or other objects of 1000 square px; not an effect's animations and buttons alone, e.g. Motorcycle's smoke) and make it look different; past the first click only where the earlier click revealed the object. Each is a mode entry with layout `<layout>@<clicked object id>` (Motorcycle `main:normal@hintergrund`, -Flo- `main:normal@animationbutton`), its last click waited at least 3 s; winamp_capture / fb2k_capture replay it like any mode (no window change expected), the harness replays its clicks in a fresh start, and skintest gives the key its window's `skins.txt` masks (`panel_keys`); plan masks only its own (`#opaque` excepted: the layout's). Its `#animated` lines are where the window's pixels change with the frames in that state (an animation a panel covers masks nothing); like the start's and the other modes', they're dropped when the start was captured on the virtual clock (each mode is captured from a start held there). Idle state only, no tracks. A panel the search can't find because our engine doesn't show it on its clicks (IPHONE_THEME_ALBUM_ART_SUPPORT's EQ drawer: its drawer's `EQButton`) is given in `skins.txt` as `click.<id>:<layout>@<name> = <object id> ...`: skintest passes it to `--modes` (`--state=<id>:<layout>@<name>=<object id>,...` after the skin), which clicks those objects in turn, each where it's on top after the clicks before it, and writes the entry with its masks; an object not shown or not clickable fails the plan. A stored plan without a given state is made again. Tabs: every page past the first of a `Wasabi:TabSheet` with tabs (not the stack bar of `type="2"`, whose pages are in a menu) in each window state (open at start, or a layout the clicks switch to) is a panel state too, `<layout>@tab<page>` (page from 1; `@tab<sheet>-<page>` for a later sheet of the layout): the window's steps and a `tab` step, a click at our tab's middle with target `<sheet>:<page index>`, which winamp_capture sends to gen_skintest (dwData 4) instead (Mini_Me `About:About@tab2`..`tab4`, Anexa `colour_window:normal@tab2`, `tab3`); `--modes` checks that the click reaches the page and reports on stderr when it doesn't. Crashes: a Winamp crash (gen_crasher's "Winamp Error Reporter", whose reporter.exe then tries to mail the report: "no email program" in the sandbox) is caught after the start's settle wait and before each mode capture: the start makes the skin broken (`broken.txt`: "Winamp crashed (Error Reporter)"), a mode goes to `dialogs.txt`; reporter.exe is ended, and gen_crasher's `_crash.log` / `_crash.dmp` are kept with the capture as `crash.log` / `crash.dmp` (the dump whole: Winamp is ended once reporter.exe runs). Negative timer delays: timer.w5s's wheel crashes on a timer whose delay is below minus its resolution (a null slice in `TimerMultiplexer::distribute`; timers set while the skin loads crash the wheel's first tick, --Vortex--'s); gen_skintest patches distribute's two calls in the test Winamp's timer.w5s (its bytes checked first) to start such a timer at 0 ms, as our engine does (`Timer::start`), and winamp_capture logs how many as `#negative_timers` in windows.txt (gen_skintest command 7). Dialogs: a mode entry whose clicks open a dialog (a `#32770` window of the program: MERV_skin_v2's `player.pictures` opens Winamp's "Open file(s)") isn't captured, the dialog would cover the window: winamp_capture and fb2k_capture write it to `dialogs.txt` (`id<TAB>layout<TAB>title and texts`) instead of `modes.txt` (fb2k_capture cancels it and starts the next entry fresh). skintest reports it: Winamp's as info (not compared), foobar2000's as a failure (not captured). A TabSheet's tabs and frame (the tab bar with the page's 2 px top edge, its 2 px sides and bottom; not a `type="2"` stack bar, the skin's own group) are masked in every comparison with Winamp by default (`#standin` lines): Winamp draws them from its system skin (`wasabi.tabsheet.content`, tab buttons laid out otherwise), which we don't match; the pages are compared. Randomness: gen_skintest gives gen_ff's `rand` its own generator seeded with 1 (`srand` ignored), as the engine's `System.random` on its test clocks (`Engine::random`), and winamp_capture logs how often it was called (`#rand` in windows.txt). Loaded before gen_ff (in_skintest), it covers a script's `random` at `onScriptLoaded` too; before that it didn't, and such a skin is tested as patched copies, one per variant, its `random` replaced in the .maki (New_York_Minute_Winamp5_Skin_rand0 / _rand1: `random` renamed to `frac`, giving 0; _rand1 also swaps the two layout names it picks from). Checked on ORBAMP and Vodafone_Zoozoo: 0% unmasked in both states and all three programs, the same frames over repeated captures. Frozen time also stops clocks' redraws.
- How it reaches the objects: every `BaseWindow_RootWnd` window of the process holds its Wasabi window (`ifc_window`) in `GWLP_USERDATA`; the plug-in walks each window's tree (`enumRootWndChildren`), takes each one's GuiObject and ScriptObject, recognises a Vis by its interface GUID, and calls the method from the class's exported script functions (`setMode` with a Maki int; the layout switch: the layout's `getContainer`, then the container's `getLayout`, `getCurLayout` and `switchToLayout` with a Maki string; called as C++ calls script functions: no command, vsd -1). All calls go through Wasabi's `Dispatchable::_dispatch` with Winamp's message numbers and GUIDs, which the source lists with the Winamp headers they come from (constants only; no Winamp code is copied).
- Why not the setting: changing Wasabi's "Spectrum analyzer mode" at run time doesn't reach an existing Vis, because `SAWnd::viewer_onEvent` compares the setting's wide-character name as a narrow string, so the check never matches. A skin's own `mode=` overrides the setting at the start, and a `ghost="1"` Vis takes no clicks.
- Maki's `scriptVar` is packed (`#pragma pack(1)`): 12 bytes, the value at offset 4; script functions return it through a hidden pointer (x86 cdecl). The plug-in's struct must match (it has a `static_assert`).
- Adding a command: a new `WM_APP + n` case in `wnd_proc`, a sender in `winamp_capture` and a line here. The same walk reaches any skin object by class GUID, id or script method (e.g. to freeze animations at the same moment as foobar2000's captures).

## Per-skin procedure

1. Pick a skin whose API is `ok` in `SKINS.txt` (or implement what its API column lists first - check every detail in `winamp/Src` Wasabi/gen_ff, trace wiring, keep UNSUPPORTED in sync).
2. `skintest.py add <skin>`: Winamp capture (every window and layout the skin's clicks reach, about page), added to `skintest/skins.txt` as pending, per-window differing pixels printed. Playlists are not compared with Winamp (by decision); only their foobar2000 captures are compared with the accepted ones.
3. `skintest.py show <skin>` for the windows that differ; investigate with `tools/` scripts and the harness switches (below), find the cause in Wasabi sources, fix the engine, rebuild, `skintest.py check <skin>`. Target 0 px for skin-drawn windows; any remaining difference must be explained (Winamp's own content, our deliberate deviations, system-skin art - ask before replacing Winamp art).
4. `skintest.py check` (all listed skins) to catch regressions; `--fb2k x64` for UI-layer changes (x86 / `both` only when the user asks).
5. When the user agrees, `skintest.py accept <skin>` (and `stabilize` if its foobar2000 captures move by themselves).
6. The user then checks it in foobar2000 by hand (below) and reports differences with screenshot pairs.
7. When the user says so, mark it in SKINS.txt (Manual / Shot) and update docs.

## Testing in foobar2000

`skintest.py check --fb2k x64` (or `fb2k x64`) runs the real DLL (newest of the WSL and VS builds) in test installs under `skintest/` - never in `foobar2000_x64`/`_x32` - and compares with accepted captures and Winamp. Run x86 (`x86` / `both`) only when the user asks. It takes over the desktop for ~5 s per skin (~1 min for 12 skins; idle and with tracks loaded).

- Windows opened: every container the skin declares; for a skin without a playlist window, also our generic-frame playlist (`fb2k.playlist`) when Winamp's capture has its Playlist Editor open (window `Playlist_Editor`).
- Playlist captures are compared only with their accepted foobar2000 capture. When a change makes them differ (or adds new ones), tell the user which skins/windows and the capture paths (`skintest/runs/fb2k-x64/<skin>/`, `show` crops); the user compares and accepts or declines - don't accept them yourself.

What it can't see (clicking, playback, docking) is still checked by the user:

- The user builds in VS 2026 and runs `redeploy.bat [x64|x86]` in the workspace root (closes the portable foobar2000, copies the newest DLL - VS or WSL build - and restarts it). The WSL DLL builds are compile checks; tell the user when a rebuild + redeploy is needed.
- Bugs come back as screenshot pairs in the workspace root (`2026-11-18_22-07-43.png` Winamp, `..._22-07-47.png` foobar). Compare pixels with `tools/pngread.py`, reproduce in the harness where possible (`SHOW=`, `IDLE=1`, `DUMP=`).

### Command line

- `foobar2000.exe "/winamp_skin:<path>"` selects a skin (`.wal` or a folder with `skin.xml` for Winamp Modern
  Skins, else Winamp Skins); also works with foobar2000 already running.
- `foobar2000.exe /winamp_skin_clock:12:00` (`HH:MM[:SS[.mmm]]`) makes modern skins show that time of day (until foobar2000 exits).
  Used by the skin tests.
- `foobar2000.exe /winamp_skin_time:<ms>` (before `/winamp_skin:`): modern skins' timers and animations on a virtual time that stands at 0 while the skin loads, then advances to ms and stands still (as gen_skintest's clock); `/winamp_skin_time:real` runs on. Used by the skin tests.
- `foobar2000.exe /winamp_skin_prefs:about` opens Preferences on the modern skin's *Current skin* page.

## Analysis tools (`tools/`, Python 3, no dependencies)

Compare images are `Winamp | ours | diff` side by side; `ww` = width of one window.

- `pngread.py` - `load(path)` -> `(w, h, bytes_per_pixel, rows)`
- `diffbox.py <compare.png> <ww>` - differing pixel count and their clustered bounding boxes
- `zoom2.py <compare.png> <ww> <out.png> <scale> x0,y0,x1,y1 ...` - enlarged crops, Winamp above ours, for viewing
- `shift.py <compare.png> <ww> x0,y0,x1,y1` - best x/y offset aligning ours to Winamp in a box (finds 1-px placement errors)
- `makidump.py <skin.wal> <path/in/zip.maki>` - MAKI disassembler (events, calls with arg counts) to see what a skin's script does

## Status documents (workspace root)

All plain text, aligned columns. Edit with Python (preserve BOM and line endings); never document skin bugs; deliberate deviations are stated as decisions.

### SKINS.txt and UNSUPPORTED.txt (generated)

```sh
S=<scratchpad>
cp /mnt/winamp-foobar/SKINS.txt $S/SKINS.prev.txt          # backup, marks live in it
cd foo_winamp_skins/unix/build-x64
timeout 300 ./modern_harness.exe --batch "$(wslpath -w /mnt/winamp-foobar/skins_modern)" "$(wslpath -w $S/batch.txt)" > $S/batch.log 2>&1
cd /mnt/winamp-foobar && python3 foo_winamp_skins/unix/harness/skins_report.py $S/batch.txt
```

- `skins_report.py` runs in the workspace root, rewrites both files, keeps the existing Manual/Shot marks (read from the old SKINS.txt by header column positions) and uses `winamp/Src` to separate skin typos from attributes we lack.
- `SKINS.txt`: legend, count of `API ok` skins, then one row per skin: `Manual` (clicked through in foobar2000 by the user), `Shot` (compared with Winamp captures), `API` (`ok` or the gaps list).
- Marks are set only when the user says so: replace the 3 chars at the `Manual`/`Shot` header column with `yes` in that skin's row (Python, locate column via the header line `Skin ... Manual  Shot  API`).
- `UNSUPPORTED.txt`: every gap over all skins with the number of skins using it, most used first; declined features and not-per-skin notes (font renderer) are in its header - update the header by hand when such a decision changes.
- After regenerating, diff against the backup (`grep` the items you touched) to confirm only the expected entries moved.
