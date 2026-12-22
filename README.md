# NoxStudio

A small music studio built on NoxUI (its window and controls) and NoxAudio (its instruments, songs, MIDI and WAV). It opens a
song, shows it as a graph of nodes, plays it with NoxAudio's built-in instruments and mixes its tracks. The window follows the
plan's concept D (Noxiouse `docs/Music_Studio_Plan_2026-12.md`):

- **Menu**: File (New Song Ctrl+N; Open Ctrl+O: a song `.nsong` or a MIDI file, or drop one on the window; Open Recent; Open Demo; Save Ctrl+S;
  Save As Ctrl+Shift+S; Load Sample; Export for Game Ctrl+Shift+E; Export WAV Ctrl+E; Export MIDI; Quit), Edit (Undo / Redo with the step's name, Ctrl+Z / Ctrl+Y or
  Ctrl+Shift+Z; Select All Notes Ctrl+A; Delete Notes Delete; shortcuts go by the letter printed on the key, so Ctrl+Z is the
  key labelled Z on QWERTZ and AZERTY keyboards too), Song (Add Track > an instrument; Delete Track), Playback (Play / Pause Space, Stop, Go to Start Home, Loop), View (Fit
  Graph F, Piano Roll, Instrument Dials).
- **The song's graph** (top): its tab (the song's name), a tool strip (Go to Start, Play / Pause, Stop, Loop, time, bar, Tempo,
  Fit) and the nodes: **On Play** -> a **Note Clip** per track (its notes drawn small) -> an orange **Notes** wire (every note, so
  chords play) -> the track's **instrument** node (Flute, Square Lead, ... with **Voices** -/+ (how many notes sound at once, 1-32,
  8 by default; Ctrl+click 8) and **Mode** Poly / Mono / Legato, up to four dials and a light that glows while it sounds) -> the **Mixer** node (a dB slider, M and S per
  track, as the Volume, Mute and Solo of NoxAudio's Mixer node; the slider's bottom, -80 dB, shows -inf dB and is silent) -> **Output**. Wheel: zoom; drag the empty canvas (or with the right / middle button): pan; drag a node: move it;
  the arrow in a header folds the node.
- **Dials**: press one and move up or right for more, down or left for less. It keeps turning while your hand goes on, also when it
  drifts to the side or goes round in a circle; move back to turn it back. Shift: finer, Ctrl+click: the instrument's value. While the
  song plays you hear it as you turn: about 0.1 - 0.2 s later for the instruments measured, longer when the computer is busy.
- **Lines**: click a line to select it, Delete deletes it (or right-click it > Delete Line, or Alt+click it). A track with a deleted
  line is silent; without Out Left or Out Right that side is. Drag from one empty pin to the other to connect it again. A line goes
  back to where it was: tracks and effects cannot be wired in another order. Deleted lines are saved with the song and exported.
- **The panel of the node you clicked** (under the graph): a Note Clip shows its **Piano Roll** to edit its notes (below); an instrument shows its **dials, big** (the same values), an Instrument drop-down
  and a reset button.
- **Instruments** (bottom left): the built-in instruments, how each makes sound, its nodes and dials; click a row to play the
  track you selected with it.
- The borders between the graph, its panel and the bottom row can be dragged.
- **Undo / Redo** (as Unreal's transactions: one step per finished change -- a drag let go, a click, a typed value): notes,
  dials, instrument, Voices, Mode, tempo, gain, pan, mute, lines, added and deleted tracks; up to 200 steps. Solo is not undone (it is how you listen).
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
in `be09025`), presets and the flute drawing, own instruments, the engine's `.naudiograph` and `.nmixer` exports.

### Song files

A song is a `.nsong` file: NoxAudio's text format, the same file `noxsound` builds and the games' music is written in. It holds the
notes, tempo, instruments with their dials, effects (dials, bypass), samples (their path from the song's folder), volume, pan, mute,
deleted lines (`Cut`), voices, layers, loop, swing and sends. Solo is not in it: it is how you listen.

- The title shows `*` while something is not saved. New Song, Open, a demo and closing the window ask *Save changes?* first.
- Saving writes a new file, reads it back, then puts it in the old one's place; the old one is kept beside it as `.nsong.bak`. A file
  that cannot be read is never replaced. The first save goes to `Documents\NoxStudio\Songs`, later ones to the folder used last.
- **Songs written by hand**: comments, Patterns, Chords and the tracks you did not edit stay as they were written. A track whose
  notes you changed is written as single notes; NoxStudio names these tracks before it saves.
- An instrument or key NoxStudio does not know stays in the file. A sample that is not found is shown on the track and stays in the file.
- **Autosave**: once a minute a song with changes is copied to `%APPDATA%\NoxStudio\Autosave`. After a crash the next start asks to
  recover it. The song's own file is not touched by this.
- **Export for Game** writes the sound file the game plays beside the song (`Night.flac`, a layer as `Night.combat.flac`), byte for
  byte what `noxsound build` writes. FLAC or WAV is remembered for each song.

## How it plays

Each track is rendered once into a stereo *stem* with NoxAudio's `RenderSong` (`OnlyTrack`, `UnityTrackMix`: the track alone,
at unity gain and centre, with the same voices as in the whole song). The player (`src/Studio/StudioPlayer`) mixes the stems
on the audio device's thread with each track's gain, pan, mute and solo, so those are heard at once; a new instrument or tempo
renders the stems again. While the song plays, a change is first rendered from the playhead on (a few seconds of the changed tracks,
`ExecutePreviewJob`), then the whole song, and the player goes over to the new stems in 12 ms. A dial sets an input pin of the instrument's graph (e.g. the Flute node's Breath Noise); the track is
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

Command line: `NoxStudio [--vulkan | --d3d12] [--vsync-off] [--data <folder>] [song.nsong | song.mid]` (D3D12 by default on Windows; `--data`: the settings and
autosaves there instead of `%APPDATA%\NoxStudio`).

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | Window (SDL3), GPU (NoxRHI + NoxUI's backend), audio device, file dialogs, drag and drop |
| `src/App/StudioWindow.*` | The window's UI: menu, the graph card and its panel, Instruments, the questions before a song is lost, status line |
| `src/App/StudioGraph.*` | The song's graph: nodes, wires, dials, the Mixer node's sliders; pan, zoom, select |
| `src/App/StudioDial.h` | How the pointer turns a dial |
| `src/App/StudioPianoRoll.*` | The Piano Roll: note editing, grid, velocity lane, view |
| `src/App/StudioPanels.*` | The mixer's vertical dB fader |
| `src/Studio/StudioPlayer.*` | Audio device (miniaudio), stems, gain / pan / mute / solo, loop, meters |
| `src/Studio/StudioSession.*` | The song, its mixer settings and dials, editing (notes, tracks), undo / redo, rendering the stems, export |
| `src/Studio/StudioDocument.*` | The song's file: open, save, recent songs, autosave and recovery, Export for Game |
| `src/Studio/StudioInstruments.*` | NoxAudio's instruments, effects and their dials as the window shows them |
| `tests/` | The player, session and song files without a window or a device; `NoxStudioTests --songs <folder>` checks a folder's songs |
| `assets/` | Theme (`NoxStudio.nstyle`, Ayu Mirage), Inter fonts, Lucide icons |
| `vendors/NoxUI`, `vendors/NoxAudio` | The libraries (git submodules) |

Third-party licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
