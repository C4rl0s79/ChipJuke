<p align="center">
  <img src="docs/images/banner.png" alt="ChipJuke — tracker-style VGM jukebox for Windows" width="100%">
</p>

<p align="center">
  <a href="https://github.com/C4rl0s79/ChipJuke/releases"><img alt="Release" src="https://img.shields.io/github/v/release/C4rl0s79/ChipJuke?include_prereleases&label=release&color=69F0AE&labelColor=12151C"></a>
  <a href="https://github.com/C4rl0s79/ChipJuke/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/C4rl0s79/ChipJuke/actions/workflows/ci.yml/badge.svg"></a>
  <img alt="Platform" src="https://img.shields.io/badge/platform-Windows%2010%2B%20x64%20%7C%20Android%209%2B%20ARM64-4FC3F7?labelColor=12151C">
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/license-GPL--2.0--only-FFB74D?labelColor=12151C"></a>
</p>

<p align="center">
  <b>ChipJuke</b> plays VGM / VGZ, S98, DRO, GYM, Commodore 64 SID, PlayStation 1 PSF / MINIPSF, tracker modules (MOD, XM, S3M, IT, ...) and console / computer chiptune formats (NSF, NSFE, SPC, GBS, HES, AY, KSS, SAP) on Windows and Android and shows what every channel is doing —<br>
  real notes read from the chip registers, an oscilloscope per channel, Piano Roll, mute / solo — playable with keyboard, gamepad or touch.
</p>

<p align="center">
  <a href="#download">Download</a> ·
  <a href="#features">Features</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#building-from-source">Build</a> ·
  <a href="docs/user-guide.pl.md">Instrukcja (PL)</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

---

<p align="center">
  <img src="docs/images/screenshot-tracker.png" alt="ChipJuke playing Streets of Rage 2 (SN76489 + YM2612): per-channel scopes, pattern with notes, GD3 info" width="100%">
  <br><sub><i>Streets of Rage 2 — SN76489 and YM2612: a scope per channel, real notes, mute / solo per column.</i></sub>
</p>

## Why ChipJuke

Most chiptune and VGM players show a tag list and a progress bar. ChipJuke shows the music the way a tracker does
(FastTracker 2 layout): a strip of per-channel oscilloscopes on top and, always under it, a scrolling pattern with the
**notes, instruments and volumes the game actually wrote to the sound chip**. You can mute or solo any channel and hear
the result immediately, and you can do all of it from the couch with a gamepad.

| | |
|---|---|
| 🎹 **Real notes** | Decoded offline from chip register writes in VGM streams and emulated console APU / DSP state (`libgme`) — not guessed from audio. |
| 📈 **Scope per channel** | Each channel is rendered by its own copy of the emulated chip (or isolated voice), so its scope is the real channel sound. |
| 🔇 **Mute / solo** | Per channel and globally, with ProTracker-style VU meters. |
| 🎮 **Gamepad & touch** | Every panel, dialog and the built-in file browser work with a pad on PC and with touch ergonomics (phone & tablet layouts) on Android; bindings are remappable. |
| 📂 **Jukebox** | Named playlists, separated folder browser, `.zip` archive installer, automatic expansion of multi-track files (`path#track`), M3U import/export, background folder scan, repeat / shuffle, session restore. |
| 📦 **Portable & self-updating** | A single portable `ChipJuke.exe` (~9 MB, static vcpkg + CRT) on Windows and a signed `arm64-v8a` APK on Android — both with one-click in-app updates from GitHub Releases that preserve settings. |

## Download

Get **`ChipJuke-1.5.0-win64.zip`** (Windows) or **`ChipJuke-1.5.0-android-arm64.apk`** (Android) from the [Releases](https://github.com/C4rl0s79/ChipJuke/releases) page.

### Windows
1. *(optional)* Verify it in PowerShell: `Get-FileHash ChipJuke-1.5.0-win64.zip -Algorithm SHA256` must match `SHA256SUMS.txt`.
2. Extract the ZIP anywhere (for example `D:\Tools\ChipJuke`).
3. Run `ChipJuke.exe` and drop a `.vgm` / `.vgz` / `.s98` / `.dro` / `.gym` / `.sid` / `.psf` / `.minipsf` / `.mod` / `.xm` / `.s3m` / `.it` / `.nsf` / `.nsfe` / `.spc` / `.gbs` / `.hes` / `.ay` / `.kss` / `.sap` file or a whole folder onto the window.

**Requirements:** Windows 10 22H2 or newer (x64), a Direct3D 11 GPU driver and an audio output. Nothing to install —
no DLLs, no Visual C++ redistributable. To uninstall, delete the folder (and `%APPDATA%\ChipJuke`, if it was created).

### Android
1. Install **`ChipJuke-1.5.0-android-arm64.apk`** on Android 9+ (API 28+, `arm64-v8a`, OpenGL ES 3.0).
2. Grant storage access when prompted so ChipJuke can browse your music library and unpack `.zip` archives.
3. Future updates can be installed directly from **Settings → Update APK** (signed with a persistent release key; all settings and playlists are preserved).

The current version is **1.5.0**. Both Windows (**Settings → Update (GitHub)**) and Android (**Settings → Update APK**) include a built-in updater. Please report problems in
[Issues](https://github.com/C4rl0s79/ChipJuke/issues).

## Features

### Tracker & Piano Roll views
- **Three layouts (`F10 -> Layout`):** **Classic** (FT2-style), **Compact**, and **Piano Roll** (horizontal note lanes with color-coded channel cards, inline per-channel oscilloscopes, automatic 2-column split for multi-channel tracks, and optional game cover PNG background behind notes across all themes).
- Oscilloscope strip (small / large / hidden, F4) with a VU meter per channel; 5-mode master analyzer at the bottom (**Scope**, **VU**, **Spectrum**, **EQ LED**, **Signal**) plus quick theme switcher in Transport.
- Pattern grid and Piano Roll centred on the playing position with smooth 120 FPS audio-position interpolation; row length from 1/120 s to 1/10 s (default 1/20 s, `+` / `-`).
- Columns are wide and scroll horizontally together with the scopes when a chip has many channels.
- Notes are shown FT2-style (`C-4`, `===` for key-off), with instrument and volume columns.

### Chips with note decoding

<p align="center">
  <img src="docs/images/screenshot-opna.png" alt="ChipJuke playing Brandish 3 for PC-9801 on a YM2608 (OPNA)" width="100%">
  <br><sub><i>Brandish 3 (NEC PC-9801) — YM2608 / OPNA, supported since 1.0.0-rc2.</i></sub>
</p>


| Family | Chips |
|---|---|
| PSG / square / wavetable | SN76489, AY8910 (+ ZX Spectrum Beeper), Game Boy DMG, HuC6280 (PC Engine), Atari POKEY, NES APU + FDS + VRC6 + Namco 163 + Sunsoft 5B + MMC5, Konami SCC (K051649) |
| Yamaha FM | YM2612 (incl. DAC), YM2151, YM2203, YM2608 (OPNA), YM2610/B (OPNB), YM2413 / VRC7, YM3812, YM3526, Y8950 (incl. ADPCM), YMF262 |
| PCM / ADPCM | SNES S-DSP (SPC700), SegaPCM, QSound (PCM voices), OKIM6295, OKIM6258, C140, K054539, K053260, GA20, YM2608/YM2610 ADPCM and rhythm |

All 8 `libgme` formats (**NSF**, **NSFE**, **SPC**, **GBS**, **HES**, **AY**, **KSS**, **SAP**) decode notes, instruments, volumes, and `NoteOff` (`===`) across all voices.
For Game Music Emu formats, ChipJuke builds the scrolling pattern in the background by emulating the track ahead of playback. For SPC, displayed notes represent relative sample pitch rather than the sample’s original tuning.
Every other chip supported by libvgm **plays normally**; its columns show `...` instead of notes.
For PCM chips a "note" is relative: the same sample at the same rate shows the same note.

OPL4 (YMF278B, Moonsound) needs the Yamaha sample ROM `yrw801.rom` for its built-in instruments. It is not included;
put your own copy next to `ChipJuke.exe` or next to the track. Without it the Info panel shows a warning and ROM
instruments are silent.

### Playback
- VGM / VGZ, S98, DRO and GYM files (`libvgm`), Commodore 64 **SID** (PSID / RSID v1–v4, up to 3 SID chips, `libsidplayfp`), PlayStation 1 **PSF / MINIPSF + PSFLIB** (`libupse`), tracker modules (**MOD**, **XM**, **S3M**, **IT**, **MPTM** and ~40 more, `libopenmpt`) and console / computer chiptune formats (`libgme`): **NSF**, **NSFE**, **SPC**, **GBS**, **HES**, **AY**, **KSS**, **SAP** (including `.gz`).
- **YM2151 defaults to Nuked OPM** (switchable live to `MAME` in Settings); channel oscilloscope copies automatically stay on lightweight `MAME` so Nuked OPM runs smoothly without CPU underruns.
- Optional **LPF (`off` / `lo 9.5 kHz` / `high 5.5 kHz`)** and **HPF (`180 Hz`)** output filters, plus an always-on 10 Hz DC blocker and transparent soft-knee peak limiter.
- Loops twice by default with a 1 s fade-out; tunes without a loop end cleanly without a fade.
- Switchable **Classic**, **Compact** and **Piano Roll** layouts (`F10 -> Layout`) with per-panel font scaling (stored separately for portrait and landscape on Android), auto 2-column split for multi-channel tracks, and a 5-mode master analyzer (**Scope**, **VU**, **Spectrum**, **EQ LED**, **Signal**).
- Audio through **WASAPI** (Windows) and **AAudio / OpenSL ES** (Android, with selectable `AAudio Float32`, `AAudio PCM 16-bit`, and `OpenSL ES PCM 16-bit`, plus safe Bluetooth codec/device reroute recovery).
- GD3 and GME tags in English or Japanese (F3); UI in English or Polish (F2).

### Android & touch
- Near-screen DPI scaling, Android 15 edge-to-edge safe insets (avoids status/navigation bars and display cutouts), and 120 Hz display refresh rate support.
- Adaptive layouts: 3-column playlist in portrait, `< 7"` phone compact mode (taller top bar with tap-to-cycle `Scope -> Spectrum -> EQ LED` visualizer), and separate portrait/landscape font scale settings.
- Touch-first controls: enlarged `[M]` / `[S]` buttons, long-press Solo on Piano Roll cards, coalesced high-rate (240/480 Hz) touch scrolling, and background `.zip` archive extraction into the music library.

### Playlists and files
- **Separated Folder Track Browser and Playlist**: browse folders and play individual tracks directly without overwriting your curated playlists; right-click any folder or track to add it to the active playlist (or create a new playlist from a folder).
- Live **filter (`Ctrl+F`)** across both the folder track list and the active playlist.
- Several named playlists with quick picker, clear playlist, M3U / M3U8 import and export, drag & drop of files and folders, and automatic skipping of unavailable files during auto-advance.
- Multi-track chiptune files (**NSF**, **NSFE**, **GBS**, **HES**, **AY**, **KSS**, **SAP**, **SID**, modules) automatically expand into individual subtrack entries (`path#track` in M3U and playlist JSON).
- Folders are scanned in the background; titles and lengths fill in as files are read.
- Built-in file browser for the gamepad: drives, recent folders, multi-select, "add this folder", library root folder selection, M3U export without typing.
- Settings, playlists and the last tune / position are restored on the next start.

### Robustness
- The loader validates every file before libvgm or libgme sees it (header offsets, data-block budgets, DAC streams, chip clocks, GME format headers).
- 11 libFuzzer targets (VGM header, command stream, GD3, gzip, decoder, pattern, settings, playlists, M3U, cache, GME loader/decoder/pattern) with
  regression corpora; 540+ unit and integration tests.
- Network paths (`\\server\share`) are off by default because opening one can send your Windows credentials to that
  server; mapped network drives and links to shares are blocked in the file browser as well.

## Controls

Everything below can be remapped in **Settings (F10) → Bindings**.

<details open>
<summary><b>Gamepad</b> (Xbox layout — SDL maps other pads to it; works only while the window has focus)</summary>

| Control | Action |
|---|---|
| D-pad / left stick | Navigate (with auto-repeat) |
| A / B | Confirm / back |
| X | Solo (pattern) · remove entry (playlist) · add this folder (file browser) |
| Y | Menu · mark entry (file browser) |
| Start | Play / pause |
| LB / RB | Previous / next panel |
| LT / RT or L3 / R3 | Previous / next tune |
| Right stick up / down | Page up / down |
| Select | Oscilloscope strip height |

</details>

<details>
<summary><b>Keyboard and mouse</b></summary>

| Key | Action |
|---|---|
| Space | Play / pause |
| Esc | Stop · close a message · go back |
| P / N | Previous / next tune |
| Tab / Shift+Tab | Next / previous panel (Transport, Pattern, Playlist, Info) |
| ← / → (Transport) | Seek −5 / +5 s |
| `+` / `-` | Shorter / longer pattern row |
| M or Enter, S (Pattern) | Mute / solo the selected channel |
| 1…9, 0 / Shift+1…0 | Mute / solo channels 1–10 |
| U / C / R (Pattern) | Unmute all / clear solo / reset both |
| ↑ ↓, Enter, Delete (Playlist) | Select, play, remove; Ctrl+↑/↓ moves; ← / → switches playlist |
| Ctrl+O / Ctrl+Shift+O | Add files / add folder |
| Ctrl+F | Filter tracks in folder view and active playlist (`Esc` clears) |
| Ctrl+I / Ctrl+E | Import / export M3U |
| F2 / F3 | UI language / GD3 language |
| F4 | Oscilloscope strip small / large / hidden |
| F6 / F7 | Repeat Off·All·One / shuffle |
| F8 / F9 / Shift+Delete | New / rename / delete playlist |
| F10 / F12 | Settings / diagnostics |

Mouse: click the position bar to seek, drag the volume bar, Shift+wheel scrolls channel columns, double-click plays an
entry, right click opens the entry menu, drop files or folders onto the window.

</details>

## Command line

```
ChipJuke.exe [options] [file.vgm | file.vgz | file.nsf | file.spc | ... | folder ...]
```

Arguments are added to the active playlist and played; without arguments the last session is restored (paused).

| Option | Meaning |
|---|---|
| `--pl` | Start with the Polish interface |
| `--settings-dir=<folder>` | Keep settings, playlists and cache in this folder |
| `--allow-network-paths` | Allow `\\server\share\...` paths (off by default) |
| `--no-autoplay` | Load without starting playback |
| `--null-audio` | No sound output (tests, CI) |
| `--diag` | Start with the diagnostics overlay (F12) |
| `--row-ticks=N` | Pattern row length in 44 100 Hz ticks (735 = 1/60 s) |
| `--scopes-large` / `--scopes-hidden` | Initial oscilloscope strip height |

### Where settings live

`settings.json`, `playlists.json` and `library-cache.json` are stored **next to `ChipJuke.exe`** when that folder is
writable (portable mode). Otherwise — for example under `C:\Program Files` — they go to `%APPDATA%\ChipJuke`.
Settings from the pre-release working name (`%APPDATA%\vgmplay`) are moved there automatically.

<details>
<summary><b>Network paths in detail</b></summary>

- UNC paths are rejected in playlists, M3U files and the session unless enabled in Settings or with
  `--allow-network-paths`. Turning the setting on asks for confirmation and takes effect immediately.
- In the file browser, drives mapped to a share (`net use Z: \\server\share`) are greyed out and cannot be entered;
  symbolic links and junctions are checked component by component without ever opening the share.
- Files and folders added from the command line, drag & drop or the browser go through the same check in the
  background worker, so mapped network drives are refused there too.
- M3U export from the built-in browser never overwrites: a taken name becomes `Name (2).m3u8`. In the Windows save
  dialog a confirmed "Replace" overwrites the file atomically.

</details>

## Building from source

Requirements: Visual Studio 2022 or Build Tools (MSVC x64, CMake, Ninja), Git and
[vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```powershell
git clone --recurse-submodules https://github.com/C4rl0s79/ChipJuke
cd ChipJuke
powershell -NoProfile -ExecutionPolicy Bypass -File tools\dev-build.ps1   # configure + build + tests (Release)
powershell -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1     # clean build + tests + portable ZIP
```

- Dependencies (SDL3, Dear ImGui, miniaudio, zlib, nlohmann-json) come from vcpkg in manifest mode, triplet
  `x64-windows-static`, pinned by `builtin-baseline`; `libvgm` and `Game_Music_Emu` (`libgme`) are git submodules built as static libraries.
- The version has one source: `project(VERSION)` and `VGMPLAY_VERSION_SUFFIX` in `CMakeLists.txt`.
- `package.ps1` checks the result (no debug files, only system DLL dependencies) and writes a deterministic ZIP plus
  `SHA256SUMS.txt`. Pushing a `v*` tag runs [`release.yml`](.github/workflows/release.yml), which builds, tests and drafts a release.
- Android (`arm64-v8a`, OpenGL ES 3.0) is built with Gradle + Android NDK 27 + vcpkg (`arm64-android`) via [`android.yml`](.github/workflows/android.yml).
- Fuzzing: [docs/testing/fuzzing.md](docs/testing/fuzzing.md) · manual release checklist:
  [docs/testing/release-checklist.md](docs/testing/release-checklist.md).
- Internal names in the code (`vgmplay::`, CMake targets) predate the ChipJuke name and are kept on purpose.

## Credits and licensing

ChipJuke is free software under **GPL-2.0-only** ([LICENSE](LICENSE)). Every release ZIP contains `SOURCE.txt` with the
exact commit it was built from.

- **[libvgm](https://github.com/ValleyBell/libvgm)** by Valley Bell — chip emulation and VGM playback, built statically
  into `ChipJuke.exe`. ChipJuke is an independent project and is not affiliated with libvgm or the VGMPlay player.
  Some libvgm cores carry their own licences and libvgm has no licence file upstream; see
  [docs/licensing/libvgm-audit.md](docs/licensing/libvgm-audit.md).
- **[Game_Music_Emu (`libgme`)](https://github.com/libgme/game-music-emu)** by Shay Green, Michael Pyne and contributors
  (LGPL-2.1-or-later, plus Mitsutaka Okazaki's `emu2413` under MIT; used under GPL-2.0-only compatibility, LGPL 2.1 §3) —
  emulation and playback of NSF, NSFE, SPC, GBS, HES, AY, KSS and SAP formats, built statically into `ChipJuke.exe`.
- **[libsidplayfp](https://github.com/libsidplayfp/libsidplayfp)** and **[libresidfp](https://github.com/libsidplayfp/libresidfp)**
  (GPL-2.0-or-later) — Commodore 64 and SID chip emulation.
- **[libupse](https://github.com/nenolod/upse)** (GPL-2.0-only) — PlayStation 1 PSF / MINIPSF emulation.
- **[libopenmpt](https://lib.openmpt.org)** (BSD-3-Clause) with mpg123 (LGPL-2.1), libogg and libvorbis (BSD-3-Clause) —
  tracker module playback.
- [SDL3](https://libsdl.org), [Dear ImGui](https://github.com/ocornut/imgui), [miniaudio](https://miniaud.io),
  [zlib](https://zlib.net), [nlohmann/json](https://github.com/nlohmann/json), and the
  [BIZ UD Gothic](https://github.com/googlefonts/morisawa-biz-ud-gothic) font (SIL OFL 1.1).
  Full notices: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and `licenses/`.
- Brand and logo: [docs/brand/brand-guidelines.md](docs/brand/brand-guidelines.md).

VGM files are not included (the `samples\` folder holds short synthetic test files made by the project's generator).
Find rips at [vgmrips.net](https://vgmrips.net).
