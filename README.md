# NoxStudio

A small music studio built on NoxUI (its window and controls) and NoxAudio (its instruments, songs, MIDI and WAV). This first
version opens a song, plays it with NoxAudio's built-in instruments and mixes its tracks:

- **File**: Open MIDI... (Ctrl+O; or drop a `.mid` file on the window), Open Demo (Korobeiniki, Ode to Joy, Nox Chip Groove,
  Nox Boot), Export WAV... (Ctrl+E; the mix as you hear it, 16-bit stereo, 48 kHz), Export MIDI..., Quit.
- **Transport**: Go to Start (Home), Play / Pause (Space), Stop, Loop; the time and bar of the playhead; Tempo (BPM: drag or type,
  the notes keep their beats); the song's name; the Master meter.
- **Tracks**: per track its colour and name, an instrument drop-down (the track is rendered again), Mute, Solo, a **Gain** knob
  (dB, -60 .. +12) and a **Pan** knob (equal power), a meter and its notes over time. Knobs: drag up / down, Shift for finer
  steps, Ctrl+click back to 0 dB / centre. Click or drag the bar numbers or a track's notes to move the playhead.

Not built yet (the plan's next steps): editing notes (a piano roll), the instrument graph with dials on the nodes, saving a
NoxStudio song file, undo.

## How it plays

Each track is rendered once into a stereo *stem* with NoxAudio's `RenderSong` (`OnlyTrack`, `UnityTrackMix`: the track alone,
at unity gain and centre, with the same voices as in the whole song). The player (`src/Studio/StudioPlayer`) mixes the stems
on the audio device's thread with each track's gain, pan, mute and solo, so those are heard at once; a new instrument or tempo
renders the stems again. Export WAV mixes the same way, so the file is what you hear. `NoxStudioTests` checks that the mixed
stems equal NoxAudio's own render of the whole song (to within 0.0001 per sample).

## Build (Windows, Visual Studio 2026 or Rider)

1. `git clone --recursive https://github.com/VanKalanchoe/NoxStudio.git` (or clone, then `git submodule update --init`).
2. Run `scripts\install_dependencies.bat` (the submodules NoxUI and NoxAudio, NoxUI's dependencies with vcpkg, miniaudio and the
   Steam Audio SDK). It takes a while the first time (vcpkg builds SDL3, FreeType, ThorVG ...).
3. Run `scripts\setup_build.bat`: it writes `build\NoxStudio.slnx` (Visual Studio 18 2026, ClangCL; `--msvc` for Microsoft's
   compiler).
4. Open `build\NoxStudio.slnx`, pick **NoxStudio** as the start-up project, build and run. `NoxStudioTests` runs the tests.

Command line: `NoxStudio [--vulkan | --d3d12] [--vsync-off] [song.mid]` (D3D12 by default on Windows).

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | Window (SDL3), GPU (NoxRHI + NoxUI's backend), audio device, file dialogs, drag and drop |
| `src/App/StudioWindow.*` | The window's UI: menu, transport, track rows, ruler, lanes, status line |
| `src/Studio/StudioPlayer.*` | Audio device (miniaudio), stems, gain / pan / mute / solo, loop, meters |
| `src/Studio/StudioSession.*` | The song, its mixer settings, rendering the stems, export |
| `tests/StudioTests.cpp` | The player and session without a window or a device |
| `assets/` | Theme (`NoxStudio.nstyle`, Ayu Mirage), Inter fonts, Lucide icons |
| `vendors/NoxUI`, `vendors/NoxAudio` | The libraries (git submodules) |

Third-party licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
