# foo_winamp_skins

<img src="https://www.foobar2000.org/foobarlogo.svg" height="50px"> **+**
<img src="https://upload.wikimedia.org/wikipedia/en/4/41/Winamp_media_player_logomark.png" height="50px">

foobar2000 user interface module that renders classic Winamp 2.x skins (`.wsz`).

Requires foobar2000 2.0 or newer (x86 or x64).

Download `foo_winamp_skins-<version>.fb2k-component` from the [releases page](https://github.com/lesha-dev/foo_winamp_skins/releases)
and open it with foobar2000 (or *Preferences → Components → Install...*), then restart foobar2000.
Select *Winamp Skins* in *Preferences → Display → User interface module*.

You can download skins from the [Winamp Skin Museum](https://skins.webamp.org).
Put them into the skins folder (*Preferences → Display → Winamp Skins*; `<profile>\winamp-skins` by default).

Now you can finally kick a llama's ass in foobar2000!

## Command line

- `foobar2000.exe "/winamp_skin:<path>"` selects a skin (`.wal` or a folder with `skin.xml` for Winamp Modern
  Skins, else Winamp Skins); also works with foobar2000 already running.
- `foobar2000.exe /winamp_skin_clock:12:00` (`HH:MM[:SS[.mmm]]`) makes modern skins show that time of day (until foobar2000 exits).
  Used by the skin tests.
- `foobar2000.exe /winamp_skin_prefs:about` opens Preferences on the modern skin's *Current skin* page.

## Not supported by decision

- **EQ Auto mode.** The AUTO button only switches on and off; no per-track EQ presets are saved or loaded.
- **Crossfading.** foobar2000 has no crossfade between tracks: crossfade buttons stay off and crossfade time sliders don't move.
- **Embedded web pages.** A skin's browser panel shows the page's address as a link that opens in your default browser.
- **Video.** foobar2000 plays no video: a skin's Video window is never shown, and its video buttons and options do nothing.
- **Winamp's Media Library and AVS.** Their windows show the foobar2000 UI element you choose in *Preferences → Display → Winamp Skins → Modern → Default windows*.

## Building

See [BUILD.md](BUILD.md).

## License

MIT, see [LICENSE](LICENSE). Third-party code keeps its own license:

| Component | License | Notes |
|---|---|---|
| foobar2000 SDK (incl. pfc) | BSD-style, see `3rdParty/foobar2000_sdk/sdk-license.txt` | linked statically |
| miniz | MIT, see `3rdParty/miniz/LICENSE` | compiled in; its notice must ship with binaries |
| Columns UI SDK | 0BSD-style, see `3rdParty/columns_ui-sdk/LICENCE` | compiled in |
| FreeType | FreeType License (FTL), see `3rdParty/freetype/docs/FTL.TXT` | compiled in; its notice ships with binaries |
| Basic⁴ font by Perru | CC BY 3.0, see `parts/fonts/basic4-license.txt` | converted from OpenType to TrueType outlines (same glyphs); ships in `foo_winamp_skins-parts.zip` with its license and readme |

Portions of this software are copyright © 2026 The FreeType Project (https://freetype.org). All rights reserved.

Winamp and foobar2000 are trademarks of their respective owners.

foo_winamp_skins is an independent project and is not affiliated with, sponsored by or endorsed by either.

Winamp skins remain the property of their authors and are not included here.

## Credits

- [miniz](https://github.com/richgel999/miniz) by Rich Geldreich: .wsz archive reading.
- [foobar2000 SDK](https://www.foobar2000.org/SDK) by Peter Pawlowski.
- [Columns UI SDK](https://github.com/reupen/columns_ui-sdk) by Reupen Shah: hosting Columns UI panels.
- [FreeType](https://freetype.org) by David Turner, Robert Wilhelm, Werner Lemberg et al.: drawing skin TrueType fonts as Winamp does.
- [Basic⁴](https://fontstruct.com/fontstructions/show/1948578) by Perru (CC BY 3.0): the small font modern skins get when they don't bring Winamp's own.
- Winamp (Nullsoft): its classic skin format and behaviour served as the reference; no Winamp code or assets are included.

Project page: https://github.com/lesha-dev/foo_winamp_skins
