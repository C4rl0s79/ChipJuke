# Changelog

Format: [Keep a Changelog](https://keepachangelog.com/). Versioning: [Semantic Versioning](https://semver.org/).
Pre-release suffixes (`-rc1`) are stored in `VGMPLAY_VERSION_SUFFIX` in `CMakeLists.txt`.

## [Unreleased]

## [1.5.2] - 2026-12-28

### Added
- **WAV & MIDI export (single track & batch folder)** in context menus (`Playlist`, `Folders`, and `Folder Tracks`):
  - **Export to WAV**: offline 16-bit 44.1 kHz stereo PCM rendering using active chip cores, loop count, and 10 Hz DC blocker.
  - **Export to MIDI (`.mid`, SMF Type 1)**: converts `chipstate::Pattern` melodic notes across VGM/S98/DRO/GYM, GME, tracker modules, SID, and PSF (skipping unsupported/non-melodic channels with a summary notice).
  - **Windows & Android output**: Windows uses native Save File / Select Folder dialogs; Android saves to `Download/ChipJuke/<wav|midi>/<game>/<track>` (with scoped storage fallback).
- **Add track as new playlist**: right-click context menu option for tracks in both active playlists and the Folders browser.

## [1.5.1] - 2026-12-28

### Added
- **Dedicated `Cores` tab in Settings**: per-chip emulation core selectors for all 13 multi-core chips (`YM2151`, `NES APU`, `YM2612`, `YM3812`, `YMF262`, `YM2413`, `Game Boy DMG`, `SN76496`, `AY8910`, `QSound`, `SAA1099`, `RF5C68`, `RF5C164`).
- **Channel oscilloscope DC blocker (~10 Hz)** in `ChannelScopeBuffer`: centers unipolar channels (such as NES DPCM `0..+127`) around zero in Classic, Compact, and Piano Roll scopes and VU meters.

### Fixed
- **NES APU / `volumeModifier` pre-clipping in `libvgm::PlayerA`**: added `-18 dB` internal headroom (`masterVol = 0x2000` + `* 8.0f` compensation) in `VgmDecoder` for `NES APU` and tracks with `songVolGain > 1.5x`, preventing `SampleConv_toS32` from hard-clipping other channels against the `±1.0` rail before the DC blocker removes DPCM DC offset.
- **PC audio distortion from `softLimit()`**: restricted the soft-knee limiter above `0.85` to Android only (`AudioFlinger` / Bluetooth A2DP protection), restoring linear `std::clamp(v, -1.0f, 1.0f)` on PC.

## [1.5.0] - 2026-12-13

### Added
- **Android ARM64 release (`ChipJuke-1.5.0-android-arm64.apk`)**: full SDL3 + OpenGL ES 3 port with touch ergonomics,
  near-screen DPI scaling, native portrait (3-column playlist) and landscape layouts, phone `< 7"` compact mode
  (tap-to-cycle visualizer), separate per-orientation font scale settings, edge-to-edge Android 15 safe insets,
  enlarged touch `[M]` / `[S]` buttons + long-press Solo in Piano Roll, and background `.zip` archive installer.
- **In-app GitHub Releases updater (Windows & Android)**: one-click update button in Settings (`Aktualizuj (GitHub)` /
  `Aktualizuj APK`) that checks `releases/latest`, downloads the new package, and installs it while preserving all
  user settings (persistent Android release signing + `ApkFileProvider` for Xiaomi HyperOS compatibility; WinHTTP +
  background PowerShell swap on Windows).
- **Android audio output mode selector**: switch live between `AAudio (Float32)`, `AAudio (PCM 16-bit)`, and
  `OpenSL ES (PCM 16-bit)` in Settings → Audio.
- **Smooth 120 FPS audio-position interpolation**: `audibleFrame` interpolates monotonically between audio callbacks,
  keeping Piano Roll, Tracker notes, and channel oscilloscopes silky-smooth at 120 FPS even with large Bluetooth/AAudio buffers.
- **Quick theme switcher** in Transport, **inline oscilloscopes** on Piano Roll channel cards, and **game cover PNG
  background** behind notes across all themes.

### Changed
- **Nuked OPM (`FCC_NUKE`)** is now the default core for **YM2151**, while channel oscilloscope copies automatically
  stay on the lightweight **MAME** core for zero CPU bottleneck.
- **Audio output polish**: always-on 10 Hz DC blocker (eliminating unipolar DC offsets such as NES DPCM) and
  transparent soft-knee peak limiter above `0.85`.
- **Android performance**: `-O3` NEON optimization, global `-fsigned-char` for ARM64/x86_64 emulator parity,
  `ANDROID_PRIORITY_AUDIO (-16)` engine thread priority, 120 ms audio buffer target, and 120 Hz display refresh rate lock.

### Fixed
- **Bluetooth codec / audio device switching & screen recording**: safe AAudio reroute recovery via temporary Null
  backend (no freezes when switching Bluetooth codecs or recording screen on Android).
- **480 Hz / 240 Hz touch scrolling**: coalesced per-frame touch wheel events with `ConfigInputTrickleEventQueue = false`
  for lag-free scrolling.

## [1.4.0] - 2026-12-10

### Added
- **Piano Roll layout (`F10 -> Layout -> Piano Roll`)**: RetroBeat-style horizontal note lanes with color-coded rounded
  channel cards on the left (channel name + waveform/type subtitle, active/inactive dimming, left-click Mute, right-click
  Solo), vertical white playhead with dimmed past notes, bright upcoming notes, percussion pulse blocks for Noise/DPCM,
  fixed per-track vertical pitch scaling, and **automatic 2-column split** (left/right halves + vertical scroll fallback)
  for multi-channel tracks.
- **Segmented Rainbow LED EQ (`EQ LED`)**: 32-band logarithmic FFT equalizer with rounded pill LED segments and a smooth
  violet-to-green rainbow gradient, selected automatically in Piano Roll layout and also available in Classic and Compact
  layouts via the bottom analyzer switcher (`ui.masterScopeView = "rainbow_eq"`).
- **Separated Folder Track Browser and Playlist**: browse folders and play tracks directly without overwriting curated
  playlists, with right-click context menus to add tracks or folders to the active playlist or create a new playlist,
  plus a quick playlist picker and Clear Playlist button.
- **Live search filter (`Ctrl+F`)** across both the folder track list and active playlist (`Esc` clears).
- **Tabbed Settings dialog (`F10`)**: organized into *All*, *Audio*, *UI* and *Library* tabs, with expanded **LPF
  (`off` / `lo 9.5 kHz` / `high 5.5 kHz`)** and **HPF (`180 Hz`)** output filter controls.
- **Playback resilience**: automatic skipping of unavailable tracks during auto-advance and automatic audio output retry
  if no audio device is available at startup.

## [1.3.0] - 2026-12-08

### Added
- **YM2151 core selector (`MAME` / `Nuked OPM`)** in Settings (`F10`), switching live without restart;
  channel oscilloscope copies automatically stay on the lightweight `MAME` core so `Nuked OPM` plays smoothly
  on the main audio output without CPU underruns.
- **Warm analog output filter (`LPF`)** (`F10 -> Warm filter (analog)` and a dedicated hi-fi `● LPF` LED toggle
  button in the Transport panel): `+4 dB` low-shelf below 180 Hz + `7.5 kHz` 1st-order analog RC low-pass
  (persisted in `settings.json` as `playback.analogFilter`).
- **Master analyzer mode switcher** in the bottom panel (`Scope` / `VU` / `Spectrum` / `Signal`) with
  24/32-band logarithmic FFT spectrum analyzer, horizontal segmented VU meters with dB scale, and Lissajous
  vectorscope with phase correlation and RMS/Peak readouts; selected mode persists in `settings.json` (`ui.masterScopeView`).
- **Compact Transport cockpit**: wrapped track title, transport buttons, track time, metadata summary, and quick
  controls (`● LPF`, `F10`, loop count, `EN/JP`, `F12`) on the left, auto-gain mono/stereo Lissajous vectorscope
  in the center, full-height FFT spectrum analyzer on the right, and a vertical mixer-style volume fader along
  the left edge of the channel oscilloscopes.
- **3-column `INFO GD3` panel** in Compact layout (widened `Info`, slightly narrowed bottom analyzer) and larger,
  full-width playlist selector bar and button grid.

### Fixed
- **YM2151 pattern decoder**: coalesced split `KC` + `KF` register writes (0–1 tick hardware busy-wait gap) via a
  4-tick settle window so pitch vibrato crossing a semitone boundary no longer emits phantom notes on silent or
  sustaining channels.
- **Playlist & folder browser scrolling**: reduced mouse-wheel step from 3 rows to 1 row with floating-point
  target smoothing (`exp(-dt * 10)`).
- **Font-independent Compact panel geometry**: changing `Font: Playlist` or other panel font scales no longer
  resizes the top bar or shifts playlist column dividers.

## [1.2.0] - 2026-12-07

### Added
- **PlayStation 1 PSF / MINIPSF + PSFLIB** playback via bundled `libupse` (GPL-2.0):
  24-channel Sony SPU audio, per-channel mute/solo, seeking, 44.1 kHz per-voice oscilloscopes,
  and tracker pattern view with notes, volume, and `===` (`NoteOff`), plus safe `_lib` / `_libN` resolution.
- **Switchable Compact layout** (`F10 -> Layout`):
  full-width tracker with 2-row channel oscilloscopes, auto-expanding tracker columns to fill available width,
  expanded top bar (≥ 8 visible playlist rows, larger Transport buttons, enlarged track title and 8 px seek bar),
  and 2-column `INFO GD3` panel.
- **Quick folder browser** beside the playlist (`1/3` folders, `2/3` playlist) in Compact layout:
  configurable Library root folder (`F10` or `...`), one-click folder loading and immediate playback,
  separate playlists for `.m3u`, `.m3u8`, `.mo3` and subfolders (`F10 -> Folder click`), and automatic deduplication.
- **Per-panel font size settings** (`F10 -> Font: Transport / Playlist / Pattern / Info`, `Auto` or `50%–200%`).
- **Smooth sub-pixel scrolling** for the playlist and folder browser.

### Fixed
- **Dear ImGui 1.93 DPI scaling**: fixed Compact panel fonts shrinking on 150% DPI displays (`FontSizeBase * scale`)
  and eliminated `Missing PopFont()` / `Calling PopFont() too many times!` errors.
- **PS1 SPU channel oscilloscopes**: stepped `upse_ps1_spu_render` in 1-sample (`<= 768` cycle) chunks to eliminate
  blocky/square waveform artifacts after `upse_ps1_counter_sleep`.
- **Library folder scanner**: synced default `ScanOptions::extensions` with `format::supportedExtensions()` (now scans
  PSF, MINIPSF, SID, S98, DRO, GYM, MOD/XM/S3M/IT/MO3, etc.) and fixed `FindFirstFileExW` double-backslash failure
  when scanning drive roots (e.g. `D:\`).
- **M3U import**: `M3U wej.` / `Ctrl+I` now appends deduplicated tracks to the active playlist instead of creating a new playlist.

## [1.1.0] - 2026-12-02

### Added
- **Tracker modules** via libopenmpt 0.8.7 (MOD, XM, S3M, IT, MPTM and ~40 other formats, also `.gz`):
  per-channel mute/solo, Amiga filter, pattern view with notes, instruments, volume, effects and `===`.
- **S98, DRO and GYM/GYMX** through the bundled libvgm players, with own pre-validation (S98 varint overflow,
  device table bounds, truncated DRO data, GYMX decompressed-size limit) and FM/OPL/PSG pattern notes.
- **Commodore 64 SID** (PSID/RSID v1–v4, up to 3 SID chips) via libsidplayfp 3.1.2 + libresidfp 1.3.0:
  4 channels per chip (3 voices + Digi), mute/solo, seeking, channel scopes, pattern notes and waveforms.

### Fixed
- VGM/S98/DRO/GYM: muted channels started playing again after seeking.
- SID (code review of PR #6): *fade out* now ends the track instead of playing silence (also with endless looping);
  muting voice 3 no longer changes OSC3/ENV3 as read by the tune (a shadow reSIDfp chip answers those reads), so
  solo and channel scopes match normal playback; muting Digi no longer blocks the tune's own volume changes
  (only fast `$D418` sample writes are held); seeking fast-forwards with `clockDigital()` (no filter or resampler)
  up to ~46 ms before the target (120 s: 4.8 s -> 2.1 s), seeking forward continues from the current position
  without resetting the C64, and channel-scope copies catch up in 1 s steps (`IDecoder::maxSyncSeekFrames()`)
  instead of blocking the engine thread for seconds per copy.
- Tracker modules: with endless looping, seeking past the end of a module without an explicit loop now wraps
  to the matching position instead of the end.
- S98 v2: the device table is limited to 16 entries, as in v3.

## [1.0.0] - 2026-11-30

### Added
- **Game_Music_Emu (`libgme`) support** for 8 console and computer music formats:
  **NSF**, **NSFE** (NES / Famicom), **SPC** (Super Nintendo / Super Famicom), **GBS** (Game Boy),
  **HES** (PC Engine / TurboGrafx-16), **AY** (ZX Spectrum / Amstrad CPC), **KSS** (MSX / Sega Master System / Game Gear),
  and **SAP** (Atari XL/XE), including `.gz`-compressed variants, per-channel oscilloscopes, mute/solo, and automatic
  multi-track expansion in playlists (`path#track` in M3U/JSON).
- **Tracker pattern note, instrument, volume, and `NoteOff` (`===`) decoding for all 8 GME formats**:
  - **NSF / NSFE**: 2A03 APU (Pulse 1/2, Triangle, Noise, DPCM) plus expansion chips **VRC6**, **Namco 163** (1–8 channels),
    **Sunsoft 5B** (FME-7), **FDS**, **MMC5**, and **VRC7** (6× FM).
  - **SPC**: 8× Sony S-DSP voices (14-bit pitch → relative note, `SRCN` sample index as instrument, ADSR envelope + L/R volume,
    `KON`/`KOFF`, and pitch modulation).
  - **GBS**: 4× Game Boy DMG channels (Square 1/2, Wave, Noise).
  - **HES**: 6× HuC6280 channels (5-bit wavetable, DDA PCM, and noise modes).
  - **AY**: 3× AY-3-8910 / YM2149 channels + ZX Spectrum Beeper.
  - **KSS**: Sega Master System SN76489 PSG or MSX AY-3-8910 + Konami SCC wavetable (5 channels).
  - **SAP**: 4× (mono) or 8× (stereo) Atari POKEY channels (8-bit and linked 16-bit dividers, `AUDCTL` clocks, poly/pure tone).
- **VGM register note decoding** for **Game Boy DMG (`0xB3`)**, **HuC6280 (`0xB9`)**, and **Atari POKEY (`0xBB`)**.

### Fixed
- **Smooth 60 Hz pattern scrolling decoupled from row speed**: pattern view now interpolates fractional sub-row positions
  (`rowFractionAtFrame()`) so slow row durations (e.g. `1/10 s`) scroll smoothly at display refresh rate instead of stepping
  at 10 FPS.
- **Playlist mouse wheel scrolling**: fixed an issue where `revealSel = true` was set on every frame while playing, snapping
  the playlist scroll back to the active track and blocking mouse wheel scrolling.

## [1.0.0-rc3] - 2026-11-25

### Added
- Note decoding for **Konami SCC (K051649 / K052539)**: 5 wavetable channels, pitch from the period, waveform as the
  instrument, shared channel 4/5 waveform. MSX music (Metal Gear 2, Space Manbow) showed `b/d` for SCC channels.
- Note decoding for **Y8950 (MSX-AUDIO)**: FM and rhythm as YM3526, plus the ADPCM channel (start/stop, relative pitch
  from delta-N, sample end).
- Note decoding for **QSound** (CPS2): 16 PCM voices, key-on on a 0 -> non-zero frequency or the key-on register,
  bank, volume, sample end; the 3 ADPCM channels stay without notes.
- `tools/libscan/libscan.py`: scans a VGM library and lists which chips and special modes (OPL rhythm, OPL3 4-op,
  YM2612 DAC / CH3 special, ADPCM, ...) each game uses, with example tracks for testing.
- **OPL4 (YMF278B, Moonsound)**: the external sample ROM `yrw801.rom` is loaded from the folder of `ChipJuke.exe` or
  of the track (not included - Yamaha copyright). Without it the Info panel warns that ROM instruments may be silent;
  previously the ROM could not be loaded at all.
- `vgmrender --core CHIP=FCC` (e.g. `--core YM2612=NUKE`) renders with a chosen emulation core, for A/B comparisons;
  `--list-cores` now prints chip names.

### Fixed
- **NES FDS** channel showed no notes in files that never write `$4023` (e.g. Zelda no Densetsu FDS); the decoder now
  starts with the FDS sound I/O enabled, as libvgm does on reset.
- **YMF262 (OPL3) 4-operator mode**: per-channel oscilloscopes and mute/solo did not match the notes. The note sits on
  the first channel of a 4-op pair, but the emulator outputs the pair through the second one; the second channel now
  follows the first channel's mute state (Dark Seraphim).
- GD3 line breaks and tabs (multi-line "Notes" on vgmrips, e.g. Out Run) no longer trigger the
  "control characters removed from tags" warning; they are still shown as spaces.

## [1.0.0-rc2] - 2026-11-24

### Added
- Note decoding for **YM2608 (OPNA)** and **YM2610 / YM2610B (OPNB)**: FM channels (incl. CH3 special mode and the
  YM2608 prescaler), SSG (AY-compatible), YM2608 rhythm, ADPCM-A and ADPCM-B. PC-9801 and Neo Geo music now shows
  notes in the pattern (reported with Brandish 3 for PC-9801, which previously showed only `...`).

### Verified
- Note pitch matches the libvgm output for YM2608, YM2610, YM2203 and YM2612 (FFT, ratio 0.9999-1.0002).
- No change in decoded notes for YM2612 and YM2203 files.

## [1.0.0-rc1] - 2026-11-24

First release candidate. Distribution: portable ZIP only (Windows 10 22H2+, x64, single `ChipJuke.exe`).

### Added
- Playback of VGM and VGZ (libvgm): loops (x2 and 1 s fade-out by default), tunes without a loop end without a fade;
  GD3 tags (English/Japanese), file information panel, L/R oscilloscope.
- Tracker view in a FastTracker 2 layout: per-channel oscilloscopes with ProTracker-style VU meters and a pattern with
  real notes, instruments and volumes decoded from chip registers (SN76489, YM2612 + DAC, YM2151, YM2203, YM2413,
  YM3812/YM3526, YMF262, AY8910, NES APU/FDS, OKIM6295/6258, C140, K054539, K053260, SegaPCM, GA20); YM2203/YM2612
  channel 3 special mode and operator retrigger handled. Per-channel mute/solo.
- Playlists: multiple named playlists, M3U import/export, folder scan in the background, Prev/Next, automatic advance,
  repeat Off/All/One, shuffle, metadata (title, length) filled in after load, session restore.
- Settings (F10): loops, fade, behaviour at end without loop, volume, language, GD3 language, pattern row length,
  audio output device, network paths, button hints. Stored next to the executable (portable) or in `%APPDATA%\ChipJuke`.
- Full gamepad control of the whole application, button hints bar, remappable keyboard and gamepad bindings with
  conflict handling and restore of defaults.
- UI in English and Polish; `--settings-dir`, `--pl`, `--allow-network-paths` and other command-line options.
- Portable ZIP packaging (`tools/package.ps1`), version information in the executable (VERSIONINFO) and a generated
  `vgmplay/version.hpp`, release workflow (`.github/workflows/release.yml`), user guide (`docs/user-guide.pl.md`),
  third-party licence texts (`licenses/`).
- `vgmrender` command-line tool (offline render of VGM to WAV with the same decoder as the player).
- Test corpus of synthetic VGM/VGZ files with a generator (`tools/vgmgen`), golden-audio tests, fuzz targets.

### Security
- Hardening after security reviews of every stage: bounds and limits in the VGM/GD3 parser and loader (C352, DAC streams,
  clocks, EOF offset, GD3), pipes, large playlists, UNC/network paths rejected by default, settings file handling,
  metadata scan performance, bindings and audio device validation.

### Known issues
- Chips without a note decoder show an "n/a" column; audio is unaffected.
- Audio device switching and gamepad hot-plug were not tested automatically on real hardware.
- Licences of some libvgm cores are not declared upstream (see `docs/licensing/libvgm-audit.md`).
  Enabled by decision: NSFPlay-derived NES cores, Maxim SN76489, Gens YM2612/SCD PCM, superctr QSound.

[1.0.0]: https://github.com/C4rl0s79/ChipJuke/releases/tag/v1.0.0
[1.0.0-rc3]: https://github.com/C4rl0s79/ChipJuke/releases/tag/v1.0.0-rc3
[1.0.0-rc2]: https://github.com/C4rl0s79/ChipJuke/releases/tag/v1.0.0-rc2
[1.0.0-rc1]: https://github.com/C4rl0s79/ChipJuke/releases/tag/v1.0.0-rc1
