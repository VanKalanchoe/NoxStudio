# NoxStudio

A small music studio built on NoxUI (its window and controls) and NoxAudio (its instruments, songs, MIDI and WAV). It opens a
song, shows it as a graph of nodes, plays it with NoxAudio's built-in instruments and mixes its tracks. The window follows the
plan's concept D (Noxiouse `docs/Music_Studio_Plan_2026-12.md`):

- **Menu**: File (New Song Ctrl+N; Open MIDI... Ctrl+O, or drop a `.mid` file on the window; Open Demo: Korobeiniki, Ode to Joy, Nox Chip Groove,
  Nox Boot; Export WAV... Ctrl+E; Export MIDI...; Quit), Edit (Undo / Redo with the step's name, Ctrl+Z / Ctrl+Y or
  Ctrl+Shift+Z; Select All Notes Ctrl+A; Delete Notes Delete; shortcuts go by the letter printed on the key, so Ctrl+Z is the
  key labelled Z on QWERTZ and AZERTY keyboards too), Song (Add Track > an instrument; Delete Track), Playback (Play / Pause Space, Stop, Go to Start Home, Loop), View (Fit
  Graph F, Piano Roll, Instrument Dials).
- **The song's graph** (top): its tab (the song's name), a tool strip (Go to Start, Play / Pause, Stop, Loop, time, bar, Tempo,
  Fit) and the nodes: **On Play** -> a **Note Clip** per track (its notes drawn small) -> an orange **Notes** wire (every note, so
  chords play) -> the track's **instrument** node (Flute, Square Lead, ... with **Voices** -/+ (how many notes sound at once, 1-32,
  8 by default; Ctrl+click 8) and **Mode** Poly / Mono / Legato, up to four dials and a light that glows while it sounds) -> the **Mixer** node (a dB slider, M and S per
  track, as the Volume, Mute and Solo of NoxAudio's Mixer node; the slider's bottom, -80 dB, shows -inf dB and is silent) -> **Output**. Wheel: zoom; drag the empty canvas (or with the right / middle button): pan; drag a node: move it;
  dials: drag up / down, Shift finer, Ctrl+click back to the instrument's value; the arrow in a header folds the node.
- **The panel of the node you clicked** (under the graph): a Note Clip shows its **Piano Roll** to edit its notes (below); an instrument shows its **dials, big** (the same values), an Instrument drop-down
  and a reset button. A dial change renders that track again when you let go.
- **Instruments** (bottom left): the built-in instruments, how each makes sound, its nodes and dials; click a row to play the
  track you selected with it.
- **Mixer / Export for Nox Engine** (bottom right, two tabs): a strip per track and the master (meter, dB fader -80 .. +12 dB, the
  bottom silent: drag, Shift finer, Ctrl+click 0 dB; the dB field: click to type; pan -1 .. 1; M mute, S solo), and the exports: WAV and MIDI work, the
  engine's `.naudiograph`, `.nmixer`, `.ogg` and `.nsong` are planned.
- The borders between the graph, its panel and the bottom row can be dragged.
- **Undo / Redo** (as Unreal's transactions: one step per finished change -- a drag let go, a click, a typed value): notes,
  dials, instrument, Voices, Mode, tempo, gain, pan, mute, added and deleted tracks; up to 200 steps. Solo is not undone (it is how you listen).
  Opening a song or New Song starts a new history.

### Piano Roll

The keys on the left (drum names on a drum track), the ruler with the bars on top, the notes, the Velocity lane under them, and a
tool row: **Draw** (B), **Grid** (Bar, 1/4, 1/8, 1/16, 1/32, Off), **Fit**, **Undo**, **Redo**. How it is used follows Ableton
Live's and LMMS's piano rolls:

- click a note to select it (Shift / Ctrl+click adds); drag it to move the selected notes on the grid (Alt: off the grid); drag a
  note's right or left end to change the length;
- double-click the empty roll to draw a note (in Draw mode one click draws, dragging right sets its length); a new note takes the
  length and velocity last drawn or set; double-click or right-click a note to delete it;
- drag on the empty roll to select with a box; Delete / Backspace delete, Ctrl+A all, Escape none, Ctrl+D duplicate after
  themselves, Up / Down a key (Shift an octave), Left / Right a grid step;
- Velocity lane: drag a note's bar up / down (the selected notes together);
- wheel up / down, Shift+wheel left / right, Ctrl+wheel zoom, middle button pans; click or drag in the ruler moves the playhead.

An edit reaches the song when the mouse is let go; the track renders again (a few hundredths of a second for a demo track).

Not built yet (the plan's next steps): a Step Sequencer and a Drum Kit node with dials (NoxAudio's Mixer node got
its Volume (dB), Mute and Solo per input in NoxAudio `2004bc7`; its Note Clip / Instrument nodes and the Notes wire, polyphony,
in `be09025`), presets and the flute drawing, saving a NoxStudio song file, the engine exports.

## How it plays

Each track is rendered once into a stereo *stem* with NoxAudio's `RenderSong` (`OnlyTrack`, `UnityTrackMix`: the track alone,
at unity gain and centre, with the same voices as in the whole song). The player (`src/Studio/StudioPlayer`) mixes the stems
on the audio device's thread with each track's gain, pan, mute and solo, so those are heard at once; a new instrument or tempo
renders the stems again. A dial sets an input pin of the instrument's graph (e.g. the Flute node's Breath Noise); the track is
rendered with that graph, so what the dial does is what NoxAudio plays. Every note is its own voice of the instrument, so chords
play; the track's Voices limit how many sound at once (ringing release tails count): a note over it takes a voice over as
NoxAudio's Instrument node does (the voice playing the same key, else the oldest released one, else the oldest that is not the
lowest or highest held note) and the old note fades out in 5 ms. Mono plays one voice (each note a new attack), Legato one voice
that glides to a note started while another is held. Export WAV mixes the same way, so the file is what you hear. `NoxStudioTests` checks that the mixed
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
| `src/App/StudioWindow.*` | The window's UI: menu, the graph card and its panel, Instruments, Mixer / Export, status line |
| `src/App/StudioGraph.*` | The song's graph: nodes, wires, dials, the Mixer node's sliders; pan, zoom, select |
| `src/App/StudioPianoRoll.*` | The Piano Roll: note editing, grid, velocity lane, view |
| `src/App/StudioPanels.*` | The mixer's vertical dB fader |
| `src/Studio/StudioPlayer.*` | Audio device (miniaudio), stems, gain / pan / mute / solo, loop, meters |
| `src/Studio/StudioSession.*` | The song, its mixer settings and dials, editing (notes, tracks), undo / redo, rendering the stems, export |
| `src/Studio/StudioInstruments.*` | The built-in instruments' list, their dials (node, pin, range) and building them with the dials set |
| `tests/StudioTests.cpp` | The player and session without a window or a device |
| `assets/` | Theme (`NoxStudio.nstyle`, Ayu Mirage), Inter fonts, Lucide icons |
| `vendors/NoxUI`, `vendors/NoxAudio` | The libraries (git submodules) |

Third-party licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
