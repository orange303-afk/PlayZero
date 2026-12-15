# PlayZero 0.1.0

It's just a player. It opens an audio file and plays it. Once or on repeat. You press Esc, and it closes. No playlists, no cloud services, no plugins, no skins. It uses 25 MB of RAM and less than 0.1% CPU.

It's just a player.

<img width="649" height="176" alt="image" src="https://github.com/user-attachments/assets/822193c3-215b-456a-94af-49088eba7a1c" />

The Windows build is native C++20: **Win32 + Direct2D/DirectWrite + DirectComposition**, audio through **WASAPI shared mode**, decoding through **FFmpeg** (LGPL shared build). JUCE is not used.

The macOS build is native **AppKit / QuartzCore + CoreAudio AudioUnit + FFmpeg**, also without JUCE. The app and all required FFmpeg libraries are packaged into a self-contained `PlayZero.app` bundle.

## What works (Windows)

- Open a file from Explorer or the command line; playback starts automatically. Unicode paths and paths with spaces are supported.
- Single-instance app: launching it again with another file switches the track in the already open window.
- Drag and drop a file onto the window.
- Play / Pause / Loop, seeking, and volume:
  - click and drag on the seek bar;
  - click and drag on the volume column, or use the mouse wheel over it (5% steps) and over the seek bar (5-second steps);
  - `←` / `→` seek by 5 seconds, `↑` / `↓` change volume by 5%, `Space` toggles play/pause.
- Smooth play/pause/seek/loop transitions: a short 8 ms fade with no clicks.
- Displays `Artist - Title` from tags; if tags are missing, shows the filename with extension. Clicking the caption toggles between the two modes when both are available. Caption width is capped at 300 DIP: long titles are truncated with an ellipsis, leaving free space on the right for dragging the window.
- Translucent blue/lilac visualizer ribbons driven by the live audio spectrum (FFT): bass on the left, treble on the right. The spectrum is smoothed across frequency and ribbon edges are built from smooth Bezier curves, so there are no horizontal kinks. Ribbon shape and amplitude depend on the track's frequencies and volume; they decay on pause and at zero volume.
- Double-click the title bar to collapse the player into a compact 519 × 44 DIP strip with only a play/pause button, time, and seek bar. Double-click the collapsed player to expand it back.
- While dragging, the window snaps magnetically to the current monitor's work-area edges when it comes within 10 physical pixels of an edge (top, bottom, left, or right).
- Track time (current and total) is vertically centered on the seek bar in both full and compact modes.
- Play/pause/loop buttons highlight on hover; the active state (playing/paused/loop) uses the accent color.
- Right-click context menu:
  - **Always on top** — keeps the player above other windows; persisted.
  - **Show only in system tray** — replaces the taskbar button with a notification-area icon. The window itself stays visible.
  - **Focus on loading** — checked: opening a file moves focus to the player window, including an already running instance. Unchecked: focus stays on the window the file was opened from. Persisted.
  - **Scale** — UI scale submenu: `50%`, `75%`, `100%`, `125%`, `150%`, `200%`. Scales the window, all UI elements, the compact strip, and About; persisted.
  - **Make default player** — opens the Windows Default Apps page for PlayZero.
  - **File association** — format picker with checkboxes, `Select all`, `Deselect all`, `OK`, `Cancel`.
  - **About** — translucent frosted window with author, links, and support; opens centered over the player.
- `Esc` closes the player. The next launch restores window position, scale, volume, loop, always on top, focus on loading, and tray mode.
- Per-user installer (no administrator rights), Start Menu shortcut, entry in Installed Apps, and uninstaller.

## Interface

The window size and layout follow the Figma `PlayZero` sketch (519 × 141 DIP):

- top: track title (up to 300 DIP, with ellipsis), free drag area, and close button `×`;
- left: Play, Pause, and Loop icons;
- right: narrow volume scale made of 8 equal thin ticks, aligned to the right edge;
- bottom: current time, seek bar with a round thumb, and duration;
- center: visualization waves.

The window background is desktop blur with a translucent tint. If DirectComposition is unavailable, it falls back to a regular Direct2D HWND render target. About opens centered over the player with the same background blur and translucent tint; `Esc` closes only About.

## Installation and run (Windows)

Ready archive: `dist\PlayZero-0.1.0-win64.zip` (or the `dist\PlayZero` folder).

1. Extract the archive to any folder.
2. Run `Install.cmd` (or `powershell -ExecutionPolicy Bypass -File install.ps1`).
   - The app is copied to `%LOCALAPPDATA%\Programs\PlayZero`.
   - A Start Menu shortcut is created.
   - Capabilities for 57 supported extensions are registered under HKCU (no administrator rights). Associated files get the `playzero-file.ico` icon (embedded resource 102): a white document with the triple Play mark.
3. To make PlayZero the default player: right-click the window → **Make default player** and select PlayZero in Windows. Or right-click → **File association**, select formats, `OK`, then **Make default player**.

You can also run `build\Release\PlayZero.exe` without installing it (the FFmpeg DLLs must sit next to it). To clean test registry entries: `PlayZero.exe --unregister`.

## macOS build

Native build for Apple Silicon (arm64, macOS 27.2+): **AppKit / QuartzCore + CoreAudio AudioUnit + FFmpeg**, no JUCE. The app and all FFmpeg libraries are bundled inside `PlayZero.app`.

What works in the macOS build:

- open a file from Finder, drop a file onto the window, single-instance app (a second launch switches tracks);
- playback of WAV, MP3, FLAC, OGG Vorbis, Opus, M4A/AAC, WavPack, and other FFmpeg formats through CoreAudio; smooth fades, seek, loop;
- frosted glass (`NSVisualEffectView`), the same live FFT/volume visualizer ribbons, thin volume ticks, and time vertically aligned to the seek bar;
- compact 519 × 44 DIP mode by double-clicking the title bar, and back by double-clicking the strip;
- magnetic snapping to the visible screen edges (10 points), persisted window position;
- context menu: **Always on top**, **Focus on loading**, **Scale** (`50%`–`200%`), **Open File…**, **About** (translucent overlay over the player);
- `Esc` closes the player; `Space`, `←`/`→`, `↑`/`↓` work like on Windows;
- file types (57 extensions) are declared in `Info.plist`, so PlayZero appears in Finder → Open With. To choose the default app, use Finder → Get Info → Open With → PlayZero → Change All. The first macOS build does not include the separate association dialog or tray-only mode.

Ready macOS archive: `dist/PlayZero-0.1.0-macOS-arm64.zip`. On the test Mac the app is installed at `/Applications/PlayZero.app`.

Building on Mac requires Xcode Command Line Tools and a few Homebrew build dependencies (`brew install libopenmpt game-music-emu libvorbis opus lame`). The build is self-contained at runtime: all non-system libraries are copied into `Contents/Frameworks` and rewritten to `@rpath`.

```zsh
cd PlayZero
zsh mac/build-ffmpeg.sh   # builds audio-focused FFmpeg with libopenmpt + libgme into third_party/ffmpeg-mac
zsh mac/build.sh          # builds dist/PlayZero.app
open dist/PlayZero.app
```

`mac/build-ffmpeg.sh` downloads FFmpeg 8.1.2, enables all native demuxers/decoders plus libopenmpt (trackers), libgme (game music), Vorbis, Opus and LAME, and installs shared libraries under `third_party/ffmpeg-mac`. `mac/build.sh` automatically prefers that prefix; if it is absent it falls back to Homebrew's `ffmpeg` (which may lack tracker/game-music decoders).

macOS sources: `mac/PlayZeroMac.mm` (window UI and behavior), `mac/AudioEngine.mm` (FFmpeg decoder + CoreAudio AudioUnit + FFT), `mac/Info.plist`, `mac/bundle_deps.py` (copies dylibs into `Contents/Frameworks`), `mac/build.sh`.

macOS diagnostics: `PLAYZERO_NULL_AUDIO=1` for the silent test renderer, `PLAYZERO_LOG=/tmp/pz.log` for the log, `PLAYZERO_SNAPSHOT=/tmp/pz.png` to save a snapshot of the window (useful for SSH testing without screen-recording permission).

## Supported formats

Decoding goes through FFmpeg, so all containers/codecs available in the FFmpeg build are supported: WAV, MP3, FLAC, OGG Vorbis, Opus, AAC/M4A, ALAC, WMA, AIFF, WavPack, Monkey's Audio (APE), TTA, TAK, AC3/EAC3/DTS, DSF/DFF, CAF/AU/AMR, tracker modules (MOD/XM/IT/S3M via libopenmpt), game formats (SID/NSF/SPC/VGM via libgme), and more.

Verified in this build (playback, seeking, tags): **WAV, MP3, FLAC, M4A/AAC, OGG Vorbis, Opus, WavPack**; Unicode paths, an untagged file, and a corrupt file were also checked. Tracker modules (via libopenmpt, `.mod` tested) and game music (via libgme, `.vgm` tested) are included in both release packages; the verified list covers WAV, MP3, FLAC, M4A/AAC, OGG Vorbis, Opus, WavPack, MOD and VGM.

Associations exclude **MIDI (`.mid`, `.midi`)**: no MIDI synthesizer is bundled, so those extensions are not offered in the association dialog. Other exotic formats from the note are listed, but their codecs depend on the FFmpeg build and need testing with real files.

## Building from source (Windows)

Requirements: Windows 10/11 x64, Visual Studio 2022 with the Desktop development with C++ workload, CMake 3.22+.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\fetch-ffmpeg.ps1   # downloads FFmpeg LGPL shared into third_party\
powershell -ExecutionPolicy Bypass -File scripts\build.ps1         # Release build into build\Release
powershell -ExecutionPolicy Bypass -File scripts\package.ps1       # dist\PlayZero + zip
```

Project layout:

- `src/main.cpp` — window, rendering, input, context menu, About, Explorer integration;
- `src/audio_engine.*` — FFmpeg decoder, ring buffer, WASAPI rendering, fades, spectrum/visualizer;
- `src/association_dialog.*` — file association picker dialog;
- `src/graphics.*` — DirectComposition/Direct2D surface with fallback;
- `src/settings.*` — settings and association registry;
- `src/formats.hpp` — extension list;
- `packaging/` — installer/uninstaller;
- `resources/` — app and file icons, source artwork, and resource version info;
- `tools/make_icon.py` — application icon generator;
- `tools/make_file_icon.py` — associated-file icon generator based on `resources/playzero-file-source.jpg`;
- `mac/` — native macOS AppKit/CoreAudio sources, Info.plist, dependency bundler, and FFmpeg/app build scripts;
- `THIRD_PARTY_NOTICES.txt` — third-party component notices.

## Test modes

- `PLAYZERO_NULL_AUDIO=1` — deterministic silent renderer (480 frames every 10 ms) instead of WASAPI. Used for automated tests and logic checks on machines without an active audio output.
- `PLAYZERO_LOG=<file path>` — debug log for the audio engine and focus/launch behavior.

## Known limitations of the first build

- No MIDI synthesizer (`.mid`, `.midi`).
- No separate equalizer or playlist — just the intended minimal scenario.
- If no audio output device is available, playback does not start until one appears; the engine retries automatically.
- Windows 10: the acrylic backdrop may not be displayed; a dark Direct2D tint is used instead.
- Exotic formats depend on the FFmpeg build and have not all been tested with real samples.
- The macOS build targets Apple Silicon and macOS 27.2+; its first version does not include tray-only mode or the association dialog.

## Licenses

- PlayZero code — project by Ilya Orange.
- FFmpeg is distributed under the LGPL (see `FFmpeg-LICENSE.txt` next to the executable); the build uses the BtbN LGPL shared build.
