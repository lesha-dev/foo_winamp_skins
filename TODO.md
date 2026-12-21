# TODO

- [~] Support Winamp Modern skins (.wal: XML + MAKI scripts, freeform layouts) — essentially a separate engine.

## Now
- take next skin with lowest unsupported index

## Next
- speedup harness
- Check what we do when a skin has script errors
- Drop mask.fb2k.* masks from the foobar2000 golden comparison (ours vs our accepted capture). E.g. MD_-_Iwakura_Lain_the_Fourth_v1 tracks:opensource_notifier_prefs: the masked radio buttons changed (squares to circles) unseen
- Winamp_Modern (+ easter egg visualization with lamas)
- Bento_patched
- Quinto_5.4
- paddings in About window
- [ ] When there are too many skins, there's no way to fit them into menu
- fix pink selection and header separator
- find info on Modern Skin Plus Pack
- install skin through preferences (install button + drag-n-drop)
- add Lock UI to preferences
- write help to items in preferences
- inspect:
  - .wal files inside skins
  - exes
  - single dll
  - single wsz

## Backlog
- [ ] Resizing a panel with snapped panel on the bottom doesn't move that bottom panel
- [ ] New panels are opened somewhere over the display edge and one below the other
- [ ] Lock: hide close button, disable resize
- [ ] Hacks for Default UI and Columns UI
      - Pick up current Playlist layout for Default UI's Playlist
      - Force fonts and colors to Columns UI
          - force transparent background to panel
      - force set border to nested panel
- [ ] Rename default panels
- [ ] Show classic windows as default panels

## Low priority
- [ ] Support AIMP skins

## Done
- [x] snap while resizing
- [x] EQ: AUTO button is a toggle only (no per-track presets, keyed by file path, applied on track start): declined, see README. Preset load/save is via .feq files.
- [x] PR into Columns UI to support colors override
- [x] Check compatibility with Columns UI
- [x] UX polishing/check againts Winamp features
  - [x] Drag & drop. Winamp:
     - Main window: the drop replaces the playlist and plays; Shift adds instead.
     - Playlist: dropped files go in at the drop row.
     - Drops from fb2k's own panels (Album List etc.) are accepted.
     Use foobar's default drag'n'drop logic, read foobar's flags
  - [x] Right-click menus per control
      - Song title: current track menu from foobar
      - Time display (and shade time): Time elapsed / Time remaining (radio)
      - Visualizer (and shade vis): leave current menu (vis radio)
      - Prev / Play / Pause / Stop / Next (and shade buttons) - Each button's variants
      - Eject: none
      - Seekbar (only while playing something seekable): Jump to time, ±5 s
      - Shuffle/Repeat: use the same as LM
      - EQ / PL buttons: none
  - [x] Shift/Ctrl+click on transport buttons (main and playlist mini buttons):
     - Prev/Next: Shift seeks ±5 s, Ctrl goes to the first/last track.
     - Stop: Shift fades out.
  - [x] Missing keys. Winamp uses this:
     - Shift+Z/B (seek ±5 s), Ctrl+Z/B (first/last track), Shift+V (fade stop), R/S (repeat/shuffle)
     - Shift+L or Insert (folder), Ctrl+L (URL), Shift+X (file), the numpad aliases
     - Ctrl+T (elapsed/remaining), Alt+3 (file info), J (jump to file), Ctrl+J (jump to time; needs a dialog, M)
     Use foobar's hotkeys instead. Add no new hotkeys for features, missing in foobar.
  - [x] Pass hotkeys to focused Default Panel (eg Alt+Enter on selected track doesn't work)
  - [x] Mouse wheel volume text: Winamp shows "Volume: N%" in the song title, also for ↑/↓.
  - [x] Double-click on the song title opens file info
  - [x] Sliders keep the grab offset instead of centring on the cursor (volume, balance, seek, EQ). Shift disables the balance and EQ 0 dB snap.
  - [x] EQ:
      - Clicking the +12/0/−12 labels sets all bands.
      - One drag can sweep across several sliders.
  - [x] Shaded playlist: the wheel and ↑/↓ should change track; now they scroll the hidden list.
  - [x] Playlist click on one item of a multi-selection should reduce the selection to it on mouse-up.
  - [x] Clutterbar: The song title shows the button's action while it is held.
  - [x] kbps of 1000 or more and tracks of 100 minutes or more (Winamp's "14H" and the hundreds digit); we clamp them now.
  - [x] Time:
      - Elapsed/remaining items in the menu.
      - An "Autoscroll songname" toggle.
  - [x] Random skin option
  - [x] Reload skin button
  - [x] Visualizer: clicking should cycle modes only while playing.
  - [x] Playlist: Bigger/smaller font.
- [x] After installing, the license is accepted twice
- [x] Support Easter egg main window header
- [x] Readme
- [x] Credits: miniz, foobar2000 SDK; show in README / About.
- [x] Elements menu: any Default UI element in a Winamp generic window (gen.bmp frame, pledit.bmp fallback)
- [x] Add support for cover art (Album Art Viewer via the Elements menu)
- [x] Use foobar's playlist view inside Winamp's playlist (playlist menu switch "Use foobar's Playlist View", also Elements > Playlist View)
- [x] Options from Winamp's "Classic Skin Options" prefs tab, for the Winamp Skins page:
  - [x] Dim window titlebars when not in focus (Options page)
  - [x] Dock skinned windows at N pixels (Options page; Shift inverts while dragging)
  - [x] Enable smooth window resizing for resizeable skinned windows (playlist, Options page)
  - [x] Display tooltips in Winamp's windows (Options page)
  - [x] Use skinned mouse cursors (see *.cur item)
  - [x] Display playlist position in the song scroller (via Options > Title formatting: main title, playlist entry, playlist shade title)
  - [x] Always show Winamp "Clutterbar" in main window (Options page)
  - [x] Use doublesize setting on equalizer as well as main window (Options page)
  - [x] Use skinned font for main window title display (+ alternative font style when 'Double size' is enabled)
  - [x] Oldschool playlist button behavior (Options page; default is Winamp's click-to-open)
- [x] Winamp logo (lower right of the main window, Winamp opens About): opens Preferences -> Display -> Winamp Skins.
- [x] Shuffle/repeat: buttons open menus of fb2k playback orders (None/Random/Shuffle tracks/albums/folders; None/Repeat playlist/track); lit when such an order is active.
- [x] Tooltips on controls (main, EQ, playlist windows), like Winamp; unimplemented features say "(doesn't work)".
- [x] Dragging the song title (marquee) scrolls the text by hand, like Winamp.
- [x] Main window title bar shows wrong active/inactive colours when focus changes.
- [x] Skin cursors (*.cur) are ignored.
- [x] Visualizer matches Winamp's classic analyser/scope (verified against recordings); Winamp vis options on the Preferences > Display > Winamp Skins > Classic > Visualization page (mode, analyzer style, thin/thick bands, peaks, scope style, refresh rate, falloffs).
- [x] Playlist switching: Playlists submenu in the context menu (sets fb2k's active playlist).
- [x] Equalizer window (drives fb2k's built-in Equalizer: 10 Winamp bands + preamp mapped onto its 18 bands, synced both ways; .feq preset load/save) and playlist editor (active fb2k playlist).
- [x] Balance via own DSP ("Winamp Skins balance"), auto-inserted last in the chain on first off-centre use. Lags by the output buffer length.
- [x] Preferences page (Display > Winamp Skins): skin list with preview, folder actions; Options subpage (balance DSP / centre snap, dim titlebars).
- [x] Skins folder `<profile>\winamp-skins`, listed in the context menu (Skins submenu).
- [x] ~~Embed a default skin~~ — decided: ship no skin (Winamp base skin isn't redistributable); the no-skin placeholder stays.
- [x] 8. Window: region.txt shape, double size, always on top, windowshade, minimize/close, edge snapping
- [x] 7. Visualizer (spectrum/oscilloscope, viscolor)
- [x] 6. Time digits (click: elapsed/remaining, blink on pause), scrolling title, slider feedback text, kbps/kHz
- [x] 5. Playback wiring: play/playlist callbacks, transport, shuffle/repeat -> playback order, eject -> Open
- [x] 4. Interaction: button press states, seek/volume/balance sliders, window drag, keys (z x c v b l, arrows, wheel)
- [x] 3. Static rendering of the main window
- [x] 2. Skin choice (skins folder via context menu / Preferences, persisted path)
- [x] 1. Skin loader (.wsz/.zip/folder, BMP decode, viscolor/pledit/region parsing)
