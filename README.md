# foo_winamp_skins

<img src="https://www.foobar2000.org/foobarlogo.svg" height="50px"> **+**
<img src="https://upload.wikimedia.org/wikipedia/en/4/41/Winamp_media_player_logomark.png" height="50px">

foobar2000 user interface module that renders classic Winamp skins (`.wsz`).

Support for modern skins is on the way (`.wal`).

Requires foobar2000 2.0 or newer (x86 or x64).

Download `foo_winamp_skins-<version>.fb2k-component` from the [releases page](https://github.com/lesha-dev/foo_winamp_skins/releases)
and open it with foobar2000 (or *Preferences → Components → Install...*), then restart foobar2000.
Select *Winamp Skins* in *Preferences → Display → User interface module*.

The component doesn't include any skins. You can download them from:

- [Winamp Skin Museum](https://skins.webamp.org)
- [The Unofficial Winamp Web Site](https://www.mywinamp.com/category/skins/)
- [Winamp Heritage](https://winampheritage.com/skins)
- [Archived copy of the winamp.com site](https://web.archive.org/web/20050106022936/http://www.winamp.com/skins/index.php)
- [A collection of skins in the Internet Archive](https://archive.org/details/winampskins)
- [A collection of modern skins in the Internet Archive](https://archive.org/details/winampskinsmodern)
- [WinCustomize WinAmp Gallery](https://www.wincustomize.com/explore/winamp)

Put them into the skins folder (*Preferences → Display → Winamp Skins*; `<profile>\winamp-skins` by default).


Now you can finally kick a llama's ass in foobar2000!

## Feedback

Bugs, crashes, differences, quirks and feedback are welcome here: https://github.com/lesha-dev/foo_winamp_skins/issues

## Features and differences

- **Winamp's Media Library and AVS.** Their windows show the foobar2000 UI element you choose in *Preferences → Display → Winamp Skins → Modern → Default windows*.
- **Track ratings** (e.g. Bento's stars) are those of the [Playback Statistics](https://www.foobar2000.org/components/view/foo_playcount) component. Without it, tracks show no rating and setting one does nothing.
- **EQ Auto mode.** The AUTO button only switches on and off; no per-track EQ presets are saved or loaded.
- **Crossfading.** foobar2000 has no crossfade between tracks: crossfade buttons stay off and crossfade time sliders don't move.
- **Embedded web pages.** A skin's browser panel shows the page's address as a link that opens in default browser.
- **Video.** foobar2000 plays no video: a skin's Video window is never shown, and its video buttons and options do nothing.
- **Docked toolbars.** Winamp could dock some skin windows to a screen edge as a desktop toolbar; Windows' own window snapping replaced that, so these windows stay ordinary windows.

## Building

See [BUILD.md](BUILD.md).

## License and credits

foo_winamp_skins is MIT licensed, see [LICENSE](LICENSE). Third-party code keeps its own license:

- [foobar2000 SDK](https://www.foobar2000.org/SDK) (incl. pfc) by Peter Pawlowski, BSD-style license: `3rdParty/foobar2000_sdk/sdk-license.txt`.
- [Columns UI SDK](https://github.com/reupen/columns_ui-sdk) by Reupen Shah, 0BSD-style license: `3rdParty/columns_ui-sdk/LICENCE`.
- [miniz](https://github.com/richgel999/miniz) by Rich Geldreich, MIT license: `3rdParty/miniz/LICENSE`.
- [FreeType](https://freetype.org) by David Turner, Robert Wilhelm, Werner Lemberg et al., FreeType License (FTL): `3rdParty/freetype/docs/FTL.TXT`.
- [Basic⁴](https://fontstruct.com/fontstructions/show/1948578) font by Perru, CC BY 3.0: `parts/fonts/basic4-license.txt`
  (converted from OpenType to TrueType outlines, same glyphs).
- Winamp (Nullsoft): its classic and modern skin formats and behaviour served as the reference; no Winamp code or assets are included.

Portions of this software are copyright © 2026 The FreeType Project (https://freetype.org). All rights reserved.

Winamp and foobar2000 are trademarks of their respective owners.
foo_winamp_skins is an independent project and is not affiliated with, sponsored by or endorsed by either.

Winamp skins remain the property of their authors and are not included here.

Project page: https://github.com/lesha-dev/foo_winamp_skins
